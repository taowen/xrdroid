#include "context.h"
#include "xr_guest_dirs.h"
#include <android/log.h>
#include <atomic>
#include <chrono>
#include "engine_internal.h"
#include "service/process_slots.h"
#include "jni_support.h"

namespace desk::host {

jobject ColdPackage::load(jobject info) {
  type_ = env_->FindClass("com/xrdroid/venture/XrLoadedPackage");
  auto ctor = type_ ? env_->GetMethodID(type_, "<init>", "(Landroid/content/pm/ApplicationInfo;)V") : nullptr;
  entry_ = ctor ? env_->NewObject(type_, ctor, info) : nullptr;
  if (env_->ExceptionCheck()) {
    clear_exception(env_, "getPackageInfoNoCheck");
    return nullptr;
  }
  return entry_ ? get_obj_field(env_, entry_, type_, "loaded", "Ljava/lang/Object;") : nullptr;
}

ColdPackage::~ColdPackage() {
  if (entry_ && !committed_) {
    auto pending = env_->ExceptionOccurred();
    if (pending) env_->ExceptionClear();
    call_void(env_, entry_, type_, "rollback", "()V");
    if (env_->ExceptionCheck()) clear_exception(env_, "restore package cache");
    if (pending) {
      env_->Throw(pending);
      env_->DeleteLocalRef(pending);
    }
  }
  if (entry_) env_->DeleteLocalRef(entry_);
  if (type_) env_->DeleteLocalRef(type_);
}

jobject create_target_context(JNIEnv* env, jobject host, jobject resources,
                              jobject target_loader, jobject app_info,
                              const char* pkg) {
  auto cls = env->FindClass("com/xrdroid/venture/XrStubContext");
  if (!cls) {
    clear_exception(env, "XrStubContext");
    return nullptr;
  }
  jmethodID ctor = env->GetMethodID(cls, "<init>", "(Landroid/content/Context;)V");
  jobject ctx = nullptr;
  if (ctor) {
    ctx = env->NewObject(cls, ctor, host);
    if (env->ExceptionCheck()) {
      clear_exception(env, "TargetContext.<init>");
      ctx = nullptr;
    }
  } else {
    clear_exception(env, "TargetContext.<init> lookup");
  }
  if (ctx) {
    set_obj_field(env, ctx, cls, "mRes",
                  "Landroid/content/res/Resources;", resources);
    set_obj_field(env, ctx, cls, "mLoader", "Ljava/lang/ClassLoader;",
                  target_loader);
    set_obj_field(env, ctx, cls, "mAppInfo",
                  "Landroid/content/pm/ApplicationInfo;", app_info);
    jstring jpkg = static_cast<jstring>(new_jstring(env, pkg));
    set_obj_field(env, ctx, cls, "mPkg", "Ljava/lang/String;", jpkg);
    env->DeleteLocalRef(jpkg);
  }
  env->DeleteLocalRef(cls);
  return ctx;
}

bool bind_input_target(JNIEnv* env, jobject host, jobject target) {
  auto cls = env->FindClass("com/sanbuff/stub/StubActivity");
  if (!cls) return false;
  jvalue args[1]{};
  args[0].l = target;
  bool ok = call_void(env, host, cls, "bindInputTarget", "(Landroid/app/Activity;)V", args);
  env->DeleteLocalRef(cls);
  return ok;
}

jobject make_application_info(JNIEnv* env, jobject archive_app,
                              const char* pkg, const char* apk,
                              const char* native_dir, const char* app_class) {
  const auto* layout = selected_layout_for(pkg, apk);
  if (!layout) return nullptr;
  jclass ai_cls = env->FindClass("android/content/pm/ApplicationInfo");
  if (!ai_cls)
    return nullptr;
  // Runtime paths and process identity belong to the worker. Preserve
  // the manifest declaration for class loader and provider decisions.
  auto ctor = env->GetMethodID(ai_cls, "<init>", archive_app
      ? "(Landroid/content/pm/ApplicationInfo;)V" : "()V");
  jobject info = ctor ? (archive_app ? env->NewObject(ai_cls, ctor, archive_app)
                                     : env->NewObject(ai_cls, ctor)) : nullptr;
  if (env->ExceptionCheck()) {
    clear_exception(env, "ApplicationInfo.<init>");
    info = nullptr;
  }
  if (info) {
    set_string_field(env, info, ai_cls, "packageName", pkg);
    // Keep the real selected image path on the guest ApplicationInfo; the
    // seccomp path table maps any /data/app virtual access separately.
    set_string_field(env, info, ai_cls, "sourceDir", apk);
    set_string_field(env, info, ai_cls, "publicSourceDir", apk);
    // Guest storage roots belong to the selected session layout; /data/data
    // and /data/user*/0 virtual prefixes are synthesized by the path table.
    const auto& device_root =
        layout->device_root.empty() ? layout->data_root : layout->device_root;
    set_string_field(env, info, ai_cls, "dataDir", layout->data_root.c_str());
    set_string_field(env, info, ai_cls, "deviceProtectedDataDir", device_root.c_str());
    set_string_field(env, info, ai_cls, "credentialProtectedDataDir", layout->data_root.c_str());
    {
      char virtual_lib[300] = {};
      snprintf(virtual_lib, sizeof(virtual_lib), "/data/app/%s-1/lib", pkg);
      set_string_field(env, info, ai_cls, "nativeLibraryDir", virtual_lib);
    }
    if (app_class && app_class[0])
      set_string_field(env, info, ai_cls, "className", app_class);
    set_string_field(env, info, ai_cls, "processName", pkg);
    // Framework attribution (ContentResolver/AttributionSource) must stay on
    // the real install uid; the guest-visible clone exposes the virtual uid.
    set_int_field(env, info, ai_cls, "uid", static_cast<jint>(real_uid()));
    set_boolean_field(env, info, ai_cls, "enabled", JNI_TRUE);
  }
  env->DeleteLocalRef(ai_cls);
  return info;
}

jobject make_activity_info(JNIEnv* env, jobject archive_ai, const char* pkg,
                           const char* cls, jobject app_info) {
  jclass ai_cls = env->FindClass("android/content/pm/ActivityInfo");
  if (!ai_cls)
    return nullptr;
  auto ctor = env->GetMethodID(ai_cls, "<init>", archive_ai
      ? "(Landroid/content/pm/ActivityInfo;)V" : "()V");
  jobject info = ctor ? (archive_ai ? env->NewObject(ai_cls, ctor, archive_ai)
                                    : env->NewObject(ai_cls, ctor)) : nullptr;
  if (env->ExceptionCheck()) {
    clear_exception(env, "ActivityInfo.<init>");
    info = nullptr;
  }
  if (info) {
    if (!archive_ai) {
      set_boolean_field(env, info, ai_cls, "enabled", JNI_TRUE);
      set_boolean_field(env, info, ai_cls, "exported", JNI_TRUE);
    }
    set_string_field(env, info, ai_cls, "packageName", pkg);
    set_string_field(env, info, ai_cls, "name", cls);
    if (app_info && !set_obj_field(env, info, ai_cls, "applicationInfo",
                                    "Landroid/content/pm/ApplicationInfo;", app_info))
      info = nullptr;
  }
  env->DeleteLocalRef(ai_cls);
  return info;
}
static bool install_target_providers(JNIEnv* env, jobject context, jobjectArray providers, jobject envelope) {
  if (!context || !providers)
    return false;
  jclass cls = env->GetObjectClass(context);
  jmethodID install = cls ? env->GetMethodID(
      cls, "installProviders", "([Landroid/content/pm/ProviderInfo;Landroid/content/Intent;)V") : nullptr;
  if (install)
    env->CallVoidMethod(context, install, providers, envelope);
  const bool success = install && !env->ExceptionCheck();
  if (!success) {
    if (env->ExceptionCheck()) env->ExceptionDescribe();
    clear_exception(env, "XrStubContext.installProviders");
  }
  if (cls)
    env->DeleteLocalRef(cls);
  return success;
}

namespace {
jobject app_factory(JNIEnv* env, jobject loaded, jclass type) {
  return call_obj(env, loaded, type, "getAppFactory", "()Landroid/app/AppComponentFactory;");
}

// A provider can call back into the container while its Application is being
// initialized. LoadedApk.mApplication must be visible to the framework then,
// but must not be treated as a completed launch by another component.
enum class InitPhase { idle, initializing, ready, failed };
std::atomic<InitPhase> phase{InitPhase::idle};
// Published together by the release-store to ready. The guest worker owns
// these global references until process exit. Never wait on guest code.
jobject worker_package = nullptr;
jobject worker_application = nullptr;
// Only immersive workers keep the system-installed host as currentApplication.
// A later service/receiver call need not know which role initialized the worker.
jobject immersive_host = nullptr;

bool current_worker_application(JNIEnv* env) {
  auto type = env->FindClass("android/app/ActivityThread");
  if (!type) return false;
  auto read = env->GetStaticMethodID(type, "currentApplication", "()Landroid/app/Application;");
  if (!read) return false;
  auto actual = env->CallStaticObjectMethod(type, read);
  return !env->ExceptionCheck() &&
         env->IsSameObject(actual, immersive_host ? immersive_host : worker_application);
}

long long elapsed_ms(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - start).count();
}

// A worker is dedicated to one guest. Keep the host in mAllApplications for
// its own callbacks, and publish the attached guest before any provider can
// cache ActivityThread.currentApplication(). All refs live in the init frame.
struct ApplicationRegistration {
  jobject thread = nullptr, previous = nullptr, list = nullptr;
  jfieldID initial = nullptr;
  jmethodID size = nullptr, get = nullptr, remove = nullptr;
  bool inserted = false;
  bool changed = false;

