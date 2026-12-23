#include "context.h"
#include <android/log.h>
#include <atomic>
#include <chrono>
#include "engine_internal.h"
#include "jni_support.h"
#include "target_context_dex.h"

namespace desk::host {

// Load a class from the embedded host-support dex with an
// InMemoryDexClassLoader parented to the host ClassLoader.
jclass helper_load_class(JNIEnv* env, jobject host, const char* dotted_name) {
  if (!env || !dotted_name)
    return nullptr;
  static jobject g_helper_loader = nullptr;
  jclass class_loader_cls = env->FindClass("java/lang/ClassLoader");
  if (!class_loader_cls)
    return nullptr;
  if (!g_helper_loader) {
    if (!host) {
      env->DeleteLocalRef(class_loader_cls);
      return nullptr;
    }
    jclass bb_cls = env->FindClass("java/nio/ByteBuffer");
    jclass ctx_cls = env->FindClass("android/content/Context");
    jclass loader_cls = env->FindClass("dalvik/system/InMemoryDexClassLoader");
    if (!bb_cls || !ctx_cls || !loader_cls) {
      clear_exception(env, "helper dex classes");
      if (bb_cls) env->DeleteLocalRef(bb_cls);
      if (ctx_cls) env->DeleteLocalRef(ctx_cls);
      if (loader_cls) env->DeleteLocalRef(loader_cls);
      env->DeleteLocalRef(class_loader_cls);
      return nullptr;
    }
    jobject buffer = env->NewDirectByteBuffer(
        const_cast<unsigned char*>(kHelperDex),
        static_cast<jlong>(kHelperDexSize));
    jobject parent = call_obj(env, host, ctx_cls, "getClassLoader",
                              "()Ljava/lang/ClassLoader;");
    jmethodID ctor = env->GetMethodID(
        loader_cls, "<init>",
        "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V");
    jobject loader = nullptr;
    if (ctor)
      loader = env->NewObject(loader_cls, ctor, buffer, parent);
    if (env->ExceptionCheck()) {
      clear_exception(env, "InMemoryDexClassLoader");
      loader = nullptr;
    }
    if (loader) {
      g_helper_loader = env->NewGlobalRef(loader);
      env->DeleteLocalRef(loader);
    }
    if (parent)
      env->DeleteLocalRef(parent);
    if (buffer)
      env->DeleteLocalRef(buffer);
    env->DeleteLocalRef(loader_cls);
    env->DeleteLocalRef(ctx_cls);
    env->DeleteLocalRef(bb_cls);
    if (!g_helper_loader) {
      env->DeleteLocalRef(class_loader_cls);
      return nullptr;
    }
  }
  jclass result = nullptr;
  jmethodID load_class = env->GetMethodID(
      class_loader_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
  if (load_class) {
    jstring name = static_cast<jstring>(new_jstring(env, dotted_name));
    result = static_cast<jclass>(
        env->CallObjectMethod(g_helper_loader, load_class, name));
    if (env->ExceptionCheck()) {
      clear_exception(env, dotted_name);
      result = nullptr;
    }
    env->DeleteLocalRef(name);
  } else {
    clear_exception(env, "ClassLoader.loadClass lookup");
  }
  env->DeleteLocalRef(class_loader_cls);
  return result;
}

jobject create_target_context(JNIEnv* env, jobject host, jobject resources,
                              jobject target_loader, jobject app_info,
                              const char* pkg) {
  // XRDroid host context: same TargetContext overrides plus the private
  // storage roots resolved by XrGuestLayout (the native path table maps the
  // same roots).  Fall back to the original helper class if unavailable.
  jclass cls = helper_load_class(env, host, "com.xrdroid.venture.XrStubContext");
  if (!cls) {
    clear_exception(env, "XrStubContext");
    cls = helper_load_class(env, host, "com.sanbuff.stub.TargetContext");
  }
  if (!cls)
    return nullptr;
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

void install_host_support(JNIEnv* env, jobject host) {
  static bool installed = false;
  if (installed || !env || !host)
    return;
  installed = true;
  jclass cls = helper_load_class(env, host, "com.sanbuff.stub.HostSupport");
  if (!cls)
    return;
  jmethodID filter = env->GetStaticMethodID(cls, "installUncaughtFilter", "()V");
  if (filter) {
    env->CallStaticVoidMethod(cls, filter);
    if (env->ExceptionCheck())
      clear_exception(env, "installUncaughtFilter");
  } else {
    clear_exception(env, "installUncaughtFilter lookup");
  }
  jmethodID proxy = env->GetStaticMethodID(
      cls, "installContentServiceProxy", "(Landroid/app/Activity;)V");
  if (proxy) {
    env->CallStaticVoidMethod(cls, proxy, host);
    if (env->ExceptionCheck())
      clear_exception(env, "installContentServiceProxy");
  } else {
    clear_exception(env, "installContentServiceProxy lookup");
  }
  env->DeleteLocalRef(cls);
}

void install_window_callback(JNIEnv* env, jobject host, jobject target) {
  if (!env || !host || !target)
    return;
  jclass cls = helper_load_class(env, host, "com.sanbuff.stub.HostSupport");
  if (!cls)
    return;
  jmethodID mid = env->GetStaticMethodID(
      cls, "installWindowCallback",
      "(Landroid/app/Activity;Landroid/app/Activity;)V");
  if (mid) {
    env->CallStaticVoidMethod(cls, mid, host, target);
    if (env->ExceptionCheck())
      clear_exception(env, "installWindowCallback");
  } else {
    clear_exception(env, "installWindowCallback lookup");
  }
  env->DeleteLocalRef(cls);
}
jobject make_application_info(JNIEnv* env, jobject host, jobject archive_app,
                              const char* pkg, const char* apk,
                              const char* native_dir, const char* app_class) {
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
    set_string_field(env, info, ai_cls, "sourceDir", apk);
    set_string_field(env, info, ai_cls, "publicSourceDir", apk);
    char data_dir[512] = {};
    char device_dir[512] = {};
    jobject host_app = jni_call_object(env, host, "getApplication",
                                       "()Landroid/app/Application;");
    if (host_app && env->ExceptionCheck()) {
      clear_exception(env, "getApplication");
      host_app = nullptr;
    }
    if (!host_app)
      host_app = call_obj(env, host, env->FindClass("android/content/Context"),
                          "getApplicationContext",
                          "()Landroid/content/Context;");
    jobject owner = host_app ? host_app : host;
    jobject app_info = jni_call_object(
        env, owner, "getApplicationInfo",
        "()Landroid/content/pm/ApplicationInfo;");
    if (app_info) {
      jclass ha_cls = env->GetObjectClass(app_info);
      if (ha_cls) {
        read_string_field(env, app_info, ha_cls, "dataDir", data_dir,
                          sizeof(data_dir));
        read_string_field(env, app_info, ha_cls, "deviceProtectedDataDir",
                          device_dir, sizeof(device_dir));
      }
      if (ha_cls)
        env->DeleteLocalRef(ha_cls);
      env->DeleteLocalRef(app_info);
    }
    if (host_app)
      env->DeleteLocalRef(host_app);
    if (data_dir[0]) {
      // Guest data lives under <hostData>/app_xrdroid/<pkg> (the same roots
      // XrGuestLayout/XrStubContext expose and the seccomp path table maps).
      char guest_data[900] = {};
      char guest_device[900] = {};
      if (pkg && pkg[0])
        snprintf(guest_data, sizeof(guest_data), "%s/app_xrdroid/%s",
                 data_dir, pkg);
      else
        snprintf(guest_data, sizeof(guest_data), "%s", data_dir);
      const char* device_base = device_dir[0] ? device_dir : data_dir;
      if (pkg && pkg[0])
        snprintf(guest_device, sizeof(guest_device), "%s/app_xrdroid/%s",
                 device_base, pkg);
      else
        snprintf(guest_device, sizeof(guest_device), "%s", device_base);
      set_string_field(env, info, ai_cls, "dataDir", guest_data);
      set_string_field(env, info, ai_cls, "deviceProtectedDataDir", guest_device);
      set_string_field(env, info, ai_cls, "credentialProtectedDataDir", guest_data);
    }
    if (native_dir && native_dir[0])
      set_string_field(env, info, ai_cls, "nativeLibraryDir", native_dir);
    if (app_class && app_class[0])
      set_string_field(env, info, ai_cls, "className", app_class);
    set_string_field(env, info, ai_cls, "processName", pkg);
    set_int_field(env, info, ai_cls, "uid", static_cast<jint>(getuid()));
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

jobject prepare_application_impl(JNIEnv* env, jobject loaded, jobject context,
                                 jobject& loader, const char* name, jobjectArray providers,
                                   jobject envelope, bool immersive, bool reuse) {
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
  // Application.attach unwraps ContextWrapper to the host ContextImpl.
  // Our wrapper instead belongs to the guest LoadedApk. Reproduce the
  // back-reference explicitly, without modifying the host ContextImpl.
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
    if (!attached || !current_worker_application(env) ||
        !ApplicationRegistration::owns(env, loaded, fid, app) ||
        !ApplicationRegistration::owns(env, app, package_field, loaded) ||
        !ApplicationRegistration::owns(env, context, app_field, previous_app) ||
        !ApplicationRegistration::owns(env, context, loader_field, previous_loader) ||
        !set_obj_field(env, context, ctx, "mLoader", loader_sig, attached))
      return nullptr;
    if (!set_obj_field(env, context, ctx, "mApp", app_sig, app)) {
      env->SetObjectField(context, loader_field, previous_loader);
      return nullptr;
    }
    return app;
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
  jvalue base[1]{};
  base[0].l = context;
  bool ok = call_void(env, app, app_type, "attachBaseContext", "(Landroid/content/Context;)V", base);
  if (ok) {
    ok = ApplicationRegistration::owns(env, app, package_field, previous_package) &&
         ApplicationRegistration::owns(env, loaded, fid, nullptr) &&
         ApplicationRegistration::owns(env, context, app_field, app);
  }
  if (ok) {
    env->SetObjectField(app, package_field, loaded);
    ok = !env->ExceptionCheck();
  }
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
  if (ok) ok = registration.publish(env, app, immersive);
  // Both provider callbacks and Application.onCreate may replace framework
  // objects. Never commit a displaced instance or reuse an obsolete loader.
  auto validate_owner = [&]() {
    jobject actual = call_obj(env, loaded, type, "getClassLoader", "()Ljava/lang/ClassLoader;");
    if (!actual || !registration.current(env, app) ||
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
  if (!ok) {
    if (env->ExceptionCheck()) clear_exception(env, "retain Application owner");
    registration.rollback(env, app);
    // Provider installation precedes Application.onCreate. Do not let a
    // failed worker continue exporting its transports on new service routes.
    if (providers) {
      call_void(env, context, ctx, "discardProviders", "()V");
      if (env->ExceptionCheck()) clear_exception(env, "discard failed provider batch");
    }
    ApplicationRegistration::restore(env, app, package_field, loaded, previous_package);
    ApplicationRegistration::restore(env, loaded, fid, app, nullptr);
    ApplicationRegistration::restore(env, context, app_field, app, previous_app);
    if (attached)
      ApplicationRegistration::restore(env, context, loader_field, attached, previous_loader);
    return nullptr;
  }
  // Return the loader through the context across the local JNI frame.
  return app;
}
}  // namespace

jobject ready_worker_package(JNIEnv* env) {
  return phase.load(std::memory_order_acquire) == InitPhase::ready && worker_package
             ? env->NewLocalRef(worker_package) : nullptr;
}

jobject prepare_target_application(JNIEnv* env, jobject loaded, jobject context,
                                   jobject& loader, const char* name, jobject archive,
                                   jobject envelope, bool immersive) {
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
  if (!reuse) worker_package = env->NewGlobalRef(loaded);
  jobjectArray providers = nullptr;
  jclass ctx = nullptr;
  bool bound = false;
  bool ok = worker_package && !env->ExceptionCheck();
  if (ok && !reuse && archive) {
    jclass pkg = env->GetObjectClass(archive);
    auto field = pkg ? env->GetFieldID(pkg, "providers", "[Landroid/content/pm/ProviderInfo;") : nullptr;
    if (field) providers = static_cast<jobjectArray>(env->GetObjectField(archive, field));
    ok = field && !env->ExceptionCheck();
    if (ok && !immersive) {
      ctx = env->GetObjectClass(context);
      jvalue arg[1]{};
      arg[0].l = archive;
      bound = ctx && call_void(env, context, ctx, "enterApplicationLoader",
                              "(Landroid/content/pm/PackageInfo;)V", arg);
      ok = bound;
    }
  }
  auto app = ok ? prepare_application_impl(
      env, loaded, context, loader, name, providers, envelope, immersive, reuse) : nullptr;
  if (env->ExceptionCheck()) {
    clear_exception(env, "application initialization");
    app = nullptr;
  }
  if (bound) {
    jvalue arg[1]{};
    arg[0].z = app != nullptr;
    if (!call_void(env, context, ctx, "finishApplicationLoader", "(Z)V", arg))
      app = nullptr;
  }
  app = env->PopLocalFrame(app);
  if (app) {
    auto type = env->GetObjectClass(context);
    auto attached = get_obj_field(env, context, type, "mLoader", "Ljava/lang/ClassLoader;");
    if (type) env->DeleteLocalRef(type);
    if (attached) {
      env->DeleteLocalRef(loader);
      loader = attached;
    } else {
      env->DeleteLocalRef(app);
      app = nullptr;
    }
  }
  if (!reuse) {
    if (!app) {
      if (worker_application) env->DeleteGlobalRef(worker_application);
      if (worker_package) env->DeleteGlobalRef(worker_package);
      if (immersive_host) env->DeleteGlobalRef(immersive_host);
      immersive_host = worker_application = worker_package = nullptr;
    }
    phase.store(app ? InitPhase::ready : InitPhase::failed, std::memory_order_release);
  }
  if (!app) host_log("Application initialization failed for %s", name);
  return app;
}

jobject instantiate_component(JNIEnv* env, jobject loaded, jobject loader, const char* name,
                              jobject intent, bool receiver) {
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
    component = receiver
        ? call_obj(env, factory, factory_type, "instantiateReceiver",
                   "(Ljava/lang/ClassLoader;Ljava/lang/String;Landroid/content/Intent;)Landroid/content/BroadcastReceiver;", args)
        : call_obj(env, factory, factory_type, "instantiateActivity",
                   "(Ljava/lang/ClassLoader;Ljava/lang/String;Landroid/content/Intent;)Landroid/app/Activity;", args);
  }
  if (env->ExceptionCheck()) clear_exception(env, "component factory");
  return env->PopLocalFrame(component);
}

}  // namespace desk::host

extern "C" JNIEXPORT jobject JNICALL
Java_com_xrdroid_venture_XrStubServiceHost_prepareApplication(
    JNIEnv* env, jclass, jobject loaded, jobject context, jobject loader,
    jstring name, jobject archive, jobject envelope) {
  if (!loaded || !context || !loader || !name) return nullptr;
  auto local = env->NewLocalRef(loader);
  if (!local) return nullptr;
  auto chars = env->GetStringUTFChars(name, nullptr);
  if (!chars) return nullptr;
  auto app = desk::host::prepare_target_application(env, loaded, context, local,
                                                     chars, archive, envelope);
  env->ReleaseStringUTFChars(name, chars);
  env->DeleteLocalRef(local);
  return app;
}