  static bool owns(JNIEnv* env, jobject obj, jfieldID field, jobject expected) {
    jobject value = env->GetObjectField(obj, field);
    if (env->ExceptionCheck()) return false;
    bool same = env->IsSameObject(value, expected);
    if (value) env->DeleteLocalRef(value);
    return same;
  }

  static void restore(JNIEnv* env, jobject obj, jfieldID field, jobject expected, jobject old) {
    if (owns(env, obj, field, expected)) env->SetObjectField(obj, field, old);
    if (env->ExceptionCheck()) clear_exception(env, "restore Application ownership");
  }

  bool current(JNIEnv* env, jobject app) const {
    return owns(env, thread, initial, changed ? app : previous);
  }

  bool publish(JNIEnv* env, jobject app, bool immersive) {
    auto type = env->FindClass("android/app/ActivityThread");
    if (!type) return false;
    auto current = env->GetStaticMethodID(type, "currentActivityThread",
                                          "()Landroid/app/ActivityThread;");
    if (!current) return false;
    thread = env->CallStaticObjectMethod(type, current);
    if (env->ExceptionCheck() || !thread) return false;
    initial = env->GetFieldID(type, "mInitialApplication", "Landroid/app/Application;");
    if (!initial) return false;
    previous = env->GetObjectField(thread, initial);
    if (env->ExceptionCheck() || !previous) return false;
    auto read = env->GetStaticMethodID(type, "currentApplication", "()Landroid/app/Application;");
    if (!read) return false;
    list = get_obj_field(env, thread, type, "mAllApplications", "Ljava/util/ArrayList;");
    if (!list) return false;
    auto array = env->GetObjectClass(list);
    if (!array) return false;
    auto add = env->GetMethodID(array, "add", "(Ljava/lang/Object;)Z");
    if (!add) return false;
    size = env->GetMethodID(array, "size", "()I");
    if (!size) return false;
    get = env->GetMethodID(array, "get", "(I)Ljava/lang/Object;");
    if (!get) return false;
    remove = env->GetMethodID(array, "remove", "(I)Ljava/lang/Object;");
    if (!remove) return false;
    inserted = env->CallBooleanMethod(list, add, app);
    if (env->ExceptionCheck() || !inserted) return false;
    // PICO's OpenXR loader resolves currentApplication's package via the
    // system PackageManager. Only the installed immersive host is resolvable.
    if (!immersive) {
      env->SetObjectField(thread, initial, app);
      if (env->ExceptionCheck()) return false;
      changed = true;
    }
    auto actual = env->CallStaticObjectMethod(type, read);
    if (env->ExceptionCheck() || !env->IsSameObject(actual, immersive ? previous : app)) return false;
    __android_log_print(ANDROID_LOG_INFO, "XrGame", "ActivityThread.currentApplication verified=%s",
                        immersive ? "immersive-host" : "guest");
    return true;
  }

  void rollback(JNIEnv* env, jobject app) {
    if (env->ExceptionCheck()) clear_exception(env, "guest Application registration");
    if (changed) restore(env, thread, initial, app, previous);
    if (!inserted) return;
    // remove(Object) calls guest equals() and may remove the host instead.
    jint count = env->CallIntMethod(list, size);
    if (!env->ExceptionCheck()) {
      for (jint i = count; i > 0; --i) {
        jobject item = env->CallObjectMethod(list, get, i - 1);
        if (env->ExceptionCheck()) break;
        bool match = env->IsSameObject(item, app);
        if (item) env->DeleteLocalRef(item);
        if (match) {
          env->CallObjectMethod(list, remove, i - 1);
          break;
        }
      }
    }
    if (env->ExceptionCheck()) clear_exception(env, "remove failed Application");
  }
};

jobject create_application_context(JNIEnv* env, jclass impl, jobject loaded, jclass type,
                                   jobject context, jclass ctx) {
  auto field = env->GetFieldID(type, "mActivityThread", "Landroid/app/ActivityThread;");
  auto thread = field ? env->GetObjectField(loaded, field) : nullptr;
  if (!thread) return nullptr;
  // LoadedApk supplies the guest package. System services validate the
  // operation package against the UID of the installed host.
  auto create = env->GetStaticMethodID(impl, "createAppContext",
      "(Landroid/app/ActivityThread;Landroid/app/LoadedApk;Ljava/lang/String;)Landroid/app/ContextImpl;");
  if (create) {
    auto owner = call_obj(env, context, ctx, "getOpPackageName", "()Ljava/lang/String;");
    return owner ? env->CallStaticObjectMethod(impl, create, thread, loaded, owner) : nullptr;
  }
  env->ExceptionClear();
  auto legacy = env->GetStaticMethodID(impl, "createAppContext",
      "(Landroid/app/ActivityThread;Landroid/app/LoadedApk;)Landroid/app/ContextImpl;");
  return legacy ? env->CallStaticObjectMethod(impl, legacy, thread, loaded) : nullptr;
}

// A receiver continuation can arrive after goAsync, without a new Context.
bool owns_worker_application(JNIEnv* env, jobject loaded, jfieldID app_field,
                             jobject app, jfieldID package_field) {
  return app && env->IsSameObject(app, worker_application) &&
         current_worker_application(env) &&
         ApplicationRegistration::owns(env, loaded, app_field, app) &&
         ApplicationRegistration::owns(env, app, package_field, loaded);
}

// Return the validated loader across the JNI frame. The process already
// holds the Application itself in worker_application on both success paths.
jobject prepare_application_loader(JNIEnv* env, jobject loaded, jobject context,
                                   jobject loader, const char* name, jobjectArray providers,
                                   jobject entry, jobject envelope, bool immersive, bool reuse) {
  auto begin = std::chrono::steady_clock::now();
  jclass type = env->GetObjectClass(loaded);
  if (!type) return nullptr;
  jclass ctx = env->GetObjectClass(context);
  if (!ctx) return nullptr;
  constexpr auto app_sig = "Landroid/app/Application;";
  auto fid = env->GetFieldID(type, "mApplication", app_sig);
  if (!fid) return nullptr;
  jobject app = env->GetObjectField(loaded, fid);
  if (env->ExceptionCheck()) return nullptr;
  constexpr auto loader_sig = "Ljava/lang/ClassLoader;";
  auto loader_field = env->GetFieldID(ctx, "mLoader", loader_sig);
  if (!loader_field) return nullptr;
  auto app_field = env->GetFieldID(ctx, "mApp", app_sig);
  if (!app_field) return nullptr;
  auto previous_loader = env->GetObjectField(context, loader_field);
  if (env->ExceptionCheck()) return nullptr;
  auto previous_app = env->GetObjectField(context, app_field);
  if (env->ExceptionCheck()) return nullptr;
  // Only OpenXR retains the host-backed Application context.
  jclass app_type = env->FindClass("android/app/Application");
  if (!app_type) return nullptr;
  auto package_field = env->GetFieldID(app_type, "mLoadedApk", "Landroid/app/LoadedApk;");
  if (!package_field) return nullptr;
  if (reuse) {
    if (!app || !env->IsSameObject(app, worker_application) ||
        (previous_app && !env->IsSameObject(previous_app, app))) return nullptr;
    jobject owner = env->GetObjectField(app, package_field);
    if (env->ExceptionCheck() || !env->IsSameObject(owner, loaded)) return nullptr;
    jobject attached = call_obj(env, loaded, type, "getClassLoader", "()Ljava/lang/ClassLoader;");
    // getClassLoader can run Java. Revalidate the entire association before
    // changing either field on the incoming context.
    if (!attached || !owns_worker_application(env, loaded, fid, app, package_field) ||
        !ApplicationRegistration::owns(env, context, app_field, previous_app) ||
        !ApplicationRegistration::owns(env, context, loader_field, previous_loader) ||
        !set_obj_field(env, context, ctx, "mLoader", loader_sig, attached))
      return nullptr;
    if (!set_obj_field(env, context, ctx, "mApp", app_sig, app)) {
      env->SetObjectField(context, loader_field, previous_loader);
      return nullptr;
    }
    return attached;
  }
  // A non-null field alone cannot prove that this worker completed onCreate.
  if (app) {
    host_log("Application already present before worker initialization");
    return nullptr;
  }

  jobject factory = app_factory(env, loaded, type);
  if (!factory) return nullptr;
  jclass factory_type = env->GetObjectClass(factory);
  if (!factory_type) return nullptr;
  jvalue args[2]{};
  args[0].l = loader;
  args[1].l = new_jstring(env, name);
  if (!args[1].l) return nullptr;
  app = call_obj(env, factory, factory_type, "instantiateApplication",
                 "(Ljava/lang/ClassLoader;Ljava/lang/String;)Landroid/app/Application;", args);
  if (!app) return nullptr;
  jobject previous_package = env->GetObjectField(app, package_field);
  if (env->ExceptionCheck() || previous_package) {
    host_log("Factory returned an Application with an existing package owner");
    return nullptr;
  }
  if (!set_obj_field(env, context, ctx, "mApp", app_sig, app)) return nullptr;
  // ActivityThread.handleReceiver casts Application.getBaseContext() to
  // ContextImpl. Establish it once, before providers and Application.onCreate.
  jvalue base[1]{};
  bool ok = false;
  if (!immersive) {
    auto impl = env->FindClass("android/app/ContextImpl");
    base[0].l = impl ? create_application_context(env, impl, loaded, type, context, ctx) : nullptr;
    ok = base[0].l && !env->ExceptionCheck() &&
         call_void(env, context, ctx, "prepareApplicationContext", "(Landroid/content/Context;)V", base) &&
         call_void(env, app, app_type, "attach", "(Landroid/content/Context;)V", base) &&
         ApplicationRegistration::owns(env, app, package_field, loaded);
    if (ok) {
      jvalue outer[1]{};
      outer[0].l = app;
      ok = call_void(env, base[0].l, impl, "setOuterContext", "(Landroid/content/Context;)V", outer);
    }
  } else {
    base[0].l = context;
    ok = call_void(env, app, app_type, "attachBaseContext", "(Landroid/content/Context;)V", base) &&
         ApplicationRegistration::owns(env, app, package_field, previous_package);
    if (ok) {
      env->SetObjectField(app, package_field, loaded);
      ok = !env->ExceptionCheck();
    }
  }
  if (ok) ok = ApplicationRegistration::owns(env, loaded, fid, nullptr) &&
               ApplicationRegistration::owns(env, context, app_field, app);
  if (ok) ok = set_obj_field(env, loaded, type, "mApplication", app_sig, app);
  if (ok) {
    jobject owner = env->GetObjectField(app, package_field);
    ok = !env->ExceptionCheck() && env->IsSameObject(owner, loaded);
    if (ok) {
      jobject registered = env->GetObjectField(loaded, fid);
      ok = !env->ExceptionCheck() && env->IsSameObject(registered, app);
    }
  }
  if (!ok && env->ExceptionCheck()) clear_exception(env, "guest package association");
  if (ok) __android_log_print(ANDROID_LOG_INFO, "XrGame", "Guest LoadedApk ownership verified");
  // Applications can replace their loader during attach (e.g. Bilibili HD).
  jobject attached = ok ? call_obj(env, loaded, type, "getClassLoader",
                                    "()Ljava/lang/ClassLoader;") : nullptr;
  ok = attached && set_obj_field(env, context, ctx, "mLoader", "Ljava/lang/ClassLoader;", attached);
  __android_log_print(ANDROID_LOG_INFO, "XrGame", "Guest bootstrap attach=%lldms ok=%d",
                      elapsed_ms(begin), int(ok));
  ApplicationRegistration registration;
  auto entry_type = ok && entry ? env->GetObjectClass(entry) : nullptr;
  auto owns_cache = [&] {
    return entry_type && call_void(env, entry, entry_type, "verifyOwner", "()V");
  };
  if (ok) ok = owns_cache() && registration.publish(env, app, immersive);
  // Both provider callbacks and Application.onCreate may replace framework
  // objects. Never commit a displaced instance or reuse an obsolete loader.
  auto validate_owner = [&]() {
    jobject actual = call_obj(env, loaded, type, "getClassLoader", "()Ljava/lang/ClassLoader;");
    if (!actual || !owns_cache() || !registration.current(env, app) ||
        !ApplicationRegistration::owns(env, loaded, fid, app) ||
        !ApplicationRegistration::owns(env, app, package_field, loaded) ||
        !ApplicationRegistration::owns(env, context, app_field, app))
      return false;
    if (!ApplicationRegistration::owns(env, context, loader_field, actual)) {
      if (env->ExceptionCheck() ||
          !ApplicationRegistration::owns(env, context, loader_field, attached) ||
          !set_obj_field(env, context, ctx, "mLoader", loader_sig, actual))
        return false;
    }
    attached = actual;
    return true;
  };
  if (ok && providers)
    ok = install_target_providers(env, context, providers, envelope) && validate_owner();
  __android_log_print(ANDROID_LOG_INFO, "XrGame", "Guest bootstrap providers=%lldms ok=%d",
                      elapsed_ms(begin), int(ok));
  if (ok) ok = call_void(env, app, app_type, "onCreate", "()V") && validate_owner();
  __android_log_print(ANDROID_LOG_INFO, "XrGame", "Guest bootstrap created=%lldms ok=%d",
                      elapsed_ms(begin), int(ok));
  if (ok) {
    worker_application = env->NewGlobalRef(app);
    ok = worker_application != nullptr;
  }
  if (ok && immersive) {
    immersive_host = env->NewGlobalRef(registration.previous);
    ok = immersive_host != nullptr;
  }
  // Loader finalization may throw. Keep the Application and provider
  // registrations reversible until this last guest-context operation.
  if (ok) ok = call_void(env, context, ctx, "commitApplication", "()V");
  if (!ok) {
    if (env->ExceptionCheck()) clear_exception(env, "retain Application owner");
    // A guest can register from attachBaseContext before its Application
    // becomes the outer Context, and again during provider or app startup.
    // Immersive contexts use host-owned dispatchers and must stay intact.
    if (!immersive && base[0].l) {
      jvalue rollback[3]{};
      rollback[0].l = loaded;
      rollback[1].l = base[0].l;
      rollback[2].l = app;
      call_void(env, context, ctx, "discardApplicationReceivers",
                "(Ljava/lang/Object;Landroid/content/Context;Landroid/content/Context;)V", rollback);
      if (env->ExceptionCheck()) clear_exception(env, "discard failed receiver registrations");
    }
    registration.rollback(env, app);
    ApplicationRegistration::restore(env, app, package_field, loaded, previous_package);
    ApplicationRegistration::restore(env, loaded, fid, app, nullptr);
    ApplicationRegistration::restore(env, context, app_field, app, previous_app);
    if (attached)
      ApplicationRegistration::restore(env, context, loader_field, attached, previous_loader);
    return nullptr;
  }
  return attached;
}
}  // namespace

jobject ready_worker_package(JNIEnv* env) {
  return phase.load(std::memory_order_acquire) == InitPhase::ready && worker_package
             ? env->NewLocalRef(worker_package) : nullptr;
}

// Never reparse a live worker into a second ApplicationInfo. Compare
// complete strings, including the image path, before sharing metadata.
jobject worker_application_info(JNIEnv* env, jobject loaded, const char* package,
                                const char* apk, const char* process) {
  if (!loaded || !selected_layout_for(package, apk) || env->PushLocalFrame(8) < 0)
    return nullptr;
  auto info = jni_call_object(env, loaded, "getApplicationInfo",
                              "()Landroid/content/pm/ApplicationInfo;");
  auto type = info ? env->GetObjectClass(info) : nullptr;
  auto matches = [&](const char* field, const char* expected) {
    auto value = static_cast<jstring>(get_obj_field(env, info, type, field, "Ljava/lang/String;"));
    if (!value) return false;
    auto chars = env->GetStringUTFChars(value, nullptr);
    if (!chars) return false;
    const bool same = strcmp(chars, expected) == 0;
    env->ReleaseStringUTFChars(value, chars);
    return same;
  };
  char virtual_apk[320] = {};
  snprintf(virtual_apk, sizeof(virtual_apk), "/data/app/%s-1/base.apk", package);
  const bool valid = type && matches("packageName", package) &&
                     (matches("sourceDir", apk) || matches("sourceDir", virtual_apk)) &&
                     (!process || matches("processName", process));
  return env->PopLocalFrame(valid ? info : nullptr);
}

jobject ready_worker_application(JNIEnv* env, jobject info) {
  auto loaded = ready_worker_package(env);
  if (!loaded || !info) return nullptr;
  auto type = env->GetObjectClass(loaded);
  if (!type) return nullptr;
  auto actual = call_obj(env, loaded, type, "getApplicationInfo",
                         "()Landroid/content/pm/ApplicationInfo;");
  if (env->ExceptionCheck() || !env->IsSameObject(actual, info)) return nullptr;
  auto app_field = env->GetFieldID(type, "mApplication", "Landroid/app/Application;");
  auto app_type = app_field ? env->FindClass("android/app/Application") : nullptr;
  auto owner = app_type ? env->GetFieldID(app_type, "mLoadedApk", "Landroid/app/LoadedApk;") : nullptr;
  if (!owner || !owns_worker_application(env, loaded, app_field, worker_application, owner))
    return nullptr;
  return env->NewLocalRef(worker_application);
}

jobject prepare_target_application(JNIEnv* env, jobject loaded, jobject context,
                                   jobject& loader, const char* name, jobject archive,
                                   jobject entry, jobject envelope, bool immersive) {
  if (!loaded || !context || !loader) return nullptr;
  InitPhase observed = InitPhase::idle;
  bool reuse = !phase.compare_exchange_strong(observed, InitPhase::initializing);
  if (reuse && (observed != InitPhase::ready || !env->IsSameObject(loaded, worker_package))) {
    host_log("Application unavailable for %s phase=%d", name, int(observed));
    return nullptr;
  }
  if (env->PushLocalFrame(48) != JNI_OK) {
    clear_exception(env, "application local frame");
    if (!reuse) phase.store(InitPhase::idle);
    return nullptr;
  }
  if (!reuse) {
    bind_guest_target();
    worker_package = env->NewGlobalRef(loaded);
  }
  jobjectArray providers = nullptr;
  bool ok = worker_package && !env->ExceptionCheck();
  if (ok && !reuse && archive) {
    jclass pkg = env->GetObjectClass(archive);
    auto field = pkg ? env->GetFieldID(pkg, "providers", "[Landroid/content/pm/ProviderInfo;") : nullptr;
    if (field) providers = static_cast<jobjectArray>(env->GetObjectField(archive, field));
    ok = field && !env->ExceptionCheck();
    // The factory and Application constructor can query the current process
    // before attach. Reserve names only. Instances still require attachment.
    if (ok && providers) {
      jvalue declarations[1]{};
      declarations[0].l = providers;
      auto ctx = env->GetObjectClass(context);
      ok = ctx && call_void(env, context, ctx, "reserveProviderAuthorities",
                            "([Landroid/content/pm/ProviderInfo;)V", declarations);
    }
    if (ok && !immersive) {
      auto ctx = env->GetObjectClass(context);
      jvalue arg[1]{};
      arg[0].l = archive;
      ok = ctx && call_void(env, context, ctx, "enterApplicationLoader",
                           "(Landroid/content/pm/PackageInfo;)V", arg);
    }
  }
  auto attached = ok ? prepare_application_loader(
      env, loaded, context, loader, name, providers, entry, envelope, immersive, reuse) : nullptr;
  if (env->ExceptionCheck()) {
    clear_exception(env, "application initialization");
    attached = nullptr;
  }
  // This includes early factory failures before the Application owns a base.
  if (!attached && providers) {
    auto ctx = env->GetObjectClass(context);
    if (ctx) call_void(env, context, ctx, "discardProviders", "()V");
    if (env->ExceptionCheck()) clear_exception(env, "discard failed provider batch");
  }
  attached = env->PopLocalFrame(attached);
  if (!reuse) {
    if (!attached) {
      // Keep NC1's observer for host callbacks, but retire the failed
      // guest policy even when its archive declared no providers.
      auto owner = env->GetObjectClass(context);
      if (owner) {
        if (archive && !immersive)
          call_void(env, context, owner, "rollbackApplicationLoader", "()V");
        call_void(env, context, owner, "discardActivityManagerRouting", "()V");
        env->DeleteLocalRef(owner);
      }
      if (env->ExceptionCheck()) clear_exception(env, "discard guest ActivityManager routing");
      if (worker_application) env->DeleteGlobalRef(worker_application);
      if (worker_package) env->DeleteGlobalRef(worker_package);
      if (immersive_host) env->DeleteGlobalRef(immersive_host);
      immersive_host = worker_application = worker_package = nullptr;
    }
    phase.store(attached ? InitPhase::ready : InitPhase::failed, std::memory_order_release);
  }
  if (!attached) {
    host_log("Application initialization failed for %s", name);
    return nullptr;
  }
  // A failed lease write leaves the Android registrations intact. Retry
  // their snapshot only after the same Application has passed validation.
  if (!immersive && !service::publish_registrations())
    host_log("Application ready but receiver registration publication failed");
  env->DeleteLocalRef(loader);
  loader = attached;
  return env->NewLocalRef(worker_application);
}

jobject instantiate_activity(JNIEnv* env, jobject loaded, jobject loader, const char* name,
                              jobject intent) {
  if (!intent || env->PushLocalFrame(12) != JNI_OK) return nullptr;
  jclass type = env->GetObjectClass(loaded);
  auto factory = type ? app_factory(env, loaded, type) : nullptr;
  auto factory_type = factory ? env->GetObjectClass(factory) : nullptr;
  jvalue args[3]{};
  args[0].l = loader;
  args[1].l = factory_type ? new_jstring(env, name) : nullptr;
  args[2].l = intent;
  jobject component = nullptr;
  if (args[1].l) {
    component = call_obj(env, factory, factory_type, "instantiateActivity",
                   "(Ljava/lang/ClassLoader;Ljava/lang/String;Landroid/content/Intent;)Landroid/app/Activity;", args);
  }
  if (env->ExceptionCheck()) clear_exception(env, "component factory");
  return env->PopLocalFrame(component);
}

}  // namespace desk::host

extern "C" JNIEXPORT jobject JNICALL
Java_com_xrdroid_venture_XrStubServiceHost_prepareApplication(
    JNIEnv* env, jclass, jobject loaded, jobject context, jobject loader,
    jstring name, jobject archive, jobject envelope, jobject entry) {
  if (!loaded || !context || !loader || !name) return nullptr;
  auto local = env->NewLocalRef(loader);
  if (!local) return nullptr;
  auto chars = env->GetStringUTFChars(name, nullptr);
  if (!chars) return nullptr;
  auto app = desk::host::prepare_target_application(env, loaded, context, local,
                                                     chars, archive, entry, envelope);
  env->ReleaseStringUTFChars(name, chars);
  env->DeleteLocalRef(local);
  return app;
}
