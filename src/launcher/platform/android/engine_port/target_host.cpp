// In-process target Application / Activity hosting.
//
// The engine hosts the target package's Application and launcher Activity
// inside the stub Activity process.  Target framework objects are created
// through the real ActivityThread / LoadedApk / ContextImpl pipeline so the
// hosted target sees its own package, resources, class loader, providers and
// native library directory, and is attached to the target's LoadedApk just
// like the Service dispatch path in device_profile.cpp.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include "target_context_dex.h"

#include <dlfcn.h>
#include <string>
#include <elf.h>
#include <link.h>
#include <sys/mman.h>

namespace desk {

namespace {

// ---------------------------------------------------------------------------
// Small JNI helpers
// ---------------------------------------------------------------------------
void host_log(const char* fmt, ...) {
  char path[700] = {};
  if (!build_private_path("target_host.log", path, sizeof(path)))
    return;
  FILE* fp = fopen(path, "a");
  if (!fp)
    return;
  va_list ap;
  va_start(ap, fmt);
  vfprintf(fp, fmt, ap);
  va_end(ap);
  fputc('\n', fp);
  fclose(fp);
}

void clear_exception(JNIEnv* env, const char* where) {
  if (!env || !env->ExceptionCheck())
    return;
  jthrowable ex = env->ExceptionOccurred();
  env->ExceptionClear();
  char msg[512] = {};
  if (ex) {
    jclass ex_cls = env->GetObjectClass(ex);
    if (ex_cls) {
      jmethodID to_string =
          env->GetMethodID(ex_cls, "toString", "()Ljava/lang/String;");
      if (to_string) {
        jstring js = static_cast<jstring>(env->CallObjectMethod(ex, to_string));
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
        } else if (js) {
          jni_copy_string(env, js, msg, sizeof(msg));
          env->DeleteLocalRef(js);
        }
      }
      env->DeleteLocalRef(ex_cls);
    }
    env->DeleteLocalRef(ex);
  }
  host_log("JNI exception at %s: %s", where, msg[0] ? msg : "(none)");
}

jobject new_jstring(JNIEnv* env, const char* value) {
  return env->NewStringUTF(value ? value : "");
}

jobject get_obj_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                      const char* sig) {
  if (!env || !obj || !cls)
    return nullptr;
  jfieldID fid = env->GetFieldID(cls, name, sig);
  if (env->ExceptionCheck() || !fid) {
    clear_exception(env, name);
    return nullptr;
  }
  jobject value = env->GetObjectField(obj, fid);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
    return nullptr;
  }
  return value;
}

bool set_obj_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                   const char* sig, jobject value) {
  if (!env || !obj || !cls)
    return false;
  jfieldID fid = env->GetFieldID(cls, name, sig);
  if (env->ExceptionCheck() || !fid) {
    clear_exception(env, name);
    return false;
  }
  env->SetObjectField(obj, fid, value);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
    return false;
  }
  return true;
}

bool set_int_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                   jint value) {
  if (!env || !obj || !cls)
    return false;
  jfieldID fid = env->GetFieldID(cls, name, "I");
  if (env->ExceptionCheck() || !fid) {
    clear_exception(env, name);
    return false;
  }
  env->SetIntField(obj, fid, value);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
    return false;
  }
  return true;
}

bool set_boolean_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                       jboolean value) {
  if (!env || !obj || !cls)
    return false;
  jfieldID fid = env->GetFieldID(cls, name, "Z");
  if (env->ExceptionCheck() || !fid) {
    clear_exception(env, name);
    return false;
  }
  env->SetBooleanField(obj, fid, value);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
    return false;
  }
  return true;
}

bool set_string_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                      const char* value) {
  if (!env || !obj || !cls || !value)
    return false;
  jobject js = new_jstring(env, value);
  if (!js)
    return false;
  bool ok = set_obj_field(env, obj, cls, name, "Ljava/lang/String;", js);
  env->DeleteLocalRef(js);
  return ok;
}

jobject call_obj(JNIEnv* env, jobject obj, jclass cls, const char* name,
                 const char* sig, jvalue* args = nullptr) {
  if (!env || !obj || !cls)
    return nullptr;
  jmethodID mid = env->GetMethodID(cls, name, sig);
  if (env->ExceptionCheck() || !mid) {
    clear_exception(env, name);
    return nullptr;
  }
  jobject result = env->CallObjectMethodA(obj, mid, args);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
    return nullptr;
  }
  return result;
}

bool call_void(JNIEnv* env, jobject obj, jclass cls, const char* name,
               const char* sig, jvalue* args = nullptr) {
  if (!env || !obj || !cls)
    return false;
  jmethodID mid = env->GetMethodID(cls, name, sig);
  if (env->ExceptionCheck() || !mid) {
    clear_exception(env, name);
    return false;
  }
  env->CallVoidMethodA(obj, mid, args);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
    return false;
  }
  return true;
}

jobject class_for_name(JNIEnv* env, const char* dotted, jobject loader) {
  jclass cls_cls = env->FindClass("java/lang/Class");
  if (!cls_cls)
    return nullptr;
  jmethodID for_name = env->GetStaticMethodID(
      cls_cls, "forName",
      "(Ljava/lang/String;ZLjava/lang/ClassLoader;)Ljava/lang/Class;");
  jobject result = nullptr;
  if (for_name) {
    jstring name = static_cast<jstring>(new_jstring(env, dotted));
    jvalue args[3];
    args[0].l = name;
    args[1].z = JNI_TRUE;
    args[2].l = loader;
    result = env->CallStaticObjectMethodA(cls_cls, for_name, args);
    if (env->ExceptionCheck()) {
      clear_exception(env, dotted);
      result = nullptr;
    }
    env->DeleteLocalRef(name);
  } else {
    clear_exception(env, "Class.forName lookup");
  }
  env->DeleteLocalRef(cls_cls);
  return result;
}

jobject new_instance(JNIEnv* env, jobject clazz) {
  if (!env || !clazz)
    return nullptr;
  jclass cls_cls = env->FindClass("java/lang/Class");
  jclass obj_cls = env->FindClass("java/lang/Object");
  jobject instance = nullptr;
  jobject ctor = nullptr;
  jobjectArray empty_types = nullptr;
  if (!cls_cls || !obj_cls) {
    clear_exception(env, "new_instance classes");
    goto done;
  }
  {
    jmethodID get_ctor = env->GetMethodID(
        cls_cls, "getDeclaredConstructor",
        "([Ljava/lang/Class;)Ljava/lang/reflect/Constructor;");
    if (!get_ctor) {
      clear_exception(env, "getDeclaredConstructor lookup");
      goto done;
    }
    empty_types = env->NewObjectArray(0, cls_cls, nullptr);
    ctor = env->CallObjectMethod(clazz, get_ctor, empty_types);
    if (env->ExceptionCheck()) {
      clear_exception(env, "getDeclaredConstructor");
      ctor = nullptr;
      goto done;
    }
  }
  if (ctor) {
    jclass ctor_cls = env->FindClass("java/lang/reflect/Constructor");
    jclass acc_cls = env->FindClass("java/lang/reflect/AccessibleObject");
    jmethodID set_acc =
        acc_cls ? env->GetMethodID(acc_cls, "setAccessible", "(Z)V") : nullptr;
    if (set_acc) {
      env->CallVoidMethod(ctor, set_acc, JNI_TRUE);
      if (env->ExceptionCheck())
        clear_exception(env, "Constructor.setAccessible");
    }
    jmethodID new_inst = ctor_cls ? env->GetMethodID(
                                       ctor_cls, "newInstance",
                                       "([Ljava/lang/Object;)Ljava/lang/Object;")
                                  : nullptr;
    if (new_inst) {
      jobjectArray empty_args = env->NewObjectArray(0, obj_cls, nullptr);
      instance = env->CallObjectMethod(ctor, new_inst, empty_args);
      if (env->ExceptionCheck()) {
        clear_exception(env, "Constructor.newInstance");
        instance = nullptr;
      }
      env->DeleteLocalRef(empty_args);
    } else {
      clear_exception(env, "Constructor.newInstance lookup");
    }
    if (ctor_cls)
      env->DeleteLocalRef(ctor_cls);
    if (acc_cls)
      env->DeleteLocalRef(acc_cls);
  }
done:
  if (ctor)
    env->DeleteLocalRef(ctor);
  if (empty_types)
    env->DeleteLocalRef(empty_types);
  if (cls_cls)
    env->DeleteLocalRef(cls_cls);
  if (obj_cls)
    env->DeleteLocalRef(obj_cls);
  return instance;
}

jobject box_int(JNIEnv* env, jint value) {
  jclass cls = env->FindClass("java/lang/Integer");
  if (!cls)
    return nullptr;
  jmethodID value_of =
      env->GetStaticMethodID(cls, "valueOf", "(I)Ljava/lang/Integer;");
  jobject result =
      value_of ? env->CallStaticObjectMethod(cls, value_of, value) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    result = nullptr;
  }
  env->DeleteLocalRef(cls);
  return result;
}

jobject box_bool(JNIEnv* env, jboolean value) {
  jclass cls = env->FindClass("java/lang/Boolean");
  if (!cls)
    return nullptr;
  jmethodID value_of =
      env->GetStaticMethodID(cls, "valueOf", "(Z)Ljava/lang/Boolean;");
  jobject result =
      value_of ? env->CallStaticObjectMethod(cls, value_of, value) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    result = nullptr;
  }
  env->DeleteLocalRef(cls);
  return result;
}

jobject box_long(JNIEnv* env, jlong value) {
  jclass cls = env->FindClass("java/lang/Long");
  if (!cls)
    return nullptr;
  jmethodID value_of =
      env->GetStaticMethodID(cls, "valueOf", "(J)Ljava/lang/Long;");
  jobject result =
      value_of ? env->CallStaticObjectMethod(cls, value_of, value) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    result = nullptr;
  }
  env->DeleteLocalRef(cls);
  return result;
}

bool read_string_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                       char* out, size_t size) {
  jobject value = get_obj_field(env, obj, cls, name, "Ljava/lang/String;");
  if (!value)
    return false;
  bool ok = jni_copy_string(env, static_cast<jstring>(value), out, size);
  env->DeleteLocalRef(value);
  return ok && out[0];
}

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

// ---------------------------------------------------------------------------
// Hosting state
// ---------------------------------------------------------------------------
constexpr int kMaxPrevActivities = 15;

struct HostState {
  bool used = false;
  unsigned long long serial = 0;
  jobject host = nullptr;      // global ref to StubActivity
  jobject token = nullptr;     // global ref to host Activity token
  jobject activity = nullptr;  // global ref to current target Activity
  jobject app = nullptr;       // global ref to target Application
  jobject app_info = nullptr;  // global ref to target ApplicationInfo
  jobject instr = nullptr;     // global ref to Instrumentation facade
  jobject record = nullptr;    // global ref to ActivityClientRecord snapshot
  bool created = false;
  bool started = false;
  bool resumed = false;
  bool transition = false;
  char pkg[256] = {};
  char cls[256] = {};
  char apk_path[1024] = {};
  char native_dir[512] = {};
  char app_class[256] = {};
  // In-process target Activity back stack: frames below the current top.
  jobject prev_activity[kMaxPrevActivities] = {};
  jobject prev_decor[kMaxPrevActivities] = {};
  jobject prev_instr[kMaxPrevActivities] = {};
  jobject prev_state[kMaxPrevActivities] = {};
  jint prev_request_code[kMaxPrevActivities] = {};
  bool prev_created[kMaxPrevActivities] = {};
  bool prev_started[kMaxPrevActivities] = {};
  bool prev_resumed[kMaxPrevActivities] = {};
  bool prev_result_delivered[kMaxPrevActivities] = {};
  int prev_count = 0;
  jmethodID perform_launch = nullptr;
  jmethodID handle_launch = nullptr;
  jmethodID handle_bind = nullptr;
  jmethodID tx_schedule = nullptr;
  jmethodID tx_obtain = nullptr;
  jmethodID tx_add_callback = nullptr;
  // Deferred Activity.finish()/back requests received while a stack
  // transition is running.  action: 1=finishActivity, 2=backRoot.
  int deferred_action = 0;
  jint deferred_result_code = 0;
  jint deferred_finish_task = 0;
  jobject deferred_result_data = nullptr;
};

constexpr int kMaxHostSessions = 12;
HostState g_hosts[kMaxHostSessions];
unsigned long long g_host_serial = 0;

void delete_global(JNIEnv* env, jobject& ref) {
  if (env && ref) {
    env->DeleteGlobalRef(ref);
    ref = nullptr;
  }
}

HostState* host_state_for(JNIEnv* env, jobject host) {
  if (!env || !host)
    return nullptr;
  for (auto& st : g_hosts) {
    if (st.used && st.host &&
        env->IsSameObject(host, st.host) == JNI_TRUE)
      return &st;
  }
  return nullptr;
}

HostState* host_state_for_token(JNIEnv* env, jobject token) {
  if (!env || !token)
    return nullptr;
  for (auto& st : g_hosts) {
    if (st.used && st.token &&
        env->IsSameObject(token, st.token) == JNI_TRUE)
      return &st;
  }
  return nullptr;
}

void clear_host_state(JNIEnv* env, HostState* st) {
  if (!st)
    return;
  for (int i = 0; i < st->prev_count && i < kMaxPrevActivities; i++) {
    delete_global(env, st->prev_activity[i]);
    delete_global(env, st->prev_decor[i]);
    delete_global(env, st->prev_instr[i]);
    delete_global(env, st->prev_state[i]);
  }
  delete_global(env, st->activity);
  delete_global(env, st->app_info);
  delete_global(env, st->app);
  delete_global(env, st->instr);
  delete_global(env, st->token);
  delete_global(env, st->record);
  delete_global(env, st->host);
  delete_global(env, st->deferred_result_data);
  *st = HostState{};
}

void destroy_session(JNIEnv* env, HostState* st) {
  if (!env || !st)
    return;
  jclass icls = env->FindClass("android/app/Instrumentation");
  if (icls) {
    jvalue a[1];
    auto destroy_one = [&](jobject activity, jobject instr, bool started,
                           bool created) {
      if (!activity || !instr)
        return;
      a[0].l = activity;
      if (started)
        call_void(env, instr, icls, "callActivityOnStop",
                  "(Landroid/app/Activity;)V", a);
      if (created)
        call_void(env, instr, icls, "callActivityOnDestroy",
                  "(Landroid/app/Activity;)V", a);
    };
    destroy_one(st->activity, st->instr, st->started, st->created);
    for (int i = st->prev_count - 1; i >= 0; i--)
      destroy_one(st->prev_activity[i], st->prev_instr[i],
                  st->prev_started[i], st->prev_created[i]);
    env->DeleteLocalRef(icls);
  }
  target_host_clear_pending_results(env, st->host);
  clear_host_state(env, st);
}

HostState* alloc_host_state(JNIEnv* env) {
  for (auto& st : g_hosts) {
    if (!st.used) {
      st.used = true;
      st.serial = ++g_host_serial;
      return &st;
    }
  }
  HostState* victim = &g_hosts[0];
  for (auto& st : g_hosts) {
    if (st.serial < victim->serial)
      victim = &st;
  }
  destroy_session(env, victim);
  victim->used = true;
  victim->serial = ++g_host_serial;
  return victim;
}

void set_cached_obj_field(JNIEnv* env, jobject obj, const char* cls_name,
                          const char* name, const char* sig, jobject value) {
  if (!env || !obj || !value)
    return;
  jfieldID fid = framework_get_field(env, cls_name, name, sig, false);
  if (!fid)
    return;
  env->SetObjectField(obj, fid, value);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
  }
}

// Resolve the cached ActivityThread transaction entry points and keep a
// per-session ActivityClientRecord snapshot wired with the cached field IDs.
void framework_prepare_session(JNIEnv* env, HostState* state, jobject token,
                               jobject target_ai) {
  if (!env || !state || !state->activity)
    return;
  state->handle_bind = framework_get_method(
      env, "android/app/ActivityThread", "handleBindApplication",
      "(Landroid/app/ActivityThread$AppBindData;)V", false);
  state->perform_launch = framework_get_method(
      env, "android/app/ActivityThread", "performLaunchActivity",
      "(Landroid/app/ActivityThread$ActivityClientRecord;Landroid/content/Intent;)Landroid/app/Activity;",
      false);
  state->handle_launch = framework_get_method(
      env, "android/app/ActivityThread", "handleLaunchActivity",
      "(Landroid/app/ActivityThread$ActivityClientRecord;Landroid/app/servertransaction/PendingTransactionActions;Landroid/content/Intent;)Landroid/app/Activity;",
      false);
  state->tx_schedule = framework_get_method(
      env, "android/app/servertransaction/ClientTransaction", "schedule",
      "()V", false);
  state->tx_obtain = framework_get_method(
      env, "android/app/servertransaction/ClientTransaction", "obtain",
      "(Landroid/app/IApplicationThread;Landroid/os/IBinder;)Landroid/app/servertransaction/ClientTransaction;",
      true);
  state->tx_add_callback = framework_get_method(
      env, "android/app/servertransaction/ClientTransaction", "addCallback",
      "(Landroid/app/servertransaction/ClientTransactionItem;)V", false);
  (void)framework_get_field(env, "android/app/servertransaction/LaunchActivityItem",
                            "intent", "Landroid/content/Intent;", false);
  (void)framework_get_field(env, "android/app/servertransaction/LaunchActivityItem",
                            "mIntent", "Landroid/content/Intent;", false);
  (void)framework_get_field(env, "android/app/servertransaction/ClientTransaction",
                            "mActivityCallbacks", "Ljava/util/List;", false);
  (void)framework_get_field(env, "android/app/servertransaction/ClientTransaction",
                            "mActivityToken", "Landroid/os/IBinder;", false);
  if (state->record)
    return;
  const char* rec_name = "android/app/ActivityThread$ActivityClientRecord";
  jclass rec_cls = framework_find_class(env, rec_name);
  if (!rec_cls)
    return;
  jobject rec = env->AllocObject(rec_cls);
  if (!rec)
    return;
  set_cached_obj_field(env, rec, rec_name, "activity",
                       "Landroid/app/Activity;", state->activity);
  if (target_ai)
    set_cached_obj_field(env, rec, rec_name, "mActivityInfo",
                         "Landroid/content/pm/ActivityInfo;", target_ai);
  if (token)
    set_cached_obj_field(env, rec, rec_name, "token",
                         "Landroid/os/IBinder;", token);
  jfieldID paused = framework_get_field(env, rec_name, "paused", "Z", false);
  if (paused) {
    env->SetBooleanField(rec, paused, JNI_FALSE);
    if (env->ExceptionCheck())
      clear_exception(env, "ActivityClientRecord.paused");
  }
  jmethodID get_window = framework_get_method(
      env, "android/app/Activity", "getWindow", "()Landroid/view/Window;",
      false);
  if (get_window) {
    jobject window = env->CallObjectMethod(state->activity, get_window);
    if (env->ExceptionCheck()) {
      clear_exception(env, "Activity.getWindow");
    } else if (window) {
      set_cached_obj_field(env, rec, rec_name, "window",
                           "Landroid/view/Window;", window);
      env->DeleteLocalRef(window);
    }
  }
  state->record = env->NewGlobalRef(rec);
  env->DeleteLocalRef(rec);
}

bool host_is_changing_configurations(JNIEnv* env, jobject host) {
  if (!env || !host)
    return false;
  jclass cls = env->FindClass("android/app/Activity");
  if (!cls)
    return false;
  jmethodID mid =
      env->GetMethodID(cls, "isChangingConfigurations", "()Z");
  jboolean changing = JNI_FALSE;
  if (mid) {
    changing = env->CallBooleanMethod(host, mid);
    if (env->ExceptionCheck()) {
      clear_exception(env, "isChangingConfigurations");
      changing = JNI_FALSE;
    }
  } else {
    clear_exception(env, "isChangingConfigurations lookup");
  }
  env->DeleteLocalRef(cls);
  return changing == JNI_TRUE;
}

void prune_closed_sessions(JNIEnv* env) {
  if (!env)
    return;
  for (auto& st : g_hosts) {
    if (!st.used || !st.host)
      continue;
    if (engine_stub_host_registered(env, st.host))
      continue;
    if (!host_is_changing_configurations(env, st.host))
      destroy_session(env, &st);
  }
}

void update_record_paused(JNIEnv* env, HostState* state, jboolean paused) {
  if (!env || !state || !state->record)
    return;
  jfieldID fid = framework_get_field(
      env, "android/app/ActivityThread$ActivityClientRecord", "paused", "Z",
      false);
  if (!fid)
    return;
  env->SetBooleanField(state->record, fid, paused);
  if (env->ExceptionCheck())
    clear_exception(env, "ActivityClientRecord.paused");
}

bool adopt_target_window(JNIEnv* env, HostState* st, jobject new_host) {
  if (!env || !st || !st->activity || !new_host)
    return false;
  jclass act_cls = env->FindClass("android/app/Activity");
  jobject aw = act_cls ? call_obj(env, st->activity, act_cls, "getWindow",
                                  "()Landroid/view/Window;")
                       : nullptr;
  jobject decor = nullptr;
  if (aw) {
    jclass wcls = env->FindClass("android/view/Window");
    if (wcls) {
      decor = call_obj(env, aw, wcls, "getDecorView",
                       "()Landroid/view/View;");
      env->DeleteLocalRef(wcls);
    }
    env->DeleteLocalRef(aw);
  }
  if (decor) {
    jclass view_cls = env->FindClass("android/view/View");
    jobject parent = call_obj(env, decor, view_cls, "getParent",
                              "()Landroid/view/ViewParent;");
    if (view_cls)
      env->DeleteLocalRef(view_cls);
    if (parent) {
      jclass vg = env->FindClass("android/view/ViewGroup");
      if (vg) {
        jvalue a[1];
        a[0].l = decor;
        call_void(env, parent, vg, "removeView", "(Landroid/view/View;)V", a);
        env->DeleteLocalRef(vg);
      }
      env->DeleteLocalRef(parent);
    }
    jvalue sc[1];
    sc[0].l = decor;
    if (act_cls)
      call_void(env, new_host, act_cls, "setContentView",
                "(Landroid/view/View;)V", sc);
    env->DeleteLocalRef(decor);
  }
  if (act_cls)
    env->DeleteLocalRef(act_cls);
  install_window_callback(env, new_host, st->activity);
  delete_global(env, st->host);
  st->host = env->NewGlobalRef(new_host);
  {
    jclass tok_cls = env->FindClass("android/app/Activity");
    if (tok_cls) {
      jobject new_token = get_obj_field(env, new_host, tok_cls, "mToken",
                                        "Landroid/os/IBinder;");
      if (new_token) {
        delete_global(env, st->token);
        st->token = env->NewGlobalRef(new_token);
        jfieldID mtf = env->GetFieldID(tok_cls, "mToken",
                                       "Landroid/os/IBinder;");
        if (mtf) {
          if (st->activity)
            env->SetObjectField(st->activity, mtf, new_token);
          for (int i = 0; i < st->prev_count; i++) {
            if (st->prev_activity[i])
              env->SetObjectField(st->prev_activity[i], mtf, new_token);
          }
          if (env->ExceptionCheck())
            clear_exception(env, "adopt mToken");
        } else {
          clear_exception(env, "adopt mToken lookup");
        }
        env->DeleteLocalRef(new_token);
      }
      env->DeleteLocalRef(tok_cls);
    }
  }
  st->resumed = false;
  st->serial = ++g_host_serial;
  return true;
}

jobject make_application_info(JNIEnv* env, jobject host, jobject archive_app,
                              const char* pkg, const char* apk,
                              const char* native_dir, const char* app_class) {
  jclass ai_cls = env->FindClass("android/content/pm/ApplicationInfo");
  if (!ai_cls)
    return nullptr;
  jobject info = archive_app ? env->NewLocalRef(archive_app) : nullptr;
  if (!info) {
    jmethodID ctor = env->GetMethodID(ai_cls, "<init>", "()V");
    if (ctor) {
      info = env->NewObject(ai_cls, ctor);
      if (env->ExceptionCheck()) {
        clear_exception(env, "ApplicationInfo.<init>");
        info = nullptr;
      }
    }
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
  jobject info = archive_ai ? env->NewLocalRef(archive_ai) : nullptr;
  if (!info) {
    jmethodID ctor = env->GetMethodID(ai_cls, "<init>", "()V");
    if (ctor) {
      info = env->NewObject(ai_cls, ctor);
      if (env->ExceptionCheck()) {
        clear_exception(env, "ActivityInfo.<init>");
        info = nullptr;
      }
      if (info) {
        set_string_field(env, info, ai_cls, "packageName", pkg);
        set_string_field(env, info, ai_cls, "name", cls);
        set_boolean_field(env, info, ai_cls, "enabled", JNI_TRUE);
        set_boolean_field(env, info, ai_cls, "exported", JNI_TRUE);
      }
    }
  }
  if (info) {
    set_string_field(env, info, ai_cls, "packageName", pkg);
    set_string_field(env, info, ai_cls, "name", cls);
    jobject cur_app = get_obj_field(env, info, ai_cls, "applicationInfo",
                                    "Landroid/content/pm/ApplicationInfo;");
    if (cur_app) {
      env->DeleteLocalRef(cur_app);
    } else if (app_info) {
      set_obj_field(env, info, ai_cls, "applicationInfo",
                    "Landroid/content/pm/ApplicationInfo;", app_info);
    }
  }
  env->DeleteLocalRef(ai_cls);
  return info;
}

struct ProcessIdentityBackup {
  jobject bound = nullptr;
  jobject old_bound_process = nullptr;
  jclass at_cls = nullptr;
  jclass bound_cls = nullptr;
  bool patched_bound = false;
  bool patched_thread = false;
};

void apply_process_identity(JNIEnv* env, jclass at_cls, jobject at,
                            const char* pkg, ProcessIdentityBackup* backup) {
  if (!env || !at_cls || !at || !pkg || !backup)
    return;
  backup->at_cls = static_cast<jclass>(env->NewLocalRef(at_cls));
  jfieldID bound_fid = framework_get_field(
      env, "android/app/ActivityThread", "mBoundApplication",
      "Landroid/app/ActivityThread$AppBindData;", false);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  jobject bound = bound_fid ? env->GetObjectField(at, bound_fid)
                            : get_obj_field(env, at, at_cls,
                                            "mBoundApplication",
                                            "Landroid/app/ActivityThread$AppBindData;");
  if (bound) {
    backup->bound = bound;
    jclass bound_cls = env->GetObjectClass(bound);
    backup->bound_cls = bound_cls;
    jfieldID proc_fid = framework_get_field(
        env, "android/app/ActivityThread$AppBindData", "processName",
        "Ljava/lang/String;", false);
    if (env->ExceptionCheck())
      env->ExceptionClear();
    if (!proc_fid && bound_cls) {
      proc_fid = env->GetFieldID(bound_cls, "processName", "Ljava/lang/String;");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        proc_fid = nullptr;
      }
    }
    if (proc_fid) {
      backup->old_bound_process =
          env->GetObjectField(bound, proc_fid);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        backup->old_bound_process = nullptr;
      }
      jstring jpkg = static_cast<jstring>(new_jstring(env, pkg));
      if (jpkg) {
        env->SetObjectField(bound, proc_fid, jpkg);
        env->DeleteLocalRef(jpkg);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
        } else {
          backup->patched_bound = true;
        }
      }
    }
  }
}

void restore_process_identity(JNIEnv* env, jobject at,
                              ProcessIdentityBackup* backup) {
  if (!env || !backup)
    return;
  if (backup->patched_bound && backup->bound && backup->bound_cls) {
    jfieldID proc_fid = framework_get_field(
        env, "android/app/ActivityThread$AppBindData", "processName",
        "Ljava/lang/String;", false);
    if (env->ExceptionCheck())
      env->ExceptionClear();
    if (!proc_fid && backup->bound_cls) {
      proc_fid = env->GetFieldID(backup->bound_cls, "processName",
                                 "Ljava/lang/String;");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        proc_fid = nullptr;
      }
    }
    if (proc_fid) {
      env->SetObjectField(backup->bound, proc_fid,
                          backup->old_bound_process);
      if (env->ExceptionCheck())
        env->ExceptionClear();
    }
  }
  if (backup->old_bound_process)
    env->DeleteLocalRef(backup->old_bound_process);
  if (backup->bound)
    env->DeleteLocalRef(backup->bound);
  if (backup->bound_cls)
    env->DeleteLocalRef(backup->bound_cls);
  if (backup->at_cls)
    env->DeleteLocalRef(backup->at_cls);
  *backup = ProcessIdentityBackup{};
}

void install_target_providers(JNIEnv* env, jclass at_cls, jobject at,
                              jobject context, jobjectArray providers,
                              jobject app_info, const char* pkg) {
  if (!env || !at_cls || !at || !context || !providers || !pkg)
    return;
  jmethodID install = env->GetMethodID(
      at_cls, "installContentProviders",
      "(Landroid/content/Context;Ljava/util/List;)V");
  if (env->ExceptionCheck() || !install) {
    clear_exception(env, "installContentProviders lookup");
    return;
  }
  jclass list_cls = env->FindClass("java/util/ArrayList");
  jclass pi_cls = env->FindClass("android/content/pm/ProviderInfo");
  if (!list_cls || !pi_cls) {
    clear_exception(env, "provider list classes");
    return;
  }
  jmethodID list_ctor = env->GetMethodID(list_cls, "<init>", "()V");
  jmethodID list_add =
      env->GetMethodID(list_cls, "add", "(Ljava/lang/Object;)Z");
  jsize count = env->GetArrayLength(providers);
  for (jsize i = 0; i < count; i++) {
    jobject pi = env->GetObjectArrayElement(providers, i);
    if (!pi)
      continue;
    set_string_field(env, pi, pi_cls, "packageName", pkg);
    if (app_info)
      set_obj_field(env, pi, pi_cls, "applicationInfo",
                    "Landroid/content/pm/ApplicationInfo;", app_info);
    jobject one = list_ctor ? env->NewObject(list_cls, list_ctor) : nullptr;
    if (one && list_add) {
      env->CallBooleanMethod(one, list_add, pi);
      if (env->ExceptionCheck())
        clear_exception(env, "provider list add");
      env->CallVoidMethod(at, install, context, one);
      if (env->ExceptionCheck())
        clear_exception(env, "installContentProviders");
    }
    if (one)
      env->DeleteLocalRef(one);
    env->DeleteLocalRef(pi);
  }
  env->DeleteLocalRef(pi_cls);
  env->DeleteLocalRef(list_cls);
}

// Reflectively invoke Activity.attach(...) because its parameter list varies
// across framework releases.
bool invoke_activity_attach(JNIEnv* env, jobject activity, jobject context,
                            jobject at, jobject instrumentation, jobject token,
                            jint ident, jobject app, jobject intent,
                            jobject activity_info, jobject label) {
  jclass class_cls = env->FindClass("java/lang/Class");
  jclass method_cls = env->FindClass("java/lang/reflect/Method");
  jclass acc_cls = env->FindClass("java/lang/reflect/AccessibleObject");
  jclass obj_cls = env->FindClass("java/lang/Object");
  jobject activity_cls = nullptr;
  jobjectArray methods = nullptr;
  jobject chosen = nullptr;
  jobjectArray types = nullptr;
  jobjectArray args = nullptr;
  jobject cfg = nullptr;
  bool invoked = false;
  int chosen_count = 0;
  if (!class_cls || !method_cls || !acc_cls || !obj_cls) {
    clear_exception(env, "attach reflection classes");
    goto done;
  }
  activity_cls = class_for_name(env, "android.app.Activity", nullptr);
  if (!activity_cls) {
    clear_exception(env, "Activity class");
    goto done;
  }
  {
    jmethodID get_declared = env->GetMethodID(
        class_cls, "getDeclaredMethods", "()[Ljava/lang/reflect/Method;");
    if (!get_declared) {
      clear_exception(env, "getDeclaredMethods lookup");
      goto done;
    }
    methods = static_cast<jobjectArray>(
        env->CallObjectMethod(activity_cls, get_declared));
    if (env->ExceptionCheck()) {
      clear_exception(env, "getDeclaredMethods");
      methods = nullptr;
      goto done;
    }
  }
  {
    jmethodID m_get_name =
        env->GetMethodID(method_cls, "getName", "()Ljava/lang/String;");
    jmethodID m_get_types = env->GetMethodID(
        method_cls, "getParameterTypes", "()[Ljava/lang/Class;");
    if (!m_get_name || !m_get_types) {
      clear_exception(env, "Method metadata lookup");
      goto done;
    }
    jsize n = env->GetArrayLength(methods);
    for (jsize i = 0; i < n; i++) {
      jobject m = env->GetObjectArrayElement(methods, i);
      if (!m)
        continue;
      jstring name = static_cast<jstring>(env->CallObjectMethod(m, m_get_name));
      if (env->ExceptionCheck()) {
        clear_exception(env, "Method.getName");
        env->DeleteLocalRef(m);
        continue;
      }
      char buf[64] = {};
      jni_copy_string(env, name, buf, sizeof(buf));
      env->DeleteLocalRef(name);
      if (strcmp(buf, "attach") == 0) {
        types = static_cast<jobjectArray>(
            env->CallObjectMethod(m, m_get_types));
        if (env->ExceptionCheck()) {
          clear_exception(env, "getParameterTypes");
          types = nullptr;
          env->DeleteLocalRef(m);
          continue;
        }
        if (types && env->GetArrayLength(types) >= 10) {
          chosen = m;
          chosen_count = env->GetArrayLength(types);
          break;
        }
        if (types) {
          env->DeleteLocalRef(types);
          types = nullptr;
        }
      }
      env->DeleteLocalRef(m);
    }
  }
  if (!chosen || !types) {
    host_log("attach: no attach method found");
    goto done;
  }
  {
    jmethodID set_acc = env->GetMethodID(acc_cls, "setAccessible", "(Z)V");
    if (set_acc) {
      env->CallVoidMethod(chosen, set_acc, JNI_TRUE);
      if (env->ExceptionCheck())
        clear_exception(env, "Method.setAccessible");
    }
  }
  {
    jmethodID invoke = env->GetMethodID(
        method_cls, "invoke",
        "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;");
    jmethodID get_name =
        env->GetMethodID(class_cls, "getName", "()Ljava/lang/String;");
    if (!invoke || !get_name) {
      clear_exception(env, "Method.invoke/getName lookup");
      goto done;
    }
    args = env->NewObjectArray(chosen_count, obj_cls, nullptr);
    if (!args) {
      clear_exception(env, "args array");
      goto done;
    }
    // Configuration snapshot from target resources.
    {
      jobject resources = jni_call_object(env, app, "getResources",
                                          "()Landroid/content/res/Resources;");
      if (resources) {
        jclass res_cls = env->FindClass("android/content/res/Resources");
        jobject cfg_local = nullptr;
        if (res_cls) {
          jmethodID get_cfg = env->GetMethodID(
              res_cls, "getConfiguration", "()Landroid/content/res/Configuration;");
          if (get_cfg) {
            cfg_local = env->CallObjectMethod(resources, get_cfg);
            if (env->ExceptionCheck()) {
              clear_exception(env, "Resources.getConfiguration");
              cfg_local = nullptr;
            }
          }
          env->DeleteLocalRef(res_cls);
        }
        if (cfg_local) {
          jclass cfg_cls = env->FindClass("android/content/res/Configuration");
          if (cfg_cls) {
            jmethodID cfg_ctor = env->GetMethodID(
                cfg_cls, "<init>",
                "(Landroid/content/res/Configuration;)V");
            if (cfg_ctor) {
              cfg = env->NewObject(cfg_cls, cfg_ctor, cfg_local);
              if (env->ExceptionCheck()) {
                clear_exception(env, "new Configuration");
                cfg = nullptr;
              }
            }
            env->DeleteLocalRef(cfg_cls);
          }
          env->DeleteLocalRef(cfg_local);
        }
        env->DeleteLocalRef(resources);
      }
    }
    int ibinder_index = 0;
    for (jsize i = 0; i < chosen_count; i++) {
      jobject ptype = env->GetObjectArrayElement(types, i);
      char pname[128] = {};
      if (ptype) {
        jstring pn = static_cast<jstring>(env->CallObjectMethod(ptype, get_name));
        if (env->ExceptionCheck()) {
          clear_exception(env, "Class.getName");
        } else if (pn) {
          jni_copy_string(env, pn, pname, sizeof(pname));
          env->DeleteLocalRef(pn);
        }
        env->DeleteLocalRef(ptype);
      }
      jobject arg = nullptr;
      bool temp_arg = false;
      if (strcmp(pname, "android.content.Context") == 0) {
        arg = context;
      } else if (strcmp(pname, "android.app.ActivityThread") == 0) {
        arg = at;
      } else if (strcmp(pname, "android.app.Instrumentation") == 0) {
        arg = instrumentation;
      } else if (strcmp(pname, "android.os.IBinder") == 0) {
        arg = ibinder_index++ == 0 ? token : nullptr;
      } else if (strcmp(pname, "int") == 0) {
        arg = box_int(env, ident);
        temp_arg = true;
      } else if (strcmp(pname, "android.app.Application") == 0) {
        arg = app;
      } else if (strcmp(pname, "android.content.Intent") == 0) {
        arg = intent;
      } else if (strcmp(pname, "android.content.pm.ActivityInfo") == 0) {
        arg = activity_info;
      } else if (strcmp(pname, "java.lang.CharSequence") == 0) {
        arg = label;
      } else if (strcmp(pname, "android.content.res.Configuration") == 0) {
        arg = cfg;
      } else if (strcmp(pname, "boolean") == 0) {
        arg = box_bool(env, JNI_FALSE);
        temp_arg = true;
      } else if (strcmp(pname, "long") == 0) {
        arg = box_long(env, 0);
        temp_arg = true;
      } else if (pname[0] && strchr(pname, '.') == nullptr) {
        arg = box_int(env, 0);
        temp_arg = true;
      }
      if (arg) {
        env->SetObjectArrayElement(args, i, arg);
        if (temp_arg)
          env->DeleteLocalRef(arg);
      }
    }
    env->CallObjectMethod(chosen, invoke, activity, args);
    if (env->ExceptionCheck()) {
      clear_exception(env, "Activity.attach invoke");
    } else {
      invoked = true;
    }
  }
done:
  if (cfg)
    env->DeleteLocalRef(cfg);
  if (args)
    env->DeleteLocalRef(args);
  if (types)
    env->DeleteLocalRef(types);
  if (chosen)
    env->DeleteLocalRef(chosen);
  if (methods)
    env->DeleteLocalRef(methods);
  if (activity_cls)
    env->DeleteLocalRef(activity_cls);
  if (class_cls)
    env->DeleteLocalRef(class_cls);
  if (method_cls)
    env->DeleteLocalRef(method_cls);
  if (acc_cls)
    env->DeleteLocalRef(acc_cls);
  if (obj_cls)
    env->DeleteLocalRef(obj_cls);
  return invoked;
}

// ---------------------------------------------------------------------------
// Launch implementation
// ---------------------------------------------------------------------------
void JNICALL host_instr_note_request(JNIEnv*, jclass, jint activity_index,
                                     jint request_code) {
  engine_stub_permission_record(static_cast<int>(activity_index),
                                static_cast<int>(request_code));
}

jboolean JNICALL host_instr_start_activity(JNIEnv*, jclass, jint, jobject, jint);
jboolean JNICALL host_instr_finish_activity(JNIEnv*, jclass, jint, jint, jobject);
jint JNICALL host_ac_finish(JNIEnv*, jclass, jobject, jint, jobject, jint);
jint JNICALL host_ac_back_root(JNIEnv*, jclass, jobject);

jobject create_host_instrumentation(JNIEnv* env, jobject host,
                                    jobject delegate, jint activity_index) {
  if (!env || !host || !delegate)
    return nullptr;
  jclass cls = helper_load_class(env, host,
                                 "com.sanbuff.stub.HostInstrumentation");
  if (!cls)
    return nullptr;
  JNINativeMethod methods[] = {
      {const_cast<char*>("nativeNoteRequest"), const_cast<char*>("(II)V"),
       reinterpret_cast<void*>(host_instr_note_request)},
      {const_cast<char*>("nativeStartActivity"),
       const_cast<char*>("(ILandroid/content/Intent;I)Z"),
       reinterpret_cast<void*>(host_instr_start_activity)},
      {const_cast<char*>("nativeFinishActivity"),
       const_cast<char*>("(IILandroid/content/Intent;)Z"),
       reinterpret_cast<void*>(host_instr_finish_activity)}};
  if (env->RegisterNatives(cls, methods, 3) != JNI_OK)
    clear_exception(env, "HostInstrumentation.RegisterNatives");
  jmethodID ctor = env->GetMethodID(
      cls, "<init>", "(ILandroid/app/Instrumentation;)V");
  jobject facade = nullptr;
  if (ctor) {
    facade = env->NewObject(cls, ctor, activity_index, delegate);
    if (env->ExceptionCheck()) {
      clear_exception(env, "HostInstrumentation.<init>");
      facade = nullptr;
    }
  } else {
    clear_exception(env, "HostInstrumentation.<init> lookup");
  }
  env->DeleteLocalRef(cls);
  return facade;
}

struct LibArtPhdrInfo {
  uintptr_t base = 0;
  const ElfW(Phdr)* phdr = nullptr;
  size_t phnum = 0;
};

int find_libart_phdr(struct dl_phdr_info* info, size_t, void* data) {
  if (info->dlpi_name && strstr(info->dlpi_name, "libart.so")) {
    auto* out = static_cast<LibArtPhdrInfo*>(data);
    out->base = static_cast<uintptr_t>(info->dlpi_addr);
    out->phdr = info->dlpi_phdr;
    out->phnum = info->dlpi_phnum;
    return 1;
  }
  return 0;
}

uintptr_t normalize_dyn_ptr(uintptr_t base, uintptr_t value) {
  return value < base ? base + value : value;
}

bool find_libart_symbol(const char* name, uintptr_t* out) {
  LibArtPhdrInfo info;
  dl_iterate_phdr(find_libart_phdr, &info);
  if (!info.base || !info.phdr)
    return false;
  const ElfW(Dyn)* dyn = nullptr;
  for (size_t i = 0; i < info.phnum; i++) {
    if (info.phdr[i].p_type == PT_DYNAMIC) {
      dyn = reinterpret_cast<const ElfW(Dyn)*>(info.base +
                                               info.phdr[i].p_vaddr);
      break;
    }
  }
  if (!dyn)
    return false;
  const char* strtab = nullptr;
  const ElfW(Sym)* symtab = nullptr;
  const uint32_t* sysv_hash = nullptr;
  const uint32_t* gnu_hash = nullptr;
  for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; d++) {
    switch (d->d_tag) {
      case DT_STRTAB:
        strtab = reinterpret_cast<const char*>(
            normalize_dyn_ptr(info.base, d->d_un.d_ptr));
        break;
      case DT_SYMTAB:
        symtab = reinterpret_cast<const ElfW(Sym)*>(
            normalize_dyn_ptr(info.base, d->d_un.d_ptr));
        break;
      case DT_HASH:
        sysv_hash = reinterpret_cast<const uint32_t*>(
            normalize_dyn_ptr(info.base, d->d_un.d_ptr));
        break;
      case DT_GNU_HASH:
        gnu_hash = reinterpret_cast<const uint32_t*>(
            normalize_dyn_ptr(info.base, d->d_un.d_ptr));
        break;
      default:
        break;
    }
  }
  if (!strtab || !symtab)
    return false;
  if (sysv_hash) {
    uint32_t nchain = sysv_hash[1];
    for (uint32_t i = 0; i < nchain; i++) {
      const ElfW(Sym)& sym = symtab[i];
      if (sym.st_name && strcmp(strtab + sym.st_name, name) == 0) {
        *out = info.base + sym.st_value;
        return true;
      }
    }
  }
  if (gnu_hash) {
    uint32_t nbuckets = gnu_hash[0];
    uint32_t symoffset = gnu_hash[1];
    uint32_t bloom_size = gnu_hash[2];
    const uint8_t* gnu_bytes = reinterpret_cast<const uint8_t*>(gnu_hash + 4);
    const ElfW(Xword)* bloom =
        reinterpret_cast<const ElfW(Xword)*>(gnu_bytes);
    const uint32_t* buckets =
        reinterpret_cast<const uint32_t*>(bloom + bloom_size);
    const uint32_t* chains = buckets + nbuckets;
    uint32_t hash = 5381;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name);
         *p; ++p) {
      hash = hash * 33 + *p;
    }
    uint32_t bucket = buckets[hash % nbuckets];
    if (bucket >= symoffset) {
      const uint32_t* chain = chains + (bucket - symoffset);
      for (uint32_t idx = bucket;; ++idx, ++chain) {
        if ((*chain | 1u) == (hash | 1u)) {
          const ElfW(Sym)& sym = symtab[idx];
          if (sym.st_name && strcmp(strtab + sym.st_name, name) == 0) {
            *out = info.base + sym.st_value;
            return true;
          }
        }
        if (*chain & 1u)
          break;
      }
    }
  }
  return false;
}

void patch_hidden_api_checks() {
  static bool done = false;
  if (done)
    return;
  done = true;
  static const char* kSymbols[] = {
      "_ZN3art9hiddenapi6detail28ShouldDenyAccessToMemberImplINS_8ArtFieldEEEbPT_NS0_7ApiListENS0_12AccessMethodE",
      "_ZN3art9hiddenapi6detail28ShouldDenyAccessToMemberImplINS_9ArtMethodEEEbPT_NS0_7ApiListENS0_12AccessMethodE"};
  for (const char* name : kSymbols) {
    uintptr_t addr = 0;
    if (!find_libart_symbol(name, &addr)) {
      host_log("hiddenapi patch: symbol missing");
      continue;
    }
    uintptr_t page = addr & ~static_cast<uintptr_t>(0xfff);
    if (mprotect(reinterpret_cast<void*>(page), 0x1000,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
      host_log("hiddenapi patch: mprotect failed errno=%d", errno);
      continue;
    }
    uint32_t* code = reinterpret_cast<uint32_t*>(addr);
    code[0] = 0x52800000u;  // mov w0, #0
    code[1] = 0xd65f03c0u;  // ret
    __builtin___clear_cache(reinterpret_cast<char*>(addr),
                            reinterpret_cast<char*>(addr) + 8);
    mprotect(reinterpret_cast<void*>(page), 0x1000, PROT_READ | PROT_EXEC);
    host_log("hiddenapi patch installed");
  }
}

void ensure_java_debuggable() {
  static bool attempted = false;
  if (attempted)
    return;
  attempted = true;
  uintptr_t instance_addr = 0;
  uintptr_t setter_addr = 0;
  if (!find_libart_symbol("_ZN3art7Runtime9instance_E", &instance_addr) ||
      !find_libart_symbol("_ZN3art7Runtime17SetJavaDebuggableEb",
                          &setter_addr)) {
    host_log("java debuggable: libart symbols not found");
    return;
  }
  void* runtime = *reinterpret_cast<void**>(instance_addr);
  if (!runtime) {
    host_log("java debuggable: runtime null");
    return;
  }
  auto set_java_debuggable =
      reinterpret_cast<void (*)(void*, bool)>(setter_addr);
  set_java_debuggable(runtime, true);
  host_log("java debuggable enabled");
}

void install_activity_client_proxy(JNIEnv* env, jobject host) {
  static bool installed = false;
  if (installed || !env || !host)
    return;
  jclass ac_cls = nullptr, singleton_cls = nullptr, handler_cls = nullptr;
  jclass iface_cls = nullptr, class_cls = nullptr, proxy_cls = nullptr;
  jobject singleton = nullptr, real = nullptr;
  jobject handler = nullptr, proxy = nullptr, loader = nullptr;
  jobjectArray ifaces = nullptr;
  jfieldID singleton_fid = nullptr, known_fid = nullptr, inst_fid = nullptr;
  bool ok = false;
  ac_cls = env->FindClass("android/app/ActivityClient");
  if (!ac_cls) {
    clear_exception(env, "ActivityClient class");
    goto done;
  }
  singleton_fid = env->GetStaticFieldID(
      ac_cls, "INTERFACE_SINGLETON",
      "Landroid/app/ActivityClient$ActivityClientControllerSingleton;");
  if (!singleton_fid || env->ExceptionCheck()) {
    clear_exception(env, "ActivityClient.INTERFACE_SINGLETON");
    goto done;
  }
  singleton = env->GetStaticObjectField(ac_cls, singleton_fid);
  if (env->ExceptionCheck() || !singleton) {
    clear_exception(env, "ActivityClient singleton");
    goto done;
  }
  singleton_cls = env->GetObjectClass(singleton);
  if (!singleton_cls)
    goto done;
  known_fid = env->GetFieldID(singleton_cls, "mKnownInstance",
                              "Landroid/app/IActivityClientController;");
  if (!known_fid || env->ExceptionCheck()) {
    clear_exception(env, "mKnownInstance lookup");
    known_fid = nullptr;
  }
  inst_fid = env->GetFieldID(singleton_cls, "mInstance", "Ljava/lang/Object;");
  if (!inst_fid || env->ExceptionCheck()) {
    clear_exception(env, "mInstance lookup");
    inst_fid = nullptr;
  }
  if (known_fid) {
    real = env->GetObjectField(singleton, known_fid);
    if (env->ExceptionCheck()) {
      clear_exception(env, "mKnownInstance get");
      real = nullptr;
    }
  }
  if (!real && inst_fid) {
    real = env->GetObjectField(singleton, inst_fid);
    if (env->ExceptionCheck()) {
      clear_exception(env, "mInstance get");
      real = nullptr;
    }
  }
  if (!real) {
    jmethodID get_mid =
        env->GetMethodID(singleton_cls, "get", "()Ljava/lang/Object;");
    if (get_mid && !env->ExceptionCheck()) {
      real = env->CallObjectMethod(singleton, get_mid);
      if (env->ExceptionCheck()) {
        clear_exception(env, "Singleton.get");
        real = nullptr;
      }
    } else {
      clear_exception(env, "Singleton.get lookup");
    }
  }
  if (!real) {
    host_log("activity client proxy: no controller instance");
    goto done;
  }
  handler_cls =
      helper_load_class(env, host, "com.sanbuff.stub.HostActivityClientProxy");
  if (!handler_cls) {
    host_log("activity client proxy class load failed");
    goto done;
  }
  {
    JNINativeMethod methods[] = {
        {const_cast<char*>("nativeFinishActivity"),
         const_cast<char*>("(Landroid/os/IBinder;ILandroid/content/Intent;I)I"),
         reinterpret_cast<void*>(host_ac_finish)},
        {const_cast<char*>("nativeBackPressedOnTaskRoot"),
         const_cast<char*>("(Landroid/os/IBinder;)I"),
         reinterpret_cast<void*>(host_ac_back_root)}};
    if (env->RegisterNatives(handler_cls, methods, 2) != JNI_OK)
      clear_exception(env, "HostActivityClientProxy.RegisterNatives");
  }
  {
    jmethodID ctor =
        env->GetMethodID(handler_cls, "<init>", "(Ljava/lang/Object;)V");
    if (ctor) {
      handler = env->NewObject(handler_cls, ctor, real);
      if (env->ExceptionCheck()) {
        clear_exception(env, "HostActivityClientProxy ctor");
        handler = nullptr;
      }
    } else {
      clear_exception(env, "HostActivityClientProxy ctor lookup");
    }
  }
  if (!handler)
    goto done;
  iface_cls = env->FindClass("android/app/IActivityClientController");
  class_cls = env->FindClass("java/lang/Class");
  if (!iface_cls || !class_cls) {
    clear_exception(env, "IActivityClientController class");
    goto done;
  }
  ifaces = env->NewObjectArray(1, class_cls, nullptr);
  if (ifaces)
    env->SetObjectArrayElement(ifaces, 0, iface_cls);
  if (env->ExceptionCheck() || !ifaces) {
    clear_exception(env, "proxy interfaces");
    goto done;
  }
  loader = call_obj(env, handler_cls, class_cls, "getClassLoader",
                    "()Ljava/lang/ClassLoader;");
  proxy_cls = env->FindClass("java/lang/reflect/Proxy");
  if (!proxy_cls) {
    clear_exception(env, "Proxy class");
    goto done;
  }
  {
    jmethodID new_proxy = env->GetStaticMethodID(
        proxy_cls, "newProxyInstance",
        "(Ljava/lang/ClassLoader;[Ljava/lang/Class;Ljava/lang/reflect/InvocationHandler;)Ljava/lang/Object;");
    if (new_proxy) {
      proxy = env->CallStaticObjectMethod(proxy_cls, new_proxy, loader, ifaces,
                                          handler);
      if (env->ExceptionCheck()) {
        clear_exception(env, "Proxy.newProxyInstance");
        proxy = nullptr;
      }
    } else {
      clear_exception(env, "newProxyInstance lookup");
    }
  }
  if (!proxy) {
    host_log("activity client proxy create failed");
    goto done;
  }
  if (known_fid) {
    env->SetObjectField(singleton, known_fid, proxy);
    if (env->ExceptionCheck())
      clear_exception(env, "set mKnownInstance");
    else
      ok = true;
  }
  if (inst_fid) {
    env->SetObjectField(singleton, inst_fid, proxy);
    if (env->ExceptionCheck())
      clear_exception(env, "set mInstance");
    else
      ok = true;
  }
  if (ok)
    installed = true;
  host_log("activity client proxy installed known=%d inst=%d",
           known_fid ? 1 : 0, inst_fid ? 1 : 0);
done:
  if (proxy)
    env->DeleteLocalRef(proxy);
  if (handler)
    env->DeleteLocalRef(handler);
  if (loader)
    env->DeleteLocalRef(loader);
  if (ifaces)
    env->DeleteLocalRef(ifaces);
  if (proxy_cls)
    env->DeleteLocalRef(proxy_cls);
  if (class_cls)
    env->DeleteLocalRef(class_cls);
  if (iface_cls)
    env->DeleteLocalRef(iface_cls);
  if (handler_cls)
    env->DeleteLocalRef(handler_cls);
  if (real)
    env->DeleteLocalRef(real);
  if (singleton)
    env->DeleteLocalRef(singleton);
  if (singleton_cls)
    env->DeleteLocalRef(singleton_cls);
  if (ac_cls)
    env->DeleteLocalRef(ac_cls);
}

bool launch_target(JNIEnv* env, jobject host, jobject stub_intent,
                   jclass activity_cls, HostState* state) {
  if (!state)
    return false;
  bool ok = false;
  bool created_ok = false;
  char launch_pkg[256] = {};
  char launch_cls[256] = {};
  char launch_impl[256] = {};
  char apk[1024] = {};
  char native_dir[512] = {};
  char app_class[256] = {};
  jclass context_cls = nullptr;
  jclass pm_cls = nullptr;
  jobject pm = nullptr;
  jobject archive = nullptr;
  jclass pkg_cls = nullptr;
  jclass ai_cls = nullptr;
  jobject archive_app = nullptr;
  jobjectArray activities = nullptr;
  jobjectArray providers = nullptr;
  jobject matched_ai = nullptr;
  jobject app_info = nullptr;
  jobject target_ai = nullptr;
  jclass at_cls = nullptr;
  jobject at = nullptr;
  jobject compat = nullptr;
  jobject loaded_apk = nullptr;
  jobject target_resources = nullptr;
  jobject target_ctx = nullptr;
  jobject loader = nullptr;
  jobject target_app = nullptr;
  jobject target_activity = nullptr;
  jobject instr = nullptr;
  jobject token = nullptr;
  jobject target_intent = nullptr;
  jobject label = nullptr;
  jobject decor = nullptr;
  jint ident = 0;
  ProcessIdentityBackup backup;

  intent_get_string_extra(env, stub_intent, "TARGET_PACKAGE", launch_pkg,
                          sizeof(launch_pkg));
  intent_get_string_extra(env, stub_intent, "TARGET_CLASS", launch_cls,
                          sizeof(launch_cls));
  intent_get_string_extra(env, stub_intent, "TARGET_APK", apk, sizeof(apk));
  intent_get_string_extra(env, stub_intent, "TARGET_NATIVE_DIR", native_dir,
                          sizeof(native_dir));
  intent_get_string_extra(env, stub_intent, "TARGET_APP_CLASS", app_class,
                          sizeof(app_class));
  if (!launch_pkg[0]) {
    host_log("launch: missing TARGET_PACKAGE");
    goto done;
  }
  if (launch_cls[0] == '.') {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", launch_pkg, launch_cls);
    snprintf(launch_cls, sizeof(launch_cls), "%s", expanded);
  }
  if (!apk[0]) {
    jobject files = call_obj(env, host, activity_cls, "getFilesDir",
                             "()Ljava/io/File;");
    char files_dir[700] = {};
    if (files) {
      jclass fcls = env->FindClass("java/io/File");
      if (fcls) {
        jobject path = call_obj(env, files, fcls, "getAbsolutePath",
                                "()Ljava/lang/String;");
        if (path) {
          jni_copy_string(env, static_cast<jstring>(path), files_dir,
                          sizeof(files_dir));
          env->DeleteLocalRef(path);
        }
        env->DeleteLocalRef(fcls);
      }
      env->DeleteLocalRef(files);
    }
    snprintf(apk, sizeof(apk), "%s/target_apk/%s/base.apk", files_dir,
             launch_pkg);
  }
  if (access(apk, R_OK) != 0) {
    host_log("launch: apk missing %s", apk);
    goto done;
  }

  context_cls = env->FindClass("android/content/Context");
  pm_cls = env->FindClass("android/content/pm/PackageManager");
  pkg_cls = env->FindClass("android/content/pm/PackageInfo");
  ai_cls = env->FindClass("android/content/pm/ActivityInfo");
  if (!context_cls || !pm_cls || !pkg_cls || !ai_cls) {
    clear_exception(env, "launch classes");
    goto done;
  }
  pm = call_obj(env, host, context_cls, "getPackageManager",
                "()Landroid/content/pm/PackageManager;");
  if (pm) {
    jmethodID get_archive = env->GetMethodID(
        pm_cls, "getPackageArchiveInfo",
        "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;");
    if (get_archive) {
      jstring jpath = static_cast<jstring>(new_jstring(env, apk));
      archive = env->CallObjectMethod(pm, get_archive, jpath,
                                      /*GET_ACTIVITIES|GET_PROVIDERS|GET_META_DATA*/ 137);
      if (env->ExceptionCheck()) {
        clear_exception(env, "getPackageArchiveInfo");
        archive = nullptr;
      }
      env->DeleteLocalRef(jpath);
    } else {
      clear_exception(env, "getPackageArchiveInfo lookup");
    }
  }
  if (archive) {
    archive_app = get_obj_field(env, archive, pkg_cls, "applicationInfo",
                                "Landroid/content/pm/ApplicationInfo;");
    activities = static_cast<jobjectArray>(
        get_obj_field(env, archive, pkg_cls, "activities",
                      "[Landroid/content/pm/ActivityInfo;"));
    providers = static_cast<jobjectArray>(
        get_obj_field(env, archive, pkg_cls, "providers",
                      "[Landroid/content/pm/ProviderInfo;"));
  }
  if (activities) {
    jsize n = env->GetArrayLength(activities);
    for (jsize i = 0; i < n; i++) {
      jobject item = env->GetObjectArrayElement(activities, i);
      if (!item)
        continue;
      jclass acls = env->GetObjectClass(item);
      char name[256] = {};
      if (acls)
        read_string_field(env, item, acls, "name", name, sizeof(name));
      if (acls)
        env->DeleteLocalRef(acls);
      if (!launch_cls[0]) {
        snprintf(launch_cls, sizeof(launch_cls), "%s", name);
        matched_ai = item;
        break;
      }
      if (name[0] && strcmp(name, launch_cls) == 0) {
        matched_ai = item;
        break;
      }
      env->DeleteLocalRef(item);
    }
  }
  if (!launch_cls[0]) {
    host_log("launch: no target activity class");
    goto done;
  }
  if (launch_cls[0] == '.') {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", launch_pkg, launch_cls);
    snprintf(launch_cls, sizeof(launch_cls), "%s", expanded);
  }
  // Activity aliases: the manifest entry (Intent component / ActivityInfo
  // name) may be an <activity-alias>; Android instantiates the resolved
  // targetActivity class while keeping the alias as the component name.
  if (matched_ai) {
    jclass matched_cls = env->GetObjectClass(matched_ai);
    if (matched_cls) {
      read_string_field(env, matched_ai, matched_cls, "targetActivity",
                        launch_impl, sizeof(launch_impl));
      env->DeleteLocalRef(matched_cls);
    }
  }
  if (launch_impl[0] == '.' && launch_pkg[0]) {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", launch_pkg, launch_impl);
    snprintf(launch_impl, sizeof(launch_impl), "%s", expanded);
  }
  if (!launch_impl[0])
    snprintf(launch_impl, sizeof(launch_impl), "%s", launch_cls);
  if (strcmp(launch_impl, launch_cls) != 0)
    host_log("launch: alias %s -> %s", launch_cls, launch_impl);
  if (!app_class[0] && archive_app) {
    jclass acls = env->GetObjectClass(archive_app);
    if (acls)
      read_string_field(env, archive_app, acls, "className", app_class,
                        sizeof(app_class));
    if (acls)
      env->DeleteLocalRef(acls);
  }
  if (!app_class[0])
    snprintf(app_class, sizeof(app_class), "%s",
             g_app_class[0] ? g_app_class : "android.app.Application");

  app_info = make_application_info(env, host, archive_app, launch_pkg, apk,
                                   native_dir, app_class);
  target_ai =
      make_activity_info(env, matched_ai, launch_pkg, launch_cls, app_info);
  if (!app_info || !target_ai) {
    host_log("launch: info objects failed");
    goto done;
  }

  at_cls = env->FindClass("android/app/ActivityThread");
  if (!at_cls) {
    clear_exception(env, "ActivityThread class");
    goto done;
  }
  {
    jmethodID current = framework_get_method(
        env, "android/app/ActivityThread", "currentActivityThread",
        "()Landroid/app/ActivityThread;", true);
    if (!current) {
      clear_exception(env, "currentActivityThread lookup");
      goto done;
    }
    at = env->CallStaticObjectMethod(at_cls, current);
    if (env->ExceptionCheck()) {
      clear_exception(env, "currentActivityThread");
      at = nullptr;
    }
  }
  if (!at) {
    host_log("launch: no ActivityThread");
    goto done;
  }
  {
    jclass compat_cls =
        env->FindClass("android/content/res/CompatibilityInfo");
    if (compat_cls) {
      jfieldID def = env->GetStaticFieldID(
          compat_cls, "DEFAULT_COMPATIBILITY_INFO",
          "Landroid/content/res/CompatibilityInfo;");
      if (def) {
        compat = env->GetStaticObjectField(compat_cls, def);
        if (env->ExceptionCheck()) {
          clear_exception(env, "DEFAULT_COMPATIBILITY_INFO");
          compat = nullptr;
        }
      } else {
        clear_exception(env, "DEFAULT_COMPATIBILITY_INFO lookup");
      }
      env->DeleteLocalRef(compat_cls);
    }
  }
  {
    jmethodID get_pkg = env->GetMethodID(
        at_cls, "getPackageInfoNoCheck",
        "(Landroid/content/pm/ApplicationInfo;Landroid/content/res/CompatibilityInfo;)Landroid/app/LoadedApk;");
    if (!get_pkg) {
      clear_exception(env, "getPackageInfoNoCheck lookup");
      goto done;
    }
    loaded_apk = env->CallObjectMethod(at, get_pkg, app_info, compat);
    if (env->ExceptionCheck()) {
      clear_exception(env, "getPackageInfoNoCheck");
      loaded_apk = nullptr;
    }
  }
  if (!loaded_apk) {
    host_log("launch: getPackageInfoNoCheck failed");
    goto done;
  }
  {
    jclass loaded_cls = env->GetObjectClass(loaded_apk);
    if (loaded_cls) {
      loader = call_obj(env, loaded_apk, loaded_cls, "getClassLoader",
                        "()Ljava/lang/ClassLoader;");
      env->DeleteLocalRef(loaded_cls);
    }
  }
  if (!loader) {
    host_log("launch: target class loader failed");
    goto done;
  }
  {
    jclass loaded_res_cls = env->GetObjectClass(loaded_apk);
    if (loaded_res_cls) {
      target_resources = call_obj(env, loaded_apk, loaded_res_cls,
                                  "getResources",
                                  "()Landroid/content/res/Resources;");
      env->DeleteLocalRef(loaded_res_cls);
    }
  }
  target_ctx = create_target_context(env, host, target_resources, loader,
                                     app_info, launch_pkg);
  if (target_resources)
    env->DeleteLocalRef(target_resources);
  if (!target_ctx) {
    host_log("launch: TargetContext creation failed");
    goto done;
  }
  install_host_support(env, host);
  apply_process_identity(env, at_cls, at, launch_pkg, &backup);
  {
    jobject app_clazz = class_for_name(env, app_class, loader);
    if (app_clazz) {
      target_app = new_instance(env, app_clazz);
      env->DeleteLocalRef(app_clazz);
    }
    if (target_app) {
      jclass cw_cls = env->FindClass("android/content/ContextWrapper");
      if (cw_cls) {
        jvalue a[1];
        a[0].l = target_ctx;
        call_void(env, target_app, cw_cls, "attachBaseContext",
                  "(Landroid/content/Context;)V", a);
        env->DeleteLocalRef(cw_cls);
      }
      {
        jclass lapk_cls = env->GetObjectClass(loaded_apk);
        if (lapk_cls) {
          set_obj_field(env, loaded_apk, lapk_cls, "mApplication",
                        "Landroid/app/Application;", target_app);
          env->DeleteLocalRef(lapk_cls);
        }
        jclass tc_cls = env->GetObjectClass(target_ctx);
        if (tc_cls) {
          set_obj_field(env, target_ctx, tc_cls, "mApp",
                        "Landroid/app/Application;", target_app);
          env->DeleteLocalRef(tc_cls);
        }
      }
      if (providers)
        install_target_providers(env, at_cls, at, target_ctx, providers,
                                 app_info, launch_pkg);
      jclass app_base = env->FindClass("android/app/Application");
      if (app_base) {
        call_void(env, target_app, app_base, "onCreate", "()V");
        env->DeleteLocalRef(app_base);
      }
      // The process hosts the target Application: ActivityThread.currentApplication()
      // must return it rather than the host VApp (original host parity).
      jfieldID init_fid = framework_get_field(
          env, "android/app/ActivityThread", "mInitialApplication",
          "Landroid/app/Application;", false);
      if (env->ExceptionCheck())
        env->ExceptionClear();
      if (!init_fid) {
        init_fid = env->GetFieldID(at_cls, "mInitialApplication",
                                   "Landroid/app/Application;");
        if (env->ExceptionCheck())
          env->ExceptionClear();
      }
      if (init_fid) {
        env->SetObjectField(at, init_fid, target_app);
        if (env->ExceptionCheck())
          clear_exception(env, "mInitialApplication");
      } else {
        clear_exception(env, "mInitialApplication lookup");
      }
    } else {
      host_log("launch: Application init failed for %s", app_class);
    }
  }
  restore_process_identity(env, at, &backup);
  if (!target_app) {
    // Fall back to the host Application so the Activity can still be hosted.
    target_app = call_obj(env, host, activity_cls, "getApplication",
                          "()Landroid/app/Application;");
    if (!target_app)
      goto done;
    jclass tc_cls = env->GetObjectClass(target_ctx);
    if (tc_cls) {
      set_obj_field(env, target_ctx, tc_cls, "mApp",
                    "Landroid/app/Application;", target_app);
      env->DeleteLocalRef(tc_cls);
    }
  }

  {
    jobject act_clazz = class_for_name(env, launch_impl, loader);
    if (act_clazz) {
      target_activity = new_instance(env, act_clazz);
      env->DeleteLocalRef(act_clazz);
    }
  }
  if (!target_activity) {
    host_log("launch: target Activity instantiate failed %s", launch_impl);
    goto done;
  }
  instr = get_obj_field(env, host, activity_cls, "mInstrumentation",
                        "Landroid/app/Instrumentation;");
  if (!instr) {
    jclass icls = env->FindClass("android/app/Instrumentation");
    if (icls) {
      jmethodID ctor = env->GetMethodID(icls, "<init>", "()V");
      if (ctor) {
        instr = env->NewObject(icls, ctor);
        if (env->ExceptionCheck()) {
          clear_exception(env, "new Instrumentation");
          instr = nullptr;
        }
      }
      env->DeleteLocalRef(icls);
    }
  }
  if (!instr)
    goto done;
  {
    jint slot = stub_activity_index_from_instance(env, host);
    jobject facade = create_host_instrumentation(env, host, instr, slot);
    if (facade) {
      env->DeleteLocalRef(instr);
      instr = facade;
    }
  }
  token = get_obj_field(env, host, activity_cls, "mToken",
                        "Landroid/os/IBinder;");
  {
    jfieldID ident_fid =
        env->GetFieldID(activity_cls, "mIdent", "I");
    if (ident_fid) {
      ident = env->GetIntField(host, ident_fid);
      if (env->ExceptionCheck())
        clear_exception(env, "mIdent");
    } else {
      clear_exception(env, "mIdent lookup");
    }
  }
  // Build the target launch Intent.
  {
    jclass intent_cls = env->FindClass("android/content/Intent");
    if (intent_cls) {
      jmethodID copy_ctor = env->GetMethodID(
          intent_cls, "<init>", "(Landroid/content/Intent;)V");
      if (copy_ctor) {
        target_intent = env->NewObject(intent_cls, copy_ctor, stub_intent);
        if (env->ExceptionCheck()) {
          clear_exception(env, "Intent copy");
          target_intent = nullptr;
        }
      }
      if (!target_intent) {
        jmethodID ctor = env->GetMethodID(intent_cls, "<init>", "()V");
        if (ctor)
          target_intent = env->NewObject(intent_cls, ctor);
        if (env->ExceptionCheck()) {
          clear_exception(env, "Intent ctor");
          target_intent = nullptr;
        }
      }
      if (target_intent) {
        jmethodID remove_extra =
            env->GetMethodID(intent_cls, "removeExtra",
                             "(Ljava/lang/String;)V");
        static const char* kExtras[] = {
            "TARGET_PACKAGE", "TARGET_APK",       "TARGET_CLASS",
            "TARGET_LABEL",   "TARGET_APP_CLASS", "TARGET_NATIVE_DIR",
            "TARGET_PROFILE", "TARGET_DISPLAY",   "TARGET_FLOAT_MODE"};
        if (remove_extra) {
          for (const char* key : kExtras) {
            jstring jk = static_cast<jstring>(new_jstring(env, key));
            env->CallVoidMethod(target_intent, remove_extra, jk);
            if (env->ExceptionCheck())
              env->ExceptionClear();
            env->DeleteLocalRef(jk);
          }
        }
        jmethodID set_class = env->GetMethodID(
            intent_cls, "setClassName",
            "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;");
        if (set_class) {
          jstring jp = static_cast<jstring>(new_jstring(env, launch_pkg));
          jstring jc = static_cast<jstring>(new_jstring(env, launch_cls));
          env->CallObjectMethod(target_intent, set_class, jp, jc);
          if (env->ExceptionCheck())
            clear_exception(env, "Intent.setClassName");
          env->DeleteLocalRef(jp);
          env->DeleteLocalRef(jc);
        }
        jmethodID get_action =
            env->GetMethodID(intent_cls, "getAction",
                             "()Ljava/lang/String;");
        jobject action = get_action
                             ? env->CallObjectMethod(target_intent, get_action)
                             : nullptr;
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          action = nullptr;
        }
        if (!action) {
          jmethodID set_action = env->GetMethodID(
              intent_cls, "setAction",
              "(Ljava/lang/String;)Landroid/content/Intent;");
          if (set_action) {
            jstring ja = static_cast<jstring>(
                new_jstring(env, "android.intent.action.MAIN"));
            env->CallObjectMethod(target_intent, set_action, ja);
            if (env->ExceptionCheck())
              env->ExceptionClear();
            env->DeleteLocalRef(ja);
          }
          jmethodID add_cat = env->GetMethodID(
              intent_cls, "addCategory",
              "(Ljava/lang/String;)Landroid/content/Intent;");
          if (add_cat) {
            jstring jcat = static_cast<jstring>(
                new_jstring(env, "android.intent.category.LAUNCHER"));
            env->CallObjectMethod(target_intent, add_cat, jcat);
            if (env->ExceptionCheck())
              env->ExceptionClear();
            env->DeleteLocalRef(jcat);
          }
        }
        if (action)
          env->DeleteLocalRef(action);
      }
      env->DeleteLocalRef(intent_cls);
    }
  }
  // Activity label.
  {
    jclass ai_cls2 = env->FindClass("android/content/pm/ActivityInfo");
    if (ai_cls2) {
      jmethodID load_label = env->GetMethodID(
          ai_cls2, "loadLabel",
          "(Landroid/content/pm/PackageManager;)Ljava/lang/CharSequence;");
      if (load_label && pm) {
        label = env->CallObjectMethod(target_ai, load_label, pm);
        if (env->ExceptionCheck()) {
          clear_exception(env, "ActivityInfo.loadLabel");
          label = nullptr;
        }
      }
      env->DeleteLocalRef(ai_cls2);
    }
    if (!label)
      label = new_jstring(env, launch_pkg);
  }
  if (!invoke_activity_attach(env, target_activity, target_ctx, at, instr,
                              token, ident, target_app, target_intent,
                              target_ai, label)) {
    host_log("launch: Activity.attach failed");
    goto done;
  }
  // Point the target Activity at the target Application resources.
  {
    jobject res = call_obj(env, target_app, env->FindClass("android/app/Application"),
                           "getResources", "()Landroid/content/res/Resources;");
    if (res) {
      jclass cls = env->GetObjectClass(target_activity);
      while (cls) {
        jclass obj_cls = env->FindClass("java/lang/Object");
        bool is_obj = obj_cls && env->IsSameObject(cls, obj_cls);
        if (obj_cls)
          env->DeleteLocalRef(obj_cls);
        if (is_obj) {
          env->DeleteLocalRef(cls);
          break;
        }
        jfieldID rf = env->GetFieldID(cls, "mResources",
                                      "Landroid/content/res/Resources;");
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          rf = nullptr;
        }
        if (rf) {
          env->SetObjectField(target_activity, rf, res);
          if (env->ExceptionCheck())
            env->ExceptionClear();
        }
        jclass sup = env->GetSuperclass(cls);
        env->DeleteLocalRef(cls);
        cls = sup;
      }
      env->DeleteLocalRef(res);
    }
  }
  // Theme.
  {
    jint theme_res = 0;
    jclass ai_cls2 = env->FindClass("android/content/pm/ActivityInfo");
    if (ai_cls2) {
      jmethodID get_theme =
          env->GetMethodID(ai_cls2, "getThemeResource", "()I");
      if (get_theme) {
        theme_res = env->CallIntMethod(target_ai, get_theme);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          theme_res = 0;
        }
      }
      env->DeleteLocalRef(ai_cls2);
    }
    if (theme_res == 0 && app_info) {
      jclass appi_cls = env->FindClass("android/content/pm/ApplicationInfo");
      if (appi_cls) {
        jfieldID theme_fid = env->GetFieldID(appi_cls, "theme", "I");
        if (theme_fid) {
          theme_res = env->GetIntField(app_info, theme_fid);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            theme_res = 0;
          }
        } else {
          env->ExceptionClear();
        }
        env->DeleteLocalRef(appi_cls);
      }
    }
    if (theme_res != 0) {
      jvalue a[1];
      a[0].i = theme_res;
      jclass act_cls = env->FindClass("android/app/Activity");
      if (act_cls) {
        call_void(env, target_activity, act_cls, "setTheme", "(I)V", a);
        env->DeleteLocalRef(act_cls);
      }
    }
  }

  // Publish session state before onCreate so re-entrant callbacks see it.
  state->used = true;
  state->serial = ++g_host_serial;
  state->host = env->NewGlobalRef(host);
  state->activity = env->NewGlobalRef(target_activity);
  state->app = env->NewGlobalRef(target_app);
  state->instr = env->NewGlobalRef(instr);
  if (token)
    state->token = env->NewGlobalRef(token);
  state->created = false;
  state->started = false;
  state->resumed = false;
  snprintf(state->pkg, sizeof(state->pkg), "%s", launch_pkg);
  snprintf(state->cls, sizeof(state->cls), "%s", launch_cls);
  snprintf(state->apk_path, sizeof(state->apk_path), "%s", apk);
  snprintf(state->native_dir, sizeof(state->native_dir), "%s", native_dir);
  snprintf(state->app_class, sizeof(state->app_class), "%s", app_class);
  if (app_info)
    state->app_info = env->NewGlobalRef(app_info);
  framework_prepare_session(env, state, token, target_ai);

  created_ok = false;
  {
    jmethodID call_create = framework_get_method(
        env, "android/app/Instrumentation", "callActivityOnCreate",
        "(Landroid/app/Activity;Landroid/os/Bundle;)V", false);
    if (call_create) {
      jvalue a[2];
      a[0].l = state->activity;
      a[1].l = nullptr;
      env->CallVoidMethodA(state->instr, call_create, a);
      if (env->ExceptionCheck())
        clear_exception(env, "callActivityOnCreate");
      else
        created_ok = true;
    } else {
      jclass icls = env->FindClass("android/app/Instrumentation");
      if (icls) {
        jvalue a[2];
        a[0].l = state->activity;
        a[1].l = nullptr;
        created_ok = call_void(env, state->instr, icls, "callActivityOnCreate",
                               "(Landroid/app/Activity;Landroid/os/Bundle;)V", a);
        env->DeleteLocalRef(icls);
      }
    }
  }
  if (!created_ok) {
    host_log("launch: target onCreate failed %s", launch_cls);
    goto done;
  }
  state->created = true;

  // Move the target decor view into the stub Activity content view.
  {
    jclass act_cls = env->FindClass("android/app/Activity");
    jobject window = call_obj(env, target_activity, act_cls, "getWindow",
                              "()Landroid/view/Window;");
    jclass win_cls = env->FindClass("android/view/Window");
    if (window && win_cls)
      decor = call_obj(env, window, win_cls, "getDecorView",
                       "()Landroid/view/View;");
    if (win_cls)
      env->DeleteLocalRef(win_cls);
    if (window)
      env->DeleteLocalRef(window);
    if (decor) {
      jclass view_cls = env->FindClass("android/view/View");
      jobject parent = call_obj(env, decor, view_cls, "getParent",
                                "()Landroid/view/ViewParent;");
      if (view_cls)
        env->DeleteLocalRef(view_cls);
      if (parent) {
        jclass vg_cls = env->FindClass("android/view/ViewGroup");
        if (vg_cls) {
          jvalue a[1];
          a[0].l = decor;
          call_void(env, parent, vg_cls, "removeView",
                    "(Landroid/view/View;)V", a);
          env->DeleteLocalRef(vg_cls);
        }
        env->DeleteLocalRef(parent);
      }
      jvalue sc[1];
      sc[0].l = decor;
      call_void(env, host, act_cls, "setContentView", "(Landroid/view/View;)V",
                sc);
    }
    env->DeleteLocalRef(act_cls);
  }
  install_window_callback(env, host, target_activity);
  host_log("hosted target activity %s (%s)", launch_impl, launch_pkg);
  ok = true;

done:
  if (decor)
    env->DeleteLocalRef(decor);
  if (label)
    env->DeleteLocalRef(label);
  if (target_intent)
    env->DeleteLocalRef(target_intent);
  if (token)
    env->DeleteLocalRef(token);
  if (instr)
    env->DeleteLocalRef(instr);
  if (target_activity)
    env->DeleteLocalRef(target_activity);
  if (target_app)
    env->DeleteLocalRef(target_app);
  if (loader)
    env->DeleteLocalRef(loader);
  if (target_ctx)
    env->DeleteLocalRef(target_ctx);
  if (loaded_apk)
    env->DeleteLocalRef(loaded_apk);
  if (compat)
    env->DeleteLocalRef(compat);
  if (at)
    env->DeleteLocalRef(at);
  if (at_cls)
    env->DeleteLocalRef(at_cls);
  if (target_ai)
    env->DeleteLocalRef(target_ai);
  if (app_info)
    env->DeleteLocalRef(app_info);
  if (matched_ai)
    env->DeleteLocalRef(matched_ai);
  if (providers)
    env->DeleteLocalRef(providers);
  if (activities)
    env->DeleteLocalRef(activities);
  if (archive_app)
    env->DeleteLocalRef(archive_app);
  if (ai_cls)
    env->DeleteLocalRef(ai_cls);
  if (pkg_cls)
    env->DeleteLocalRef(pkg_cls);
  if (archive)
    env->DeleteLocalRef(archive);
  if (pm)
    env->DeleteLocalRef(pm);
  if (pm_cls)
    env->DeleteLocalRef(pm_cls);
  if (context_cls)
    env->DeleteLocalRef(context_cls);
  return ok;
}

// JNI helper to invoke a void method taking two ints/blobs for result routes.
bool invoke_activity_int_method(JNIEnv* env, jobject activity,
                                const char* name, const char* sig, jint a,
                                jint b, jobject extra) {
  if (!env || !activity)
    return false;
  jclass cls = env->GetObjectClass(activity);
  if (!cls)
    return false;
  bool ok = false;
  if (strcmp(sig, "(IILandroid/content/Intent;)V") == 0) {
    jmethodID mid = env->GetMethodID(cls, name, sig);
    if (mid) {
      env->CallVoidMethod(activity, mid, a, b, extra);
      if (env->ExceptionCheck())
        clear_exception(env, name);
      else
        ok = true;
    } else {
      clear_exception(env, name);
    }
  } else if (strcmp(sig, "(I[Ljava/lang/String;[I)V") == 0) {
    jmethodID mid = env->GetMethodID(cls, name, sig);
    if (mid) {
      env->CallVoidMethod(activity, mid, a,
                          static_cast<jobject>(extra), b);
      if (env->ExceptionCheck())
        clear_exception(env, name);
      else
        ok = true;
    } else {
      clear_exception(env, name);
    }
  }
  env->DeleteLocalRef(cls);
  return ok;
}


// ---------------------------------------------------------------------------
// In-process target Activity stack
// ---------------------------------------------------------------------------
jobject activity_decor(JNIEnv* env, jobject activity) {
  if (!env || !activity)
    return nullptr;
  jclass act_cls = env->FindClass("android/app/Activity");
  if (!act_cls)
    return nullptr;
  jobject window = call_obj(env, activity, act_cls, "getWindow",
                            "()Landroid/view/Window;");
  env->DeleteLocalRef(act_cls);
  if (!window)
    return nullptr;
  jclass win_cls = env->FindClass("android/view/Window");
  jobject decor = nullptr;
  if (win_cls)
    decor = call_obj(env, window, win_cls, "getDecorView",
                     "()Landroid/view/View;");
  if (win_cls)
    env->DeleteLocalRef(win_cls);
  env->DeleteLocalRef(window);
  return decor;
}

bool present_activity_decor(JNIEnv* env, jobject host, jobject activity) {
  if (!env || !host || !activity)
    return false;
  jobject decor = activity_decor(env, activity);
  if (!decor)
    return false;
  jclass view_cls = env->FindClass("android/view/View");
  if (view_cls) {
    jobject parent = call_obj(env, decor, view_cls, "getParent",
                              "()Landroid/view/ViewParent;");
    if (parent) {
      jclass vg_cls = env->FindClass("android/view/ViewGroup");
      if (vg_cls) {
        jvalue a[1];
        a[0].l = decor;
        call_void(env, parent, vg_cls, "removeView",
                  "(Landroid/view/View;)V", a);
        env->DeleteLocalRef(vg_cls);
      }
      env->DeleteLocalRef(parent);
    }
    env->DeleteLocalRef(view_cls);
  }
  bool shown = false;
  jclass act_cls = env->FindClass("android/app/Activity");
  if (act_cls) {
    jvalue sc[1];
    sc[0].l = decor;
    shown = call_void(env, host, act_cls, "setContentView",
                      "(Landroid/view/View;)V", sc);
    env->DeleteLocalRef(act_cls);
  }
  if (shown)
    install_window_callback(env, host, activity);
  env->DeleteLocalRef(decor);
  return shown;
}

void set_activity_resources(JNIEnv* env, jobject activity, jobject resources) {
  if (!env || !activity || !resources)
    return;
  jclass cls = env->GetObjectClass(activity);
  jclass obj_cls = env->FindClass("java/lang/Object");
  while (cls && obj_cls) {
    if (env->IsSameObject(cls, obj_cls) == JNI_TRUE)
      break;
    jfieldID rf = env->GetFieldID(cls, "mResources",
                                  "Landroid/content/res/Resources;");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      rf = nullptr;
    }
    if (rf) {
      env->SetObjectField(activity, rf, resources);
      if (env->ExceptionCheck())
        env->ExceptionClear();
    }
    jclass sup = env->GetSuperclass(cls);
    env->DeleteLocalRef(cls);
    cls = sup;
  }
  if (cls)
    env->DeleteLocalRef(cls);
  if (obj_cls)
    env->DeleteLocalRef(obj_cls);
}

jobject find_archive_activity_info(JNIEnv* env, jobject host, const char* apk,
                                   const char* cls) {
  if (!env || !host || !apk || !apk[0] || !cls)
    return nullptr;
  jclass context_cls = env->FindClass("android/content/Context");
  jclass pm_cls = env->FindClass("android/content/pm/PackageManager");
  jclass pkg_cls = env->FindClass("android/content/pm/PackageInfo");
  jobject pm = nullptr, archive = nullptr, matched = nullptr;
  jobjectArray activities = nullptr;
  if (!context_cls || !pm_cls || !pkg_cls)
    goto done;
  pm = call_obj(env, host, context_cls, "getPackageManager",
                "()Landroid/content/pm/PackageManager;");
  if (pm) {
    jmethodID get_archive = env->GetMethodID(
        pm_cls, "getPackageArchiveInfo",
        "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;");
    if (get_archive) {
      jstring jpath = static_cast<jstring>(new_jstring(env, apk));
      archive = env->CallObjectMethod(pm, get_archive, jpath, 137);
      if (env->ExceptionCheck()) {
        clear_exception(env, "getPackageArchiveInfo");
        archive = nullptr;
      }
      env->DeleteLocalRef(jpath);
    } else {
      clear_exception(env, "getPackageArchiveInfo lookup");
    }
  }
  if (archive) {
    activities = static_cast<jobjectArray>(
        get_obj_field(env, archive, pkg_cls, "activities",
                      "[Landroid/content/pm/ActivityInfo;"));
  }
  if (activities) {
    jsize n = env->GetArrayLength(activities);
    for (jsize i = 0; i < n; i++) {
      jobject item = env->GetObjectArrayElement(activities, i);
      if (!item)
        continue;
      jclass acls = env->GetObjectClass(item);
      char name[256] = {};
      if (acls)
        read_string_field(env, item, acls, "name", name, sizeof(name));
      if (acls)
        env->DeleteLocalRef(acls);
      if (name[0] && strcmp(name, cls) == 0) {
        matched = item;
        break;
      }
      env->DeleteLocalRef(item);
    }
  }
done:
  if (activities)
    env->DeleteLocalRef(activities);
  if (archive)
    env->DeleteLocalRef(archive);
  if (pm)
    env->DeleteLocalRef(pm);
  if (pkg_cls)
    env->DeleteLocalRef(pkg_cls);
  if (pm_cls)
    env->DeleteLocalRef(pm_cls);
  if (context_cls)
    env->DeleteLocalRef(context_cls);
  return matched;
}

jobject find_host_by_index(JNIEnv* env, jint activity_index) {
  jobject host = nullptr;
  if (activity_index > 0)
    host = engine_stub_find_activity(env, activity_index);
  if (host)
    return host;
  jclass stub_cls = env->FindClass("com/sanbuff/stub/StubActivity");
  if (!stub_cls)
    return nullptr;
  jfieldID inst_fid = env->GetStaticFieldID(
      stub_cls, "sInstance", "Landroid/app/Activity;");
  if (inst_fid) {
    host = env->GetStaticObjectField(stub_cls, inst_fid);
    if (env->ExceptionCheck()) {
      clear_exception(env, "sInstance lookup");
      host = nullptr;
    }
  }
  env->DeleteLocalRef(stub_cls);
  return host;
}

bool push_target_activity(JNIEnv* env, HostState* state, jobject intent,
                          const char* cls, jint request_code) {
  if (!env || !state || !state->host || !state->activity || !state->app ||
      !cls || !*cls)
    return false;
  jobject host = state->host;
  jclass context_cls = nullptr, act_cls = nullptr, ai_cls = nullptr;
  jclass icls = nullptr;
  jobject loader = nullptr, resources = nullptr, matched = nullptr;
  jobject target_ai = nullptr, target_ctx = nullptr, target_clazz = nullptr;
  jobject new_activity = nullptr, host_instr = nullptr, facade = nullptr;
  jobject use_instr = nullptr, token = nullptr, label = nullptr, at = nullptr;
  jobject old_decor = nullptr;
  jobject old_activity = nullptr;
  jobject old_decor_global = nullptr;
  jobject saved_state_global = nullptr;
  jint ident = 0;
  bool committed = false;
  int frame_idx = -1;
  context_cls = env->FindClass("android/content/Context");
  act_cls = env->FindClass("android/app/Activity");
  ai_cls = env->FindClass("android/content/pm/ActivityInfo");
  if (!context_cls || !act_cls || !ai_cls)
    goto done;
  loader = call_obj(env, state->app, context_cls, "getClassLoader",
                    "()Ljava/lang/ClassLoader;");
  resources = call_obj(env, state->app, context_cls, "getResources",
                       "()Landroid/content/res/Resources;");
  if (!loader || !resources) {
    host_log("push: app loader/resources missing");
    goto done;
  }
  matched = find_archive_activity_info(env, host, state->apk_path, cls);
  target_ai = make_activity_info(env, matched, state->pkg, cls,
                                 state->app_info);
  if (!target_ai) {
    host_log("push: ActivityInfo failed for %s", cls);
    goto done;
  }
  target_ctx = create_target_context(env, host, resources, loader,
                                     state->app_info, state->pkg);
  if (!target_ctx) {
    host_log("push: TargetContext failed");
    goto done;
  }
  {
    jclass tc_cls = env->GetObjectClass(target_ctx);
    if (tc_cls) {
      set_obj_field(env, target_ctx, tc_cls, "mApp",
                    "Landroid/app/Application;", state->app);
      env->DeleteLocalRef(tc_cls);
    }
  }
  {
    jclass tc_cls = env->GetObjectClass(target_ctx);
    if (tc_cls) {
      set_obj_field(env, target_ctx, tc_cls, "mApp",
                    "Landroid/app/Application;", state->app);
      env->DeleteLocalRef(tc_cls);
    }
  }
  target_clazz = class_for_name(env, cls, loader);
  if (!target_clazz) {
    host_log("push: class not found %s", cls);
    goto done;
  }
  {
    // singleTop: reuse the top instance through onNewIntent instead of
    // stacking a duplicate Activity, matching the framework launch rules.
    bool single_top = false;
    jfieldID lm_fid = env->GetFieldID(ai_cls, "launchMode", "I");
    if (lm_fid) {
      jint lm = env->GetIntField(target_ai, lm_fid);
      if (env->ExceptionCheck()) {
        clear_exception(env, "ActivityInfo.launchMode");
        lm = 0;
      }
      if (lm == 1)
        single_top = true;
    } else {
      clear_exception(env, "ActivityInfo.launchMode lookup");
    }
    jint flags = 0;
    jclass intent_cls = env->FindClass("android/content/Intent");
    if (intent_cls) {
      jmethodID get_flags = env->GetMethodID(intent_cls, "getFlags", "()I");
      if (get_flags) {
        flags = env->CallIntMethod(intent, get_flags);
        if (env->ExceptionCheck()) {
          clear_exception(env, "Intent.getFlags");
          flags = 0;
        }
      } else {
        clear_exception(env, "Intent.getFlags lookup");
      }
      env->DeleteLocalRef(intent_cls);
    }
    if ((flags & 0x20000000) != 0)
      single_top = true;
    if (single_top && state->activity) {
      char top_name[512] = {};
      jclass class_cls = env->FindClass("java/lang/Class");
      jclass top_cls = env->GetObjectClass(state->activity);
      if (class_cls && top_cls) {
        jmethodID get_name =
            env->GetMethodID(class_cls, "getName", "()Ljava/lang/String;");
        if (get_name) {
          jobject jname = env->CallObjectMethod(top_cls, get_name);
          if (env->ExceptionCheck()) {
            clear_exception(env, "Class.getName");
            jname = nullptr;
          }
          if (jname) {
            jni_copy_string(env, static_cast<jstring>(jname), top_name,
                            sizeof(top_name));
            env->DeleteLocalRef(jname);
          }
        } else {
          clear_exception(env, "Class.getName lookup");
        }
      }
      if (top_cls)
        env->DeleteLocalRef(top_cls);
      if (class_cls)
        env->DeleteLocalRef(class_cls);
      if (top_name[0] && strcmp(top_name, cls) == 0) {
        jclass ni_cls = env->FindClass("android/app/Instrumentation");
        bool delivered = false;
        if (ni_cls && state->instr) {
          jvalue a[2];
          a[0].l = state->activity;
          a[1].l = intent;
          delivered = call_void(env, state->instr, ni_cls,
                                "callActivityOnNewIntent",
                                "(Landroid/app/Activity;Landroid/content/Intent;)V",
                                a);
        }
        if (ni_cls)
          env->DeleteLocalRef(ni_cls);
        host_log("new intent delivered to %s ok=%d", cls, delivered ? 1 : 0);
        committed = delivered;
        goto done;
      }
    }
  }
  if (state->prev_count >= kMaxPrevActivities) {
    host_log("push: activity stack full for %s", cls);
    goto done;
  }
  new_activity = new_instance(env, target_clazz);
  if (!new_activity) {
    host_log("push: instantiate failed %s", cls);
    goto done;
  }
  host_instr = get_obj_field(env, host, act_cls, "mInstrumentation",
                             "Landroid/app/Instrumentation;");
  if (!host_instr) {
    jclass instr_cls = env->FindClass("android/app/Instrumentation");
    if (instr_cls) {
      jmethodID ctor = env->GetMethodID(instr_cls, "<init>", "()V");
      if (ctor)
        host_instr = env->NewObject(instr_cls, ctor);
      if (env->ExceptionCheck()) {
        clear_exception(env, "new Instrumentation");
        host_instr = nullptr;
      }
      env->DeleteLocalRef(instr_cls);
    }
  }
  if (!host_instr)
    goto done;
  {
    jint slot = stub_activity_index_from_instance(env, host);
    facade = create_host_instrumentation(env, host, host_instr, slot);
    use_instr = facade ? facade : host_instr;
  }
  token = get_obj_field(env, host, act_cls, "mToken",
                        "Landroid/os/IBinder;");
  {
    jfieldID ident_fid = env->GetFieldID(act_cls, "mIdent", "I");
    if (ident_fid) {
      ident = env->GetIntField(host, ident_fid);
      if (env->ExceptionCheck())
        clear_exception(env, "mIdent");
    } else {
      clear_exception(env, "mIdent lookup");
    }
  }
  label = new_jstring(env, state->pkg);
  {
    jclass at_cls = env->FindClass("android/app/ActivityThread");
    jmethodID current = framework_get_method(
        env, "android/app/ActivityThread", "currentActivityThread",
        "()Landroid/app/ActivityThread;", true);
    if (at_cls && current) {
      at = env->CallStaticObjectMethod(at_cls, current);
      if (env->ExceptionCheck()) {
        clear_exception(env, "currentActivityThread");
        at = nullptr;
      }
    }
    if (at_cls)
      env->DeleteLocalRef(at_cls);
  }
  if (!at || !invoke_activity_attach(env, new_activity, target_ctx, at,
                                     use_instr, token, ident, state->app,
                                     intent, target_ai, label)) {
    host_log("push: Activity.attach failed for %s", cls);
    goto done;
  }
  set_activity_resources(env, new_activity, resources);
  {
    jint theme = 0;
    jmethodID get_theme = env->GetMethodID(ai_cls, "getThemeResource", "()I");
    if (get_theme) {
      theme = env->CallIntMethod(target_ai, get_theme);
      if (env->ExceptionCheck()) {
        clear_exception(env, "getThemeResource");
        theme = 0;
      }
    } else {
      clear_exception(env, "getThemeResource lookup");
    }
    if (theme == 0 && state->app_info) {
      jclass appi_cls = env->FindClass("android/content/pm/ApplicationInfo");
      if (appi_cls) {
        jfieldID tf = env->GetFieldID(appi_cls, "theme", "I");
        if (tf) {
          theme = env->GetIntField(state->app_info, tf);
          if (env->ExceptionCheck()) {
            clear_exception(env, "ApplicationInfo.theme");
            theme = 0;
          }
        } else {
          env->ExceptionClear();
        }
        env->DeleteLocalRef(appi_cls);
      }
    }
    if (theme != 0) {
      jvalue a[1];
      a[0].i = theme;
      call_void(env, new_activity, act_cls, "setTheme", "(I)V", a);
    }
  }

  icls = env->FindClass("android/app/Instrumentation");
  if (!icls)
    goto done;
  old_activity = state->activity;
  if (!old_activity || !state->instr)
    goto done;
  {
    bool was_created = state->created;
    bool was_started = state->started;
    bool was_resumed = state->resumed;
    // Save the previous page instance state while it can still provide it.
    if (was_created) {
      jclass bundle_cls = env->FindClass("android/os/Bundle");
      if (bundle_cls) {
        jmethodID bctor = env->GetMethodID(bundle_cls, "<init>", "()V");
        jobject bundle = nullptr;
        if (bctor)
          bundle = env->NewObject(bundle_cls, bctor);
        if (env->ExceptionCheck()) {
          clear_exception(env, "Bundle.<init>");
          bundle = nullptr;
        }
        if (bundle) {
          jvalue sa[2];
          sa[0].l = old_activity;
          sa[1].l = bundle;
          call_void(env, state->instr, icls,
                    "callActivityOnSaveInstanceState",
                    "(Landroid/app/Activity;Landroid/os/Bundle;)V", sa);
          saved_state_global = env->NewGlobalRef(bundle);
          env->DeleteLocalRef(bundle);
        }
        env->DeleteLocalRef(bundle_cls);
      } else {
        clear_exception(env, "Bundle class");
      }
    }
    if (was_resumed) {
      jvalue a[1];
      a[0].l = old_activity;
      if (!call_void(env, state->instr, icls, "callActivityOnPause",
                     "(Landroid/app/Activity;)V", a)) {
        host_log("push: pause previous activity failed for %s", cls);
        goto done;
      }
    }
    old_decor = activity_decor(env, old_activity);
    old_decor_global = old_decor ? env->NewGlobalRef(old_decor) : nullptr;

    // Commit the new frame, then run its lifecycle. State flags are only
    // raised as each callback succeeds so a failed page is not left active.
    frame_idx = state->prev_count;
    state->prev_activity[frame_idx] = state->activity;  // transfer ownership
    state->prev_decor[frame_idx] = old_decor_global;    // transfer ownership
    old_decor_global = nullptr;
    state->prev_instr[frame_idx] = state->instr;        // transfer ownership
    state->prev_state[frame_idx] = saved_state_global;  // transfer ownership
    saved_state_global = nullptr;
    state->prev_request_code[frame_idx] = request_code;
    state->prev_created[frame_idx] = was_created;
    state->prev_started[frame_idx] = was_started;
    state->prev_resumed[frame_idx] = was_resumed;
    state->prev_result_delivered[frame_idx] = false;
    state->prev_count = frame_idx + 1;
    state->activity = env->NewGlobalRef(new_activity);
    state->instr = env->NewGlobalRef(use_instr);
    state->created = false;
    state->started = false;
    state->resumed = false;

    bool ok_create = false, ok_start = false, ok_resume = false;
    {
      jvalue ac[2];
      ac[0].l = new_activity;
      ac[1].l = nullptr;
      ok_create = call_void(env, state->instr, icls, "callActivityOnCreate",
                            "(Landroid/app/Activity;Landroid/os/Bundle;)V", ac);
    }
    if (ok_create) {
      state->created = true;
      jvalue a1[1];
      a1[0].l = new_activity;
      ok_start = call_void(env, state->instr, icls, "callActivityOnStart",
                           "(Landroid/app/Activity;)V", a1);
    }
    if (ok_create && ok_start) {
      state->started = true;
      jvalue a2[1];
      a2[0].l = new_activity;
      ok_resume = call_void(env, state->instr, icls, "callActivityOnResume",
                            "(Landroid/app/Activity;)V", a2);
    }
    if (ok_create && ok_start && ok_resume) {
      state->resumed = true;
      if (present_activity_decor(env, host, new_activity)) {
        if (was_started && state->prev_instr[frame_idx]) {
          jvalue a3[1];
          a3[0].l = old_activity;
          if (call_void(env, state->prev_instr[frame_idx], icls,
                        "callActivityOnStop", "(Landroid/app/Activity;)V",
                        a3)) {
            state->prev_started[frame_idx] = false;
          }
        }
        host_log("pushed target activity %s request=%d depth=%d", cls,
                 static_cast<int>(request_code), state->prev_count);
        committed = true;
        goto done;
      }
      host_log("push: presenting decor failed for %s", cls);
    }

    host_log("push: lifecycle failed for %s create=%d start=%d resume=%d", cls,
             ok_create ? 1 : 0, ok_start ? 1 : 0, ok_resume ? 1 : 0);
    // Tear down the partially created page.
    if (state->resumed && state->instr) {
      jvalue a[1];
      a[0].l = new_activity;
      call_void(env, state->instr, icls, "callActivityOnPause",
                "(Landroid/app/Activity;)V", a);
    }
    if (state->started && state->instr) {
      jvalue a[1];
      a[0].l = new_activity;
      call_void(env, state->instr, icls, "callActivityOnStop",
                "(Landroid/app/Activity;)V", a);
    }
    if (state->created && state->instr) {
      jvalue a[1];
      a[0].l = new_activity;
      call_void(env, state->instr, icls, "callActivityOnDestroy",
                "(Landroid/app/Activity;)V", a);
    }
    // Roll the stack slot back to the previous page.
    state->prev_count = frame_idx;
    delete_global(env, state->activity);
    delete_global(env, state->instr);
    state->activity = state->prev_activity[frame_idx];
    state->prev_activity[frame_idx] = nullptr;
    state->instr = state->prev_instr[frame_idx];
    state->prev_instr[frame_idx] = nullptr;
    delete_global(env, state->prev_decor[frame_idx]);
    delete_global(env, state->prev_state[frame_idx]);
    state->prev_request_code[frame_idx] = -1;
    state->created = state->prev_created[frame_idx];
    state->started = state->prev_started[frame_idx];
    state->resumed = false;
    bool restore_resume = state->prev_resumed[frame_idx];
    state->prev_created[frame_idx] = false;
    state->prev_started[frame_idx] = false;
    state->prev_resumed[frame_idx] = false;
    state->prev_result_delivered[frame_idx] = false;
    frame_idx = -1;
    if (state->activity)
      present_activity_decor(env, host, state->activity);
    if (restore_resume && state->instr) {
      jvalue r[1];
      r[0].l = state->activity;
      if (call_void(env, state->instr, icls, "callActivityOnResume",
                    "(Landroid/app/Activity;)V", r))
        state->resumed = true;
    }
  }
done:
  if (old_decor_global)
    delete_global(env, old_decor_global);
  if (saved_state_global)
    delete_global(env, saved_state_global);
  if (old_decor)
    env->DeleteLocalRef(old_decor);
  if (icls)
    env->DeleteLocalRef(icls);
  if (at)
    env->DeleteLocalRef(at);
  if (label)
    env->DeleteLocalRef(label);
  if (token)
    env->DeleteLocalRef(token);
  if (facade)
    env->DeleteLocalRef(facade);
  if (host_instr)
    env->DeleteLocalRef(host_instr);
  if (new_activity)
    env->DeleteLocalRef(new_activity);
  if (target_clazz)
    env->DeleteLocalRef(target_clazz);
  if (target_ctx)
    env->DeleteLocalRef(target_ctx);
  if (target_ai)
    env->DeleteLocalRef(target_ai);
  if (matched)
    env->DeleteLocalRef(matched);
  if (resources)
    env->DeleteLocalRef(resources);
  if (loader)
    env->DeleteLocalRef(loader);
  if (ai_cls)
    env->DeleteLocalRef(ai_cls);
  if (act_cls)
    env->DeleteLocalRef(act_cls);
  if (context_cls)
    env->DeleteLocalRef(context_cls);
  return committed;
}

bool pop_target_activity(JNIEnv* env, HostState* st, jint result_code,
                         jobject result_data) {
  if (!env || !st || st->prev_count <= 0)
    return false;
  jobject cur = st->activity ? env->NewLocalRef(st->activity) : nullptr;
  jclass icls = env->FindClass("android/app/Instrumentation");
  if (!icls) {
    if (cur)
      env->DeleteLocalRef(cur);
    return false;
  }
  bool cur_created = st->created;
  bool cur_started = st->started;
  bool cur_resumed = st->resumed;
  jobject old_activity = st->activity;
  jobject old_instr = st->instr;
  if (cur && old_instr && cur_resumed) {
    jvalue a[1];
    a[0].l = cur;
    if (!call_void(env, old_instr, icls, "callActivityOnPause",
                   "(Landroid/app/Activity;)V", a)) {
      host_log("pop: pause failed, keeping current activity depth=%d",
               st->prev_count);
      env->DeleteLocalRef(icls);
      if (cur)
        env->DeleteLocalRef(cur);
      return false;
    }
    st->resumed = false;
  }
  int idx = st->prev_count - 1;
  jobject prev = st->prev_activity[idx];
  jobject prev_instr = st->prev_instr[idx];
  jobject prev_state = st->prev_state[idx];
  jobject prev_decor = st->prev_decor[idx];
  jint req = st->prev_request_code[idx];
  bool prev_created = st->prev_created[idx];
  bool prev_was_started = st->prev_started[idx];
  bool prev_was_resumed = st->prev_resumed[idx];
  bool result_delivered = st->prev_result_delivered[idx];

  // Promote the previous frame before any callback so re-entrant queries see
  // A at the top (depth == idx) while it restarts, receives results and
  // resumes.  The frame slot is retained in locals for rollback.
  st->prev_activity[idx] = nullptr;
  st->prev_instr[idx] = nullptr;
  st->prev_state[idx] = nullptr;
  st->prev_decor[idx] = nullptr;
  st->prev_request_code[idx] = -1;
  st->prev_created[idx] = false;
  st->prev_started[idx] = false;
  st->prev_resumed[idx] = false;
  st->prev_result_delivered[idx] = false;
  st->prev_count = idx;
  st->activity = prev;
  st->instr = prev_instr;
  st->created = prev_created;
  st->started = prev_was_started;
  st->resumed = false;

  bool restored_ok = prev && prev_instr;
  bool ui_swapped = false;
  if (restored_ok) {
    if (prev_decor) {
      jclass view_cls = env->FindClass("android/view/View");
      if (view_cls) {
        jobject parent = call_obj(env, prev_decor, view_cls, "getParent",
                                  "()Landroid/view/ViewParent;");
        if (parent) {
          jclass vg_cls = env->FindClass("android/view/ViewGroup");
          if (vg_cls) {
            jvalue a[1];
            a[0].l = prev_decor;
            call_void(env, parent, vg_cls, "removeView",
                      "(Landroid/view/View;)V", a);
            env->DeleteLocalRef(vg_cls);
          }
          env->DeleteLocalRef(parent);
        }
        env->DeleteLocalRef(view_cls);
      }
      bool content_ok = false;
      jclass act_cls = env->FindClass("android/app/Activity");
      if (act_cls && st->host) {
        jvalue sc[1];
        sc[0].l = prev_decor;
        content_ok = call_void(env, st->host, act_cls, "setContentView",
                               "(Landroid/view/View;)V", sc);
        env->DeleteLocalRef(act_cls);
      }
      if (content_ok) {
        install_window_callback(env, st->host, prev);
        ui_swapped = true;
      } else {
        restored_ok = false;
      }
    } else if (prev) {
      if (present_activity_decor(env, st->host, prev))
        ui_swapped = true;
      else
        restored_ok = false;
    }
  }

  bool restarted = false;
  bool started_here = false;
  if (restored_ok) {
    jvalue a[1];
    a[0].l = prev;
    if (!prev_was_started) {
      if (prev_created) {
        restarted = call_void(env, prev_instr, icls, "callActivityOnRestart",
                              "(Landroid/app/Activity;)V", a);
        if (!restarted)
          restored_ok = false;
      }
      if (restored_ok) {
        if (call_void(env, prev_instr, icls, "callActivityOnStart",
                      "(Landroid/app/Activity;)V", a)) {
          started_here = true;
          st->started = true;
        } else {
          restored_ok = false;
        }
      }
    }
    if (restored_ok) {
      if (req >= 0 && !result_delivered) {
        // Framework order: the request record is consumed before the result
        // callback runs, so a callback that re-registers the same request
        // code leaves the new entry intact.  The delivered flag flips only
        // after the callback succeeds so a failure can be retried.
        engine_stub_permission_index(static_cast<int>(req));
        if (invoke_activity_int_method(env, prev, "onActivityResult",
                                       "(IILandroid/content/Intent;)V", req,
                                       result_code, result_data))
          result_delivered = true;
        else
          restored_ok = false;
      }
      if (restored_ok &&
          !call_void(env, prev_instr, icls, "callActivityOnResume",
                     "(Landroid/app/Activity;)V", a))
        restored_ok = false;
    }
  }

  if (!restored_ok) {
    // Transactional rollback: undo the partial restore and put B back on top.
    if (started_here && prev && prev_instr) {
      jvalue sa[1];
      sa[0].l = prev;
      call_void(env, prev_instr, icls, "callActivityOnStop",
                "(Landroid/app/Activity;)V", sa);
    }
    if (ui_swapped && cur)
      present_activity_decor(env, st->host, cur);
    st->prev_count = idx + 1;
    st->prev_activity[idx] = prev;
    st->prev_instr[idx] = prev_instr;
    st->prev_state[idx] = prev_state;
    st->prev_decor[idx] = prev_decor;
    st->prev_request_code[idx] = req;
    st->prev_created[idx] = prev_created;
    st->prev_started[idx] = prev_was_started;
    st->prev_resumed[idx] = prev_was_resumed;
    st->prev_result_delivered[idx] = result_delivered;
    st->activity = old_activity;
    st->instr = old_instr;
    st->created = cur_created;
    st->started = cur_started;
    if (cur && old_instr && cur_resumed) {
      jvalue ra[1];
      ra[0].l = cur;
      if (call_void(env, old_instr, icls, "callActivityOnResume",
                    "(Landroid/app/Activity;)V", ra))
        st->resumed = true;
      else
        st->resumed = false;
    } else {
      st->resumed = false;
    }
    host_log("pop failed: depth=%d restarted=%d started=%d resumed=%d",
             st->prev_count, restarted ? 1 : 0, st->started ? 1 : 0,
             st->resumed ? 1 : 0);
    env->DeleteLocalRef(icls);
    if (cur)
      env->DeleteLocalRef(cur);
    return false;
  }

  // Commit the already-promoted frame and destroy the finished page.
  st->started = true;
  st->resumed = true;
  delete_global(env, old_activity);
  if (prev_state)
    delete_global(env, prev_state);
  if (prev_decor)
    delete_global(env, prev_decor);

  if (cur && old_instr) {
    jvalue a[1];
    a[0].l = cur;
    if (cur_started)
      call_void(env, old_instr, icls, "callActivityOnStop",
                "(Landroid/app/Activity;)V", a);
    if (cur_created)
      call_void(env, old_instr, icls, "callActivityOnDestroy",
                "(Landroid/app/Activity;)V", a);
  }
  if (old_instr)
    delete_global(env, old_instr);
  if (cur)
    env->DeleteLocalRef(cur);

  host_log("popped target activity request=%d depth=%d restarted=%d "
           "started=%d resumed=%d",
           static_cast<int>(req), st->prev_count, restarted ? 1 : 0,
           st->started ? 1 : 0, st->resumed ? 1 : 0);
  env->DeleteLocalRef(icls);
  return true;
}

enum HostFinishStatus {
  kHostFinishNotHandled = 0,
  kHostFinishHandled = 1,
  kHostFinishDeferred = 2,
  kHostFinishFailed = 3,
};

void queue_deferred_action(JNIEnv* env, HostState* st, int action,
                           jint result_code, jobject result_data,
                           jint finish_task) {
  if (!env || !st)
    return;
  if (st->deferred_action)
    host_log("deferred action overwritten old=%d new=%d", st->deferred_action,
             action);
  st->deferred_action = action;
  st->deferred_result_code = result_code;
  st->deferred_finish_task = finish_task;
  delete_global(env, st->deferred_result_data);
  st->deferred_result_data =
      (action == 1 && result_data) ? env->NewGlobalRef(result_data) : nullptr;
}

jint drain_deferred_actions(JNIEnv* env, HostState* st) {
  if (!env || !st)
    return kHostFinishFailed;
  jint result = kHostFinishHandled;
  int guard = 0;
  while (st->deferred_action && !st->transition && guard++ < 8) {
    int action = st->deferred_action;
    jint result_code = st->deferred_result_code;
    jobject result_data = st->deferred_result_data;
    st->deferred_action = 0;
    st->deferred_result_data = nullptr;
    if (st->prev_count <= 0) {
      if (action == 1) {
        // A re-entrant finish of the root page closes the host through the
        // normal Activity.finish() delegate path.
        jclass act_cls = env->FindClass("android/app/Activity");
        bool ok = false;
        if (act_cls) {
          ok = call_void(env, st->host, act_cls, "finish", "()V");
          env->DeleteLocalRef(act_cls);
        }
        if (!ok)
          host_log("deferred root finish failed");
        result = ok ? kHostFinishHandled : kHostFinishFailed;
      } else {
        // Root back during a transition: do not silently finish the host.
        host_log("deferred root back recorded at root");
        result = kHostFinishHandled;
      }
    } else {
      st->transition = true;
      bool ok = pop_target_activity(
          env, st, action == 1 ? result_code : 0,
          action == 1 ? result_data : nullptr);
      st->transition = false;
      if (!ok)
        host_log("deferred %s pop failed depth=%d",
                 action == 1 ? "finish" : "back", st->prev_count);
      result = ok ? kHostFinishHandled : kHostFinishFailed;
    }
    if (result_data)
      env->DeleteGlobalRef(result_data);
  }
  if (st->deferred_action)
    result = kHostFinishDeferred;
  return result;
}

jint JNICALL host_ac_finish(JNIEnv* env, jclass, jobject token,
                            jint result_code, jobject result_data,
                            jint finish_task) {
  if (!env || !token)
    return kHostFinishNotHandled;
  HostState* st = host_state_for_token(env, token);
  if (!st || !st->activity)
    return kHostFinishNotHandled;
  if (st->transition) {
    queue_deferred_action(env, st, 1, result_code, result_data, finish_task);
    host_log("activity client finish deferred during transition");
    return kHostFinishDeferred;
  }
  if (st->prev_count <= 0) {
    // Explicit finish of the root page: delegate to the real ActivityClient.
    host_log("activity client finish root forwarded finishTask=%d",
             static_cast<int>(finish_task));
    return kHostFinishNotHandled;
  }
  st->transition = true;
  bool ok = pop_target_activity(env, st, result_code, result_data);
  st->transition = false;
  jint status = ok ? kHostFinishHandled : kHostFinishFailed;
  if (st->deferred_action) {
    jint drained = drain_deferred_actions(env, st);
    if (!ok || drained != kHostFinishHandled)
      status = ok ? drained : kHostFinishFailed;
  }
  host_log("activity client finish popped=%d depth=%d finishTask=%d status=%d",
           ok ? 1 : 0, st->prev_count, static_cast<int>(finish_task),
           static_cast<int>(status));
  return status;
}

jint JNICALL host_ac_back_root(JNIEnv* env, jclass, jobject token) {
  if (!env || !token)
    return kHostFinishNotHandled;
  HostState* st = host_state_for_token(env, token);
  if (!st || !st->activity)
    return kHostFinishNotHandled;
  if (st->transition) {
    queue_deferred_action(env, st, 2, 0, nullptr, 0);
    host_log("activity client back-root deferred during transition");
    return kHostFinishDeferred;
  }
  if (st->prev_count <= 0)
    return kHostFinishNotHandled;
  st->transition = true;
  bool ok = pop_target_activity(env, st, 0, nullptr);
  st->transition = false;
  jint status = ok ? kHostFinishHandled : kHostFinishFailed;
  if (st->deferred_action) {
    jint drained = drain_deferred_actions(env, st);
    if (!ok || drained != kHostFinishHandled)
      status = ok ? drained : kHostFinishFailed;
  }
  host_log("activity client back-root popped=%d depth=%d status=%d",
           ok ? 1 : 0, st->prev_count, static_cast<int>(status));
  return status;
}

jboolean JNICALL host_instr_start_activity(JNIEnv* env, jclass,
                                           jint activity_index, jobject intent,
                                           jint request_code) {
  if (!env || !intent)
    return JNI_FALSE;
  jobject host = find_host_by_index(env, activity_index);
  if (!host)
    return JNI_FALSE;
  HostState* st = host_state_for(env, host);
  if (!st || !st->created || !st->pkg[0]) {
    env->DeleteLocalRef(host);
    return JNI_FALSE;
  }
  jclass intent_cls = env->FindClass("android/content/Intent");
  jclass cn_cls = env->FindClass("android/content/ComponentName");
  char pkg[256] = {};
  char cls[256] = {};
  bool internal = false;
  if (intent_cls && cn_cls) {
    jobject comp = call_obj(env, intent, intent_cls, "getComponent",
                            "()Landroid/content/ComponentName;");
    if (comp) {
      jobject jpkg = call_obj(env, comp, cn_cls, "getPackageName",
                              "()Ljava/lang/String;");
      jobject jcls = call_obj(env, comp, cn_cls, "getClassName",
                              "()Ljava/lang/String;");
      if (jpkg) {
        jni_copy_string(env, static_cast<jstring>(jpkg), pkg, sizeof(pkg));
        env->DeleteLocalRef(jpkg);
      }
      if (jcls) {
        jni_copy_string(env, static_cast<jstring>(jcls), cls, sizeof(cls));
        env->DeleteLocalRef(jcls);
      }
      env->DeleteLocalRef(comp);
    }
    if (!pkg[0]) {
      jobject jp = call_obj(env, intent, intent_cls, "getPackage",
                            "()Ljava/lang/String;");
      if (jp) {
        jni_copy_string(env, static_cast<jstring>(jp), pkg, sizeof(pkg));
        env->DeleteLocalRef(jp);
      }
    }
  }
  if (pkg[0] && cls[0] && strcmp(pkg, st->pkg) == 0)
    internal = true;
  if (internal && cls[0] == '.') {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", pkg, cls);
    snprintf(cls, sizeof(cls), "%s", expanded);
  }
  bool ok = false;
  if (internal) {
    host_log("intercept startActivity %s/%s request=%d", pkg, cls,
             static_cast<int>(request_code));
    ok = push_target_activity(env, st, intent, cls, request_code);
  }
  if (intent_cls)
    env->DeleteLocalRef(intent_cls);
  if (cn_cls)
    env->DeleteLocalRef(cn_cls);
  env->DeleteLocalRef(host);
  return ok ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL host_instr_finish_activity(JNIEnv* env, jclass,
                                            jint activity_index,
                                            jint result_code,
                                            jobject result_data) {
  if (!env)
    return JNI_FALSE;
  jobject host = find_host_by_index(env, activity_index);
  if (!host)
    return JNI_FALSE;
  HostState* st = host_state_for(env, host);
  if (!st) {
    env->DeleteLocalRef(host);
    return JNI_FALSE;
  }
  jobject field_data = nullptr;
  if (!result_data && st->activity) {
    jclass act_cls = env->FindClass("android/app/Activity");
    if (act_cls) {
      jfieldID rc = env->GetFieldID(act_cls, "mResultCode", "I");
      if (rc) {
        result_code = env->GetIntField(st->activity, rc);
        if (env->ExceptionCheck())
          clear_exception(env, "mResultCode");
      } else {
        clear_exception(env, "mResultCode lookup");
      }
      field_data = get_obj_field(env, st->activity, act_cls, "mResultData",
                                 "Landroid/content/Intent;");
      env->DeleteLocalRef(act_cls);
    }
    if (field_data)
      result_data = field_data;
  }
  bool ok = false;
  if (st->prev_count > 0) {
    ok = pop_target_activity(env, st, result_code, result_data);
  } else {
    jclass act_cls = env->FindClass("android/app/Activity");
    if (act_cls) {
      ok = call_void(env, host, act_cls, "finish", "()V");
      env->DeleteLocalRef(act_cls);
    }
    host_log("finish root host result=%d", static_cast<int>(result_code));
  }
  if (field_data)
    env->DeleteLocalRef(field_data);
  env->DeleteLocalRef(host);
  return ok ? JNI_TRUE : JNI_FALSE;
}

}  // namespace

// ---------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------

static bool g_target_host_last_launch_ok = false;

bool target_host_last_launch_ok() { return g_target_host_last_launch_ok; }

bool target_host_launch(JNIEnv* env) {
  g_target_host_last_launch_ok = false;
  if (!env)
    return false;
  patch_hidden_api_checks();
  ensure_java_debuggable();
  engine_exempt_hidden_api(env);
  jclass stub_cls = env->FindClass("com/sanbuff/stub/StubActivity");
  if (!stub_cls) {
    clear_exception(env, "FindClass StubActivity");
    return false;
  }
  jfieldID inst_fid = env->GetStaticFieldID(
      stub_cls, "sInstance", "Landroid/app/Activity;");
  jobject host = nullptr;
  if (inst_fid) {
    host = env->GetStaticObjectField(stub_cls, inst_fid);
    if (env->ExceptionCheck()) {
      clear_exception(env, "sInstance");
      host = nullptr;
    }
  } else {
    clear_exception(env, "sInstance lookup");
  }
  env->DeleteLocalRef(stub_cls);
  if (!host) {
    host_log("launch: no StubActivity instance");
    return false;
  }
  jclass activity_cls = env->FindClass("android/app/Activity");
  if (!activity_cls) {
    clear_exception(env, "Activity class");
    env->DeleteLocalRef(host);
    return false;
  }
  jobject stub_intent =
      call_obj(env, host, activity_cls, "getIntent", "()Landroid/content/Intent;");
  if (!stub_intent) {
    host_log("launch: no stub intent");
    env->DeleteLocalRef(activity_cls);
    env->DeleteLocalRef(host);
    return false;
  }
  char launch_pkg[256] = {};
  char launch_cls[256] = {};
  intent_get_string_extra(env, stub_intent, "TARGET_PACKAGE", launch_pkg,
                          sizeof(launch_pkg));
  intent_get_string_extra(env, stub_intent, "TARGET_CLASS", launch_cls,
                          sizeof(launch_cls));
  if (launch_cls[0] == '.' && launch_pkg[0]) {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", launch_pkg, launch_cls);
    snprintf(launch_cls, sizeof(launch_cls), "%s", expanded);
  }
  if (!launch_pkg[0] || !launch_cls[0]) {
    // Original Sanbuff launch contract: StubActivity always carries
    // TARGET_PACKAGE and TARGET_CLASS for the native target host.
    host_log("launch: missing TARGET_PACKAGE/TARGET_CLASS");
    env->DeleteLocalRef(stub_intent);
    env->DeleteLocalRef(activity_cls);
    env->DeleteLocalRef(host);
    return false;
  }
  install_activity_client_proxy(env, host);

  HostState* existing = host_state_for(env, host);
  if (existing && existing->used && existing->created && launch_pkg[0] &&
      strcmp(launch_pkg, existing->pkg) == 0 && launch_cls[0] &&
      strcmp(launch_cls, existing->cls) == 0) {
    host_log("adopted existing target session %s", launch_cls);
    g_target_host_last_launch_ok = true;
    env->DeleteLocalRef(stub_intent);
    env->DeleteLocalRef(activity_cls);
    env->DeleteLocalRef(host);
    return true;
  }
  if (existing)
    destroy_session(env, existing);

  // A recreated StubActivity (configuration change) adopts the still-live
  // target session whose previous host is no longer registered.
  prune_closed_sessions(env);
  HostState* adopt = nullptr;
  for (auto& st : g_hosts) {
    if (st.used && st.created && st.host && st.activity && launch_pkg[0] &&
        strcmp(st.pkg, launch_pkg) == 0 && launch_cls[0] &&
        strcmp(st.cls, launch_cls) == 0 &&
        !engine_stub_host_registered(env, st.host) &&
        host_is_changing_configurations(env, st.host)) {
      adopt = &st;
      break;
    }
  }
  if (adopt) {
    adopt_target_window(env, adopt, host);
    host_log("adopted existing target session %s", launch_cls);
    g_target_host_last_launch_ok = true;
    env->DeleteLocalRef(stub_intent);
    env->DeleteLocalRef(activity_cls);
    env->DeleteLocalRef(host);
    return true;
  }

  HostState* state = alloc_host_state(env);
  if (!state) {
    host_log("launch: session table full");
    env->DeleteLocalRef(stub_intent);
    env->DeleteLocalRef(activity_cls);
    env->DeleteLocalRef(host);
    return false;
  }
  bool ok = launch_target(env, host, stub_intent, activity_cls, state);
  if (!ok)
    clear_host_state(env, state);
  g_target_host_last_launch_ok = ok;
  env->DeleteLocalRef(stub_intent);
  env->DeleteLocalRef(activity_cls);
  env->DeleteLocalRef(host);
  return ok;
}

void target_host_on_resume(JNIEnv* env, jobject host) {
  HostState* st = host_state_for(env, host);
  if (!env || !st || !st->activity || !st->instr || !st->created)
    return;
  jclass icls = env->FindClass("android/app/Instrumentation");
  if (!icls)
    return;
  if (!st->started) {
    jvalue a[1];
    a[0].l = st->activity;
    if (!call_void(env, st->instr, icls, "callActivityOnStart",
                   "(Landroid/app/Activity;)V", a)) {
      host_log("resume: target activity onStart failed");
      env->DeleteLocalRef(icls);
      return;
    }
    st->started = true;
  }
  if (!st->resumed) {
    jvalue a[1];
    a[0].l = st->activity;
    if (call_void(env, st->instr, icls, "callActivityOnResume",
                  "(Landroid/app/Activity;)V", a)) {
      st->resumed = true;
      update_record_paused(env, st, JNI_FALSE);
    }
  }
  env->DeleteLocalRef(icls);
}

void target_host_on_pause(JNIEnv* env, jobject host) {
  HostState* st = host_state_for(env, host);
  if (!env || !st || !st->activity || !st->instr || !st->resumed)
    return;
  jclass icls = env->FindClass("android/app/Instrumentation");
  if (!icls)
    return;
  jvalue a[1];
  a[0].l = st->activity;
  call_void(env, st->instr, icls, "callActivityOnPause",
            "(Landroid/app/Activity;)V", a);
  st->resumed = false;
  update_record_paused(env, st, JNI_TRUE);
  env->DeleteLocalRef(icls);
}

namespace {

jmethodID find_method_try(JNIEnv* env, jclass cls, const char* name,
                          const char* const* sigs, int count, bool is_static) {
  if (!env || !cls || !name)
    return nullptr;
  for (int i = 0; i < count; ++i) {
    jmethodID mid = is_static
                        ? env->GetStaticMethodID(cls, name, sigs[i])
                        : env->GetMethodID(cls, name, sigs[i]);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      mid = nullptr;
    }
    if (mid)
      return mid;
  }
  return nullptr;
}

bool schedule_return_is_void(const char* desc) {
  if (!desc)
    return false;
  const char* close = strchr(desc, ')');
  return close && close[1] == 'V';
}

bool schedule_return_is_reference(const char* desc) {
  if (!desc)
    return false;
  const char* close = strchr(desc, ')');
  return close && (close[1] == 'L' || close[1] == '[');
}

bool invoke_confirmed_schedule(JNIEnv* env, jobject tx, jmethodID mid,
                               const char* desc) {
  if (!env || !tx || !mid || !desc)
    return false;
  if (schedule_return_is_void(desc)) {
    env->CallVoidMethod(tx, mid);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      return false;
    }
    return true;
  }
  if (schedule_return_is_reference(desc)) {
    jobject ret = env->CallObjectMethod(tx, mid);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      if (ret)
        env->DeleteLocalRef(ret);
      return false;
    }
    if (ret)
      env->DeleteLocalRef(ret);
    return true;
  }
  host_log("schedule unsupported return descriptor=%s", desc);
  return false;
}

bool schedule_client_transaction(JNIEnv* env, jobject tx, HostState* st,
                                 jclass ct_cls) {
  if (!env || !tx || !ct_cls)
    return false;
  if (st && st->tx_schedule) {
    env->CallVoidMethod(tx, st->tx_schedule);
    if (env->ExceptionCheck())
      env->ExceptionClear();
    else
      return true;
  }
  // Fixed object-return signatures used by recent framework versions.
  static const char* const kObjectSigs[] = {
      "()Landroid/app/servertransaction/ClientTransaction;",
      "()Landroid/os/IBinder;", "()Ljava/lang/Object;"};
  for (const char* sig : kObjectSigs) {
    jmethodID mid = env->GetMethodID(ct_cls, "schedule", sig);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      mid = nullptr;
    }
    if (!mid)
      continue;
    if (invoke_confirmed_schedule(env, tx, mid, sig))
      return true;
  }
  // Cached dynamic lookup (resolved and validated through reflection).
  bool dynamic_static = false;
  char dynamic_desc[256] = {};
  jmethodID dynamic_mid = framework_get_dynamic_method(
      env, "android/app/servertransaction/ClientTransaction", "schedule",
      &dynamic_static, dynamic_desc, sizeof(dynamic_desc));
  if (dynamic_mid && !dynamic_static && dynamic_desc[0]) {
    if (invoke_confirmed_schedule(env, tx, dynamic_mid, dynamic_desc))
      return true;
  }
  // Reflection fallback: every candidate must have its return type
  // confirmed.  A failed query aborts instead of assuming an object result.
  jclass class_cls = env->FindClass("java/lang/Class");
  jclass method_cls = env->FindClass("java/lang/reflect/Method");
  if (!class_cls || !method_cls) {
    env->ExceptionClear();
    if (class_cls)
      env->DeleteLocalRef(class_cls);
    if (method_cls)
      env->DeleteLocalRef(method_cls);
    host_log("schedule reflection aborted: class lookup failed");
    return false;
  }
  jmethodID gm = env->GetMethodID(class_cls, "getMethods",
                                  "()[Ljava/lang/reflect/Method;");
  jmethodID name_mid =
      env->GetMethodID(method_cls, "getName", "()Ljava/lang/String;");
  jmethodID params_mid = env->GetMethodID(
      method_cls, "getParameterTypes", "()[Ljava/lang/Class;");
  jmethodID ret_mid = env->GetMethodID(
      method_cls, "getReturnType", "()Ljava/lang/Class;");
  jmethodID cname_mid =
      env->GetMethodID(class_cls, "getName", "()Ljava/lang/String;");
  if (env->ExceptionCheck() || !gm || !name_mid || !params_mid || !ret_mid ||
      !cname_mid) {
    env->ExceptionClear();
    env->DeleteLocalRef(class_cls);
    env->DeleteLocalRef(method_cls);
    host_log("schedule reflection aborted: method query setup failed");
    return false;
  }
  jobjectArray methods =
      static_cast<jobjectArray>(env->CallObjectMethod(ct_cls, gm));
  if (env->ExceptionCheck() || !methods) {
    env->ExceptionClear();
    if (methods)
      env->DeleteLocalRef(methods);
    env->DeleteLocalRef(class_cls);
    env->DeleteLocalRef(method_cls);
    host_log("schedule reflection aborted: getMethods failed");
    return false;
  }
  bool scheduled = false;
  bool query_failed = false;
  jsize count = env->GetArrayLength(methods);
  for (jsize mi = 0; mi < count && !scheduled && !query_failed; ++mi) {
    jobject method = env->GetObjectArrayElement(methods, mi);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      query_failed = true;
      break;
    }
    if (!method)
      continue;
    jstring jname =
        static_cast<jstring>(env->CallObjectMethod(method, name_mid));
    if (env->ExceptionCheck() || !jname) {
      env->ExceptionClear();
      if (jname)
        env->DeleteLocalRef(jname);
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    char name[128] = {};
    bool have_name = jni_copy_string(env, jname, name, sizeof(name));
    env->DeleteLocalRef(jname);
    if (!have_name) {
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    if (strcmp(name, "schedule") != 0) {
      env->DeleteLocalRef(method);
      continue;
    }
    jobjectArray params =
        static_cast<jobjectArray>(env->CallObjectMethod(method, params_mid));
    if (env->ExceptionCheck() || !params) {
      env->ExceptionClear();
      if (params)
        env->DeleteLocalRef(params);
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    jsize param_count = env->GetArrayLength(params);
    env->DeleteLocalRef(params);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    if (param_count != 0) {
      env->DeleteLocalRef(method);
      continue;
    }
    jobject ret_cls = env->CallObjectMethod(method, ret_mid);
    if (env->ExceptionCheck() || !ret_cls) {
      env->ExceptionClear();
      if (ret_cls)
        env->DeleteLocalRef(ret_cls);
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    jstring rname =
        static_cast<jstring>(env->CallObjectMethod(ret_cls, cname_mid));
    env->DeleteLocalRef(ret_cls);
    if (env->ExceptionCheck() || !rname) {
      env->ExceptionClear();
      if (rname)
        env->DeleteLocalRef(rname);
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    char ret_name[128] = {};
    bool have_ret = jni_copy_string(env, rname, ret_name, sizeof(ret_name));
    env->DeleteLocalRef(rname);
    if (!have_ret || !ret_name[0]) {
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    bool returns_void = strcmp(ret_name, "void") == 0;
    bool returns_reference = ret_name[0] == '[';
    if (!returns_void && !returns_reference) {
      static const char* const kPrimitives[] = {
          "boolean", "byte", "char", "short", "int",
          "long", "float", "double"};
      bool primitive = false;
      for (const char* p : kPrimitives) {
        if (strcmp(ret_name, p) == 0) {
          primitive = true;
          break;
        }
      }
      if (primitive) {
        host_log("schedule reflection aborted: primitive return %s",
                 ret_name);
        env->DeleteLocalRef(method);
        query_failed = true;
        break;
      }
      returns_reference = true;
    }
    jmethodID reflected = env->FromReflectedMethod(method);
    if (env->ExceptionCheck() || !reflected) {
      env->ExceptionClear();
      env->DeleteLocalRef(method);
      query_failed = true;
      host_log("schedule reflection aborted: FromReflectedMethod failed");
      break;
    }
    if (returns_void) {
      env->CallVoidMethod(tx, reflected);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
      } else {
        scheduled = true;
      }
    } else if (returns_reference) {
      jobject ret = env->CallObjectMethod(tx, reflected);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        if (ret)
          env->DeleteLocalRef(ret);
      } else {
        if (ret)
          env->DeleteLocalRef(ret);
        scheduled = true;
      }
    }
    env->DeleteLocalRef(method);
  }
  if (!scheduled && query_failed)
    host_log("schedule reflection aborted: query failure");
  env->DeleteLocalRef(methods);
  env->DeleteLocalRef(class_cls);
  env->DeleteLocalRef(method_cls);
  return scheduled;
}

// Port of 0x293500 / 0x28d300 result dispatch: build
// ResultInfo(null, requestCode, resultCode, data) -> ArrayList ->
// ActivityResultItem -> ClientTransaction(obtain or ctor) -> addCallback ->
// schedule.  The transaction executes through the ActivityThread framework;
// the virtual page itself is also notified through its host session.
bool schedule_activity_result_transaction(JNIEnv* env, jobject host,
                                          HostState* st, int request_code,
                                          int result_code, jobject data) {
  if (!env || !host || !st)
    return false;
  jclass at_cls = framework_find_class(env, "android/app/ActivityThread");
  if (!at_cls) {
    at_cls = env->FindClass("android/app/ActivityThread");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      at_cls = nullptr;
    }
  }
  if (!at_cls)
    return false;
  jmethodID current_mid = framework_get_method(
      env, "android/app/ActivityThread", "currentActivityThread",
      "()Landroid/app/ActivityThread;", true);
  if (!current_mid) {
    current_mid = env->GetStaticMethodID(
        at_cls, "currentActivityThread", "()Landroid/app/ActivityThread;");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      current_mid = nullptr;
    }
  }
  jobject thread =
      current_mid ? env->CallStaticObjectMethod(at_cls, current_mid) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    thread = nullptr;
  }
  if (!thread) {
    env->DeleteLocalRef(at_cls);
    return false;
  }
  const char* gat_sigs[] = {
      "()Landroid/app/ActivityThread$ApplicationThread;",
      "()Landroid/app/IApplicationThread;"};
  jmethodID gat = find_method_try(env, at_cls, "getApplicationThread",
                                  gat_sigs, 2, false);
  if (!gat) {
    gat = framework_get_dynamic_method(env, "android/app/ActivityThread",
                                       "getApplicationThread", nullptr, nullptr,
                                       0);
  }
  jobject app_thread = gat ? env->CallObjectMethod(thread, gat) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    app_thread = nullptr;
  }
  env->DeleteLocalRef(thread);
  if (!app_thread) {
    env->DeleteLocalRef(at_cls);
    return false;
  }
  jobject token = nullptr;
  bool token_local = false;
  if (st->token) {
    token = env->NewLocalRef(st->token);
    token_local = token != nullptr;
  }
  if (!token) {
    jclass act_cls = env->FindClass("android/app/Activity");
    if (act_cls) {
      jfieldID tf = env->GetFieldID(act_cls, "mToken",
                                    "Landroid/os/IBinder;");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        tf = nullptr;
      }
      if (tf) {
        token = env->GetObjectField(host, tf);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          token = nullptr;
        }
        token_local = token != nullptr;
      }
      env->DeleteLocalRef(act_cls);
    }
  }
  if (!token) {
    int slot = stub_activity_index_from_instance(env, host);
    token = engine_stub_token_for_index(env, slot);
    token_local = token != nullptr;
  }
  if (!token) {
    env->DeleteLocalRef(app_thread);
    env->DeleteLocalRef(at_cls);
    return false;
  }

  jclass ri_cls = framework_find_class(env, "android/app/ResultInfo");
  jmethodID ri_ctor = framework_get_method(
      env, "android/app/ResultInfo", "<init>",
      "(Ljava/lang/String;IILandroid/content/Intent;)V", false);
  jclass list_cls = framework_find_class(env, "java/util/ArrayList");
  jmethodID list_ctor = framework_get_method(
      env, "java/util/ArrayList", "<init>", "()V", false);
  jmethodID list_add = framework_get_method(
      env, "java/util/ArrayList", "add", "(Ljava/lang/Object;)Z", false);
  if (!ri_cls || !ri_ctor || !list_cls || !list_ctor || !list_add) {
    if (token_local)
      env->DeleteLocalRef(token);
    env->DeleteLocalRef(app_thread);
    env->DeleteLocalRef(at_cls);
    return false;
  }

  jobject result_info =
      env->NewObject(ri_cls, ri_ctor, static_cast<jstring>(nullptr),
                     static_cast<jint>(request_code),
                     static_cast<jint>(result_code), data);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    result_info = nullptr;
  }
  jobject list = list_cls ? env->NewObject(list_cls, list_ctor) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    list = nullptr;
  }
  bool list_ok = false;
  if (result_info && list) {
    jboolean added = env->CallBooleanMethod(list, list_add, result_info);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      added = JNI_FALSE;
    }
    list_ok = added != JNI_FALSE;
  }
  if (!list_ok) {
    if (list)
      env->DeleteLocalRef(list);
    if (result_info)
      env->DeleteLocalRef(result_info);
    if (token_local)
      env->DeleteLocalRef(token);
    env->DeleteLocalRef(app_thread);
    env->DeleteLocalRef(at_cls);
    return false;
  }

  jclass ari_cls =
      framework_find_class(env, "android/app/servertransaction/ActivityResultItem");
  if (!ari_cls) {
    ari_cls = env->FindClass(
        "android/app/servertransaction/ActivityResultItem");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      ari_cls = nullptr;
    }
  }
  jobject item = nullptr;
  if (ari_cls) {
    const char* obtain_sigs[] = {
        "(Ljava/util/List;)Landroid/app/servertransaction/ActivityResultItem;"};
    jmethodID obtain = find_method_try(env, ari_cls, "obtain", obtain_sigs, 1,
                                       true);
    if (obtain) {
      item = env->CallStaticObjectMethod(ari_cls, obtain, list);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        item = nullptr;
      }
    }
    if (!item) {
      const char* ctor_sigs[] = {"(Ljava/util/List;)V",
                                 "(Landroid/os/IBinder;Ljava/util/List;)V",
                                 "(Landroid/os/IBinder;Ljava/util/List;Z)V",
                                 "(Ljava/util/List;Z)V"};
      jmethodID ctor =
          find_method_try(env, ari_cls, "<init>", ctor_sigs, 1, false);
      if (ctor) {
        item = env->NewObject(ari_cls, ctor, list);
      } else {
        jmethodID with_token = find_method_try(
            env, ari_cls, "<init>", ctor_sigs + 1, 1, false);
        if (with_token)
          item = env->NewObject(ari_cls, with_token, token, list);
        else {
          jmethodID with_token_flag = find_method_try(
              env, ari_cls, "<init>", ctor_sigs + 2, 1, false);
          if (with_token_flag)
            item = env->NewObject(ari_cls, with_token_flag, token, list,
                                  JNI_FALSE);
          else {
            jmethodID with_flag = find_method_try(env, ari_cls, "<init>",
                                                  ctor_sigs + 3, 1, false);
            if (with_flag)
              item = env->NewObject(ari_cls, with_flag, list, JNI_FALSE);
          }
        }
      }
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        item = nullptr;
      }
    }
  }

  jobject tx = nullptr;
  if (item) {
    jclass ct_cls = framework_find_class(
        env, "android/app/servertransaction/ClientTransaction");
    if (!ct_cls) {
      ct_cls = env->FindClass(
          "android/app/servertransaction/ClientTransaction");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        ct_cls = nullptr;
      }
    }
    if (ct_cls) {
      jmethodID obtain = st->tx_obtain;
      if (!obtain)
        obtain = framework_get_method(
            env, "android/app/servertransaction/ClientTransaction", "obtain",
            "(Landroid/app/IApplicationThread;Landroid/os/IBinder;)"
            "Landroid/app/servertransaction/ClientTransaction;",
            true);
      if (obtain) {
        tx = env->CallStaticObjectMethod(ct_cls, obtain, app_thread, token);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          tx = nullptr;
        }
      }
      if (!tx) {
        jmethodID ct_ctor = env->GetMethodID(
            ct_cls, "<init>", "(Landroid/app/IApplicationThread;)V");
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          ct_ctor = nullptr;
        }
        if (ct_ctor) {
          tx = env->NewObject(ct_cls, ct_ctor, app_thread);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            tx = nullptr;
          }
        }
        if (tx) {
          jmethodID set_token = env->GetMethodID(
              ct_cls, "setActivityTokenIfNotSet", "(Landroid/os/IBinder;)V");
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            set_token = nullptr;
          }
          if (set_token) {
            env->CallVoidMethod(tx, set_token, token);
          } else {
            jfieldID tok_fid = framework_get_field(
                env, "android/app/servertransaction/ClientTransaction",
                "mActivityToken", "Landroid/os/IBinder;", false);
            if (tok_fid)
              env->SetObjectField(tx, tok_fid, token);
          }
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            env->DeleteLocalRef(tx);
            tx = nullptr;
          }
        }
      }
      if (tx) {
        jmethodID add_cb = nullptr;
        int api = android_get_device_api_level();
        if (api > 0x22) {
          jmethodID add_item = env->GetMethodID(
              ct_cls, "addTransactionItem",
              "(Landroid/app/servertransaction/ClientTransactionItem;)V");
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            add_item = nullptr;
          }
          if (add_item)
            add_cb = add_item;
        }
        if (!add_cb) {
          add_cb = st->tx_add_callback;
          if (!add_cb)
            add_cb = framework_get_method(
                env, "android/app/servertransaction/ClientTransaction",
                "addCallback",
                "(Landroid/app/servertransaction/ClientTransactionItem;)V",
                false);
        }
        if (!add_cb) {
          add_cb = env->GetMethodID(
              ct_cls, "addTransactionItem",
              "(Landroid/app/servertransaction/ClientTransactionItem;)V");
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            add_cb = nullptr;
          }
        }
        if (!add_cb) {
          env->DeleteLocalRef(tx);
          tx = nullptr;
        } else {
          env->CallVoidMethod(tx, add_cb, item);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            env->DeleteLocalRef(tx);
            tx = nullptr;
          }
        }
      }
      if (tx) {
        if (!schedule_client_transaction(env, tx, st, ct_cls)) {
          env->DeleteLocalRef(tx);
          tx = nullptr;
        }
      }
      env->DeleteLocalRef(ct_cls);
    }
  }
  bool ok = tx != nullptr;
  if (tx)
    env->DeleteLocalRef(tx);
  if (ari_cls)
    env->DeleteLocalRef(ari_cls);
  if (item)
    env->DeleteLocalRef(item);
  env->DeleteLocalRef(list);
  env->DeleteLocalRef(result_info);
  env->DeleteLocalRef(list_cls);
  env->DeleteLocalRef(ri_cls);
  if (token_local)
    env->DeleteLocalRef(token);
  env->DeleteLocalRef(app_thread);
  env->DeleteLocalRef(at_cls);
  return ok;
}

}  // namespace

namespace {
struct PendingResultDelivery {
  bool used;
  unsigned long long id;
  int request_code;
  int result_code;
  unsigned long long order;
  jobject host;
  jobject data;
  char* data_key;
};
PendingResultDelivery* g_pending_results = nullptr;
int g_pending_capacity = 0;
unsigned long long g_pending_result_sequence = 0;
pthread_mutex_t g_pending_result_mutex = PTHREAD_MUTEX_INITIALIZER;

bool pending_results_reserve_locked(int needed) {
  if (needed <= g_pending_capacity)
    return true;
  int capacity = g_pending_capacity > 0 ? g_pending_capacity : 8;
  while (capacity < needed) {
    if (capacity > 0x3fffffff)
      return false;
    capacity *= 2;
  }
  PendingResultDelivery* grown = static_cast<PendingResultDelivery*>(
      realloc(g_pending_results,
              sizeof(PendingResultDelivery) * static_cast<size_t>(capacity)));
  if (!grown)
    return false;
  memset(grown + g_pending_capacity, 0,
         sizeof(PendingResultDelivery) *
             static_cast<size_t>(capacity - g_pending_capacity));
  g_pending_results = grown;
  g_pending_capacity = capacity;
  return true;
}

void pending_entry_clear(JNIEnv* env, PendingResultDelivery& entry) {
  if (entry.data_key) {
    free(entry.data_key);
    entry.data_key = nullptr;
  }
  if (env) {
    if (entry.host)
      env->DeleteGlobalRef(entry.host);
    if (entry.data)
      env->DeleteGlobalRef(entry.data);
  }
  memset(&entry, 0, sizeof(entry));
}

std::string pending_jstring_value(JNIEnv* env, jstring value) {
  if (!env || !value)
    return {};
  char buf[16384] = {};
  if (!jni_copy_string(env, value, buf, sizeof(buf)))
    return {};
  return std::string(buf);
}

// Recoverable content key for a pending result payload.  Android result data
// is an Intent; its URI form includes extras and survives parceling into a
// freshly constructed Intent object, so matching by this key does not depend
// on JNI object identity.  Strings and other objects fall back to their text
// form, which also keeps the pending table testable without a real Android
// runtime.
std::string pending_result_data_key(JNIEnv* env, jobject data) {
  if (!env || !data)
    return {};
  bool inspected = false;
  bool any_method_found = false;
  jclass intent_cls = env->FindClass("android/content/Intent");
  if (intent_cls) {
    inspected = true;
    bool is_intent = env->IsInstanceOf(data, intent_cls) == JNI_TRUE;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      is_intent = false;
    }
    if (is_intent) {
      jmethodID to_uri =
          env->GetMethodID(intent_cls, "toUri", "(I)Ljava/lang/String;");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        to_uri = nullptr;
      }
      if (to_uri)
        any_method_found = true;
      if (to_uri) {
        jstring uri = static_cast<jstring>(
            env->CallObjectMethod(data, to_uri, jint(1)));
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          uri = nullptr;
        }
        if (uri) {
          std::string key = pending_jstring_value(env, uri);
          env->DeleteLocalRef(uri);
          if (!key.empty()) {
            env->DeleteLocalRef(intent_cls);
            return std::string("I:") + key;
          }
        }
      }
      jmethodID to_string = env->GetMethodID(
          intent_cls, "toString", "()Ljava/lang/String;");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        to_string = nullptr;
      }
      if (to_string)
        any_method_found = true;
      if (to_string) {
        jstring text = static_cast<jstring>(
            env->CallObjectMethod(data, to_string));
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          text = nullptr;
        }
        if (text) {
          std::string key = pending_jstring_value(env, text);
          env->DeleteLocalRef(text);
          if (!key.empty()) {
            env->DeleteLocalRef(intent_cls);
            return std::string("I:") + key;
          }
        }
      }
    }
    env->DeleteLocalRef(intent_cls);
  } else if (env->ExceptionCheck()) {
    env->ExceptionClear();
  }
  jclass str_cls = env->FindClass("java/lang/String");
  if (str_cls) {
    inspected = true;
    bool is_string = env->IsInstanceOf(data, str_cls) == JNI_TRUE;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      is_string = false;
    }
    env->DeleteLocalRef(str_cls);
    if (is_string) {
      std::string key =
          pending_jstring_value(env, static_cast<jstring>(data));
      if (!key.empty())
        return std::string("S:") + key;
    }
  } else if (env->ExceptionCheck()) {
    env->ExceptionClear();
  }
  jclass cls = env->GetObjectClass(data);
  if (cls) {
    inspected = true;
    jmethodID to_string =
        env->GetMethodID(cls, "toString", "()Ljava/lang/String;");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      to_string = nullptr;
    }
    if (to_string)
      any_method_found = true;
    if (to_string) {
      jstring text = static_cast<jstring>(
          env->CallObjectMethod(data, to_string));
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        text = nullptr;
      }
      if (text) {
        std::string key = pending_jstring_value(env, text);
        env->DeleteLocalRef(text);
        if (!key.empty()) {
          env->DeleteLocalRef(cls);
          return std::string("T:") + key;
        }
      }
    }
    env->DeleteLocalRef(cls);
  } else if (env->ExceptionCheck()) {
    env->ExceptionClear();
  }
  if (!inspected || !any_method_found) {
    // Minimal JNI environments without class lookup: treat the payload as a
    // string token.
    char buf[16384] = {};
    if (jni_copy_string(env, static_cast<jstring>(data), buf, sizeof(buf)) &&
        buf[0])
      return std::string("S:") + buf;
  }
  return {};
}

// Append a pending result transaction.  Every call owns an independent
// record with a unique id (even for the same host/requestCode/resultCode) so
// duplicate or out-of-order completions are delivered one by one instead of
// overwriting an earlier result, and a stale cleanup cannot remove a newer
// record that reused the same array slot.
int pending_result_store_slot(JNIEnv* env, jobject host, int request_code,
                              int result_code, jobject data) {
  if (!env || !host)
    return -1;
  std::string key = pending_result_data_key(env, data);
  char* key_copy = nullptr;
  if (!key.empty()) {
    key_copy = strdup(key.c_str());
    if (!key_copy)
      return -1;
  }
  pthread_mutex_lock(&g_pending_result_mutex);
  int slot = -1;
  for (int i = 0; i < g_pending_capacity; ++i) {
    if (!g_pending_results[i].used) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    int cap = g_pending_capacity;
    if (!pending_results_reserve_locked(cap + 1)) {
      pthread_mutex_unlock(&g_pending_result_mutex);
      free(key_copy);
      return -1;
    }
    slot = cap;
  }
  jobject host_global = env->NewGlobalRef(host);
  if (!host_global) {
    pthread_mutex_unlock(&g_pending_result_mutex);
    free(key_copy);
    return -1;
  }
  jobject data_global = nullptr;
  if (data) {
    data_global = env->NewGlobalRef(data);
    if (!data_global) {
      env->DeleteGlobalRef(host_global);
      pthread_mutex_unlock(&g_pending_result_mutex);
      free(key_copy);
      return -1;
    }
  }
  PendingResultDelivery& entry = g_pending_results[slot];
  if (entry.used)
    pending_entry_clear(env, entry);
  entry.used = true;
  entry.id = ++g_pending_result_sequence;
  entry.request_code = request_code;
  entry.result_code = result_code;
  entry.order = entry.id;
  entry.host = host_global;
  entry.data = data_global;
  entry.data_key = key_copy;
  unsigned long long return_id = entry.id;
  pthread_mutex_unlock(&g_pending_result_mutex);
  return static_cast<int>(return_id & 0x7fffffff);
}

bool pending_result_store(JNIEnv* env, jobject host, int request_code,
                          int result_code, jobject data) {
  return pending_result_store_slot(env, host, request_code, result_code,
                                   data) >= 0;
}

// Clear one exact record created by pending_result_store; matching by record
// id (generation) makes a delayed cleanup harmless after slot reuse.
void pending_result_remove_slot(JNIEnv* env, int slot) {
  if (!env || slot < 0)
    return;
  unsigned long long expected = static_cast<unsigned long long>(slot);
  pthread_mutex_lock(&g_pending_result_mutex);
  for (int i = 0; i < g_pending_capacity; ++i) {
    PendingResultDelivery& entry = g_pending_results[i];
    if (entry.used && (entry.id & 0x7fffffff) == expected) {
      pending_entry_clear(env, entry);
      break;
    }
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
}

// Request-code based cleanup (used when no store token is available): drop
// the oldest still-pending record for that request code.
void pending_result_remove(JNIEnv* env, int request_code) {
  if (!env)
    return;
  pthread_mutex_lock(&g_pending_result_mutex);
  int slot = -1;
  for (int i = 0; i < g_pending_capacity; ++i) {
    PendingResultDelivery& entry = g_pending_results[i];
    if (!entry.used || entry.request_code != request_code)
      continue;
    if (slot < 0 ||
        entry.order < g_pending_results[slot].order)
      slot = i;
  }
  if (slot >= 0)
    pending_entry_clear(env, g_pending_results[slot]);
  pthread_mutex_unlock(&g_pending_result_mutex);
}
}  // namespace

// Called when the framework transaction reaches StubActivity.onActivityResult
// again with the same requestCode: deliver the pending result to the virtual
// page that issued the request.
bool target_host_deliver_pending_result(JNIEnv* env, int request_code,
                                        int result_code, jobject data) {
  if (!env)
    return false;
  std::string incoming_key = pending_result_data_key(env, data);
  jobject host = nullptr;
  jobject stored_data = nullptr;
  int stored_result = result_code;
  pthread_mutex_lock(&g_pending_result_mutex);
  int key_slot = -1;
  int identity_slot = -1;
  int fallback_slot = -1;
  for (int i = 0; i < g_pending_capacity; ++i) {
    PendingResultDelivery& entry = g_pending_results[i];
    if (!entry.used || entry.request_code != request_code ||
        entry.result_code != result_code)
      continue;
    if (!incoming_key.empty() && entry.data_key &&
        incoming_key == entry.data_key &&
        (key_slot < 0 || entry.order < g_pending_results[key_slot].order))
      key_slot = i;
    if (data && entry.data) {
      bool same_data = env->IsSameObject(data, entry.data) == JNI_TRUE;
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        same_data = false;
      }
      if (same_data && (identity_slot < 0 ||
                        entry.order < g_pending_results[identity_slot].order))
        identity_slot = i;
    }
    if (fallback_slot < 0 ||
        entry.order < g_pending_results[fallback_slot].order)
      fallback_slot = i;
  }
  int slot = key_slot >= 0 ? key_slot
                           : (identity_slot >= 0 ? identity_slot
                                                 : fallback_slot);
  if (slot >= 0) {
    PendingResultDelivery& entry = g_pending_results[slot];
    host = entry.host ? env->NewLocalRef(entry.host) : nullptr;
    stored_data = entry.data ? env->NewLocalRef(entry.data) : nullptr;
    stored_result = entry.result_code;
    pending_entry_clear(env, entry);
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
  if (!host)
    return false;
  HostState* st = host_state_for(env, host);
  bool delivered = false;
  if (st) {
    jobject recipient = nullptr;
    for (int i = st->prev_count - 1; i >= 0; --i) {
      if (st->prev_request_code[i] == request_code && st->prev_activity[i]) {
        recipient = st->prev_activity[i];
        break;
      }
    }
    if (!recipient)
      recipient = st->activity;
    if (recipient)
      delivered = invoke_activity_int_method(
          env, recipient, "onActivityResult", "(IILandroid/content/Intent;)V",
          request_code, stored_result, data ? data : stored_data);
  }
  if (stored_data)
    env->DeleteLocalRef(stored_data);
  env->DeleteLocalRef(host);
  return delivered;
}

bool target_host_on_activity_result(JNIEnv* env, jobject host, int request_code,
                                    int result_code, jobject data) {
  HostState* st = host_state_for(env, host);
  if (!env || !st)
    return false;
  int stored_slot =
      pending_result_store_slot(env, host, request_code, result_code, data);
  if (stored_slot < 0)
    return false;
  bool scheduled = schedule_activity_result_transaction(
      env, host, st, request_code, result_code, data);
  if (!scheduled) {
    pending_result_remove_slot(env, stored_slot);
    return false;
  }
  return true;
}

bool target_host_deliver_pending_result_for(JNIEnv* env, jobject host,
                                               int request_code,
                                               int result_code, jobject data) {
  if (!env)
    return false;
  std::string incoming_key = pending_result_data_key(env, data);
  jobject chosen_host = nullptr;
  jobject stored_data = nullptr;
  int stored_result = result_code;
  pthread_mutex_lock(&g_pending_result_mutex);
  int key_slot = -1;
  int fallback_slot = -1;
  for (int i = 0; i < g_pending_capacity; ++i) {
    PendingResultDelivery& entry = g_pending_results[i];
    if (!entry.used || entry.request_code != request_code ||
        entry.result_code != result_code)
      continue;
    if (host) {
      bool same_host = false;
      if (entry.host) {
        same_host = env->IsSameObject(host, entry.host) == JNI_TRUE;
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          same_host = false;
        }
      }
      if (!same_host)
        continue;
    }
    if (!incoming_key.empty() && entry.data_key &&
        incoming_key == entry.data_key &&
        (key_slot < 0 || entry.order < g_pending_results[key_slot].order))
      key_slot = i;
    if (fallback_slot < 0 ||
        entry.order < g_pending_results[fallback_slot].order)
      fallback_slot = i;
  }
  int slot = key_slot >= 0 ? key_slot : fallback_slot;
  if (slot >= 0) {
    PendingResultDelivery& entry = g_pending_results[slot];
    chosen_host = entry.host ? env->NewLocalRef(entry.host) : nullptr;
    stored_data = entry.data ? env->NewLocalRef(entry.data) : nullptr;
    stored_result = entry.result_code;
    pending_entry_clear(env, entry);
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
  if (!chosen_host)
    return false;
  HostState* st = host_state_for(env, chosen_host);
  bool delivered = false;
  if (st) {
    jobject recipient = nullptr;
    for (int i = st->prev_count - 1; i >= 0; --i) {
      if (st->prev_request_code[i] == request_code && st->prev_activity[i]) {
        recipient = st->prev_activity[i];
        break;
      }
    }
    if (!recipient)
      recipient = st->activity;
    if (recipient)
      delivered = invoke_activity_int_method(
          env, recipient, "onActivityResult", "(IILandroid/content/Intent;)V",
          request_code, stored_result, data ? data : stored_data);
  }
  if (stored_data)
    env->DeleteLocalRef(stored_data);
  env->DeleteLocalRef(chosen_host);
  return delivered;
}

// Release pending result entries owned by a destroyed host.
void target_host_clear_pending_results(JNIEnv* env, jobject host) {
  if (!env)
    return;
  pthread_mutex_lock(&g_pending_result_mutex);
  for (int i = 0; i < g_pending_capacity; ++i) {
    PendingResultDelivery& entry = g_pending_results[i];
    if (!entry.used)
      continue;
    bool match = (host == nullptr);
    if (!match && entry.host) {
      match = env->IsSameObject(host, entry.host) == JNI_TRUE;
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        match = false;
      }
    }
    if (match)
      pending_entry_clear(env, entry);
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
}

bool target_host_on_permission_result(JNIEnv* env, jobject host,
                                      int request_code, jobject permissions,
                                      jobject grants) {
  HostState* st = host_state_for(env, host);
  if (!env || !st || !st->activity)
    return false;
  jclass cls = env->GetObjectClass(st->activity);
  if (!cls)
    return false;
  bool ok = false;
  jmethodID mid = env->GetMethodID(cls, "onRequestPermissionsResult",
                                   "(I[Ljava/lang/String;[I)V");
  if (mid) {
    env->CallVoidMethod(st->activity, mid, jint(request_code), permissions,
                        grants);
    if (env->ExceptionCheck()) {
      clear_exception(env, "onRequestPermissionsResult");
    } else {
      ok = true;
    }
  } else {
    clear_exception(env, "onRequestPermissionsResult lookup");
  }
  env->DeleteLocalRef(cls);
  return ok;
}

jobject target_host_on_touch(JNIEnv* env, jobject host, jobject event) {
  HostState* st = host_state_for(env, host);
  if (!env || !st || !st->activity || !event)
    return nullptr;
  jclass cls = env->GetObjectClass(st->activity);
  if (!cls)
    return nullptr;
  jmethodID mid =
      env->GetMethodID(cls, "dispatchTouchEvent", "(Landroid/view/MotionEvent;)Z");
  jobject result = nullptr;
  if (mid) {
    jboolean handled = env->CallBooleanMethod(st->activity, mid, event);
    if (env->ExceptionCheck()) {
      clear_exception(env, "dispatchTouchEvent");
    } else if (handled) {
      result = box_bool(env, JNI_TRUE);
    }
  } else {
    clear_exception(env, "dispatchTouchEvent lookup");
  }
  env->DeleteLocalRef(cls);
  return result;
}

jobject target_host_on_back(JNIEnv* env, jobject host) {
  HostState* st = host_state_for(env, host);
  if (!env || !st || !st->activity)
    return nullptr;
  jclass cls = env->GetObjectClass(st->activity);
  if (!cls)
    return nullptr;
  jmethodID mid = env->GetMethodID(cls, "onBackPressed", "()V");
  jobject result = nullptr;
  if (mid) {
    env->CallVoidMethod(st->activity, mid);
    if (env->ExceptionCheck()) {
      clear_exception(env, "onBackPressed");
    } else {
      result = box_bool(env, JNI_TRUE);
    }
  } else {
    clear_exception(env, "onBackPressed lookup");
  }
  env->DeleteLocalRef(cls);
  return result;
}

jclass target_load_helper_class(JNIEnv* env, jobject host,
                                const char* dotted_name) {
  return helper_load_class(env, host, dotted_name);
}

// Deliver a broadcast routed through StubReceiverRcvN/SvcN to the target
// receiver class inside the stub receiver process.  The target LoadedApk is
// built from TARGET_PACKAGE/TARGET_APK so the receiver runs against the
// target package resources, class loader and Application like the original
// Sanbuff receiver process.
bool target_host_dispatch_receiver(JNIEnv* env, jobject host_context,
                                   jstring receiver_name, jobject original_intent,
                                   jobject envelope) {
  if (!env || !host_context || !receiver_name || !envelope)
    return false;
  patch_hidden_api_checks();
  engine_exempt_hidden_api(env);
  char cls[256] = {};
  jni_copy_string(env, receiver_name, cls, sizeof(cls));
  if (!cls[0])
    return false;
  char pkg[256] = {};
  char apk[1024] = {};
  char native_dir[512] = {};
  char app_class[256] = {};
  intent_get_string_extra(env, envelope, "TARGET_PACKAGE", pkg, sizeof(pkg));
  intent_get_string_extra(env, envelope, "TARGET_APK", apk, sizeof(apk));
  intent_get_string_extra(env, envelope, "TARGET_NATIVE_DIR", native_dir,
                          sizeof(native_dir));
  intent_get_string_extra(env, envelope, "TARGET_APP_CLASS", app_class,
                          sizeof(app_class));
  if (!pkg[0] || !apk[0]) {
    host_log("receiver: missing target package/apk");
    return false;
  }
  if (cls[0] == '.' && pkg[0]) {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", pkg, cls);
    snprintf(cls, sizeof(cls), "%s", expanded);
  }
  if (access(apk, R_OK) != 0) {
    host_log("receiver: apk missing %s", apk);
    return false;
  }
  // Keep the native engine target state in sync with the envelope.
  const bool state_ok = engine_configure_target(
      pkg, apk, native_dir[0] ? native_dir : g_target_lib, app_class,
      g_data_dir, g_host_package, g_host_data_dir, g_target_profile);
  (void)state_ok;

  jclass context_cls = env->FindClass("android/content/Context");
  jclass pm_cls = env->FindClass("android/content/pm/PackageManager");
  jclass pkg_cls = env->FindClass("android/content/pm/PackageInfo");
  jclass at_cls = env->FindClass("android/app/ActivityThread");
  if (!context_cls || !pm_cls || !pkg_cls || !at_cls) {
    clear_exception(env, "receiver classes");
    return false;
  }
  jobject pm = call_obj(env, host_context, context_cls, "getPackageManager",
                        "()Landroid/content/pm/PackageManager;");
  jobject archive = nullptr;
  jobject archive_app = nullptr;
  jobjectArray providers = nullptr;
  if (pm) {
    jmethodID get_archive = env->GetMethodID(
        pm_cls, "getPackageArchiveInfo",
        "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;");
    if (get_archive) {
      jstring jpath = static_cast<jstring>(new_jstring(env, apk));
      // GET_ACTIVITIES|GET_PROVIDERS|GET_RECEIVERS|GET_SERVICES|GET_META_DATA
      archive = env->CallObjectMethod(pm, get_archive, jpath, jint(0x137 | 0x400));
      if (env->ExceptionCheck()) {
        clear_exception(env, "getPackageArchiveInfo");
        archive = nullptr;
      }
      if (jpath)
        env->DeleteLocalRef(jpath);
    } else {
      clear_exception(env, "getPackageArchiveInfo lookup");
    }
  }
  if (archive) {
    archive_app = get_obj_field(env, archive, pkg_cls, "applicationInfo",
                                "Landroid/content/pm/ApplicationInfo;");
    providers = static_cast<jobjectArray>(
        get_obj_field(env, archive, pkg_cls, "providers",
                      "[Landroid/content/pm/ProviderInfo;"));
  }
  if (!app_class[0] && archive_app) {
    jclass acls = env->GetObjectClass(archive_app);
    if (acls) {
      read_string_field(env, archive_app, acls, "className", app_class,
                        sizeof(app_class));
      env->DeleteLocalRef(acls);
    }
  }
  if (!app_class[0])
    snprintf(app_class, sizeof(app_class), "%s",
             g_app_class[0] ? g_app_class : "android.app.Application");

  jobject app_info = make_application_info(env, host_context, archive_app,
                                           pkg, apk, native_dir, app_class);
  if (!app_info) {
    host_log("receiver: ApplicationInfo failed");
    return false;
  }
  jmethodID current = framework_get_method(
      env, "android/app/ActivityThread", "currentActivityThread",
      "()Landroid/app/ActivityThread;", true);
  if (!current) {
    clear_exception(env, "currentActivityThread lookup");
    return false;
  }
  jobject at = env->CallStaticObjectMethod(at_cls, current);
  if (env->ExceptionCheck()) {
    clear_exception(env, "currentActivityThread");
    return false;
  }
  jobject compat = nullptr;
  {
    jclass compat_cls =
        env->FindClass("android/content/res/CompatibilityInfo");
    if (compat_cls) {
      jfieldID def = env->GetStaticFieldID(
          compat_cls, "DEFAULT_COMPATIBILITY_INFO",
          "Landroid/content/res/CompatibilityInfo;");
      if (def) {
        compat = env->GetStaticObjectField(compat_cls, def);
        if (env->ExceptionCheck()) {
          clear_exception(env, "DEFAULT_COMPATIBILITY_INFO");
          compat = nullptr;
        }
      }
      env->DeleteLocalRef(compat_cls);
    }
  }
  jobject loaded_apk = nullptr;
  jmethodID get_pkg = env->GetMethodID(
      at_cls, "getPackageInfoNoCheck",
      "(Landroid/content/pm/ApplicationInfo;Landroid/content/res/CompatibilityInfo;)Landroid/app/LoadedApk;");
  if (get_pkg && at)
    loaded_apk = env->CallObjectMethod(at, get_pkg, app_info, compat);
  if (env->ExceptionCheck()) {
    clear_exception(env, "getPackageInfoNoCheck");
    loaded_apk = nullptr;
  }
  if (!loaded_apk) {
    host_log("receiver: getPackageInfoNoCheck failed");
    return false;
  }
  jclass loaded_cls = env->GetObjectClass(loaded_apk);
  jobject loader = call_obj(env, loaded_apk, loaded_cls, "getClassLoader",
                            "()Ljava/lang/ClassLoader;");
  jobject resources = call_obj(env, loaded_apk, loaded_cls, "getResources",
                               "()Landroid/content/res/Resources;");
  if (!loader || !resources) {
    host_log("receiver: loader/resources missing");
    return false;
  }
  jobject target_ctx = create_target_context(env, host_context, resources,
                                             loader, app_info, pkg);
  if (!target_ctx) {
    host_log("receiver: TargetContext failed");
    return false;
  }
  // Reuse the target Application created by a previous delivery in this
  // process, otherwise create it exactly like the activity host.
  jobject target_app = get_obj_field(env, loaded_apk, loaded_cls, "mApplication",
                                     "Landroid/app/Application;");
  if (!target_app) {
    jobject app_clazz = class_for_name(env, app_class, loader);
    if (app_clazz)
      target_app = new_instance(env, app_clazz);
    if (target_app) {
      jclass cw_cls = env->FindClass("android/content/ContextWrapper");
      if (cw_cls) {
        jvalue a[1];
        a[0].l = target_ctx;
        call_void(env, target_app, cw_cls, "attachBaseContext",
                  "(Landroid/content/Context;)V", a);
        env->DeleteLocalRef(cw_cls);
      }
      set_obj_field(env, loaded_apk, loaded_cls, "mApplication",
                    "Landroid/app/Application;", target_app);
      jclass tc_cls = env->GetObjectClass(target_ctx);
      if (tc_cls) {
        set_obj_field(env, target_ctx, tc_cls, "mApp",
                      "Landroid/app/Application;", target_app);
        env->DeleteLocalRef(tc_cls);
      }
      // Align ActivityThread.currentApplication() and process identity with
      // the target package for the remainder of this process.
      jfieldID init_fid = framework_get_field(
          env, "android/app/ActivityThread", "mInitialApplication",
          "Landroid/app/Application;", false);
      if (env->ExceptionCheck())
        env->ExceptionClear();
      if (!init_fid) {
        init_fid = env->GetFieldID(at_cls, "mInitialApplication",
                                   "Landroid/app/Application;");
        if (env->ExceptionCheck())
          env->ExceptionClear();
      }
      if (init_fid) {
        env->SetObjectField(at, init_fid, target_app);
        if (env->ExceptionCheck())
          clear_exception(env, "mInitialApplication");
      }
      if (providers)
        install_target_providers(env, at_cls, at, target_ctx, providers,
                                 app_info, pkg);
      jclass app_base = env->FindClass("android/app/Application");
      if (app_base) {
        call_void(env, target_app, app_base, "onCreate", "()V");
        env->DeleteLocalRef(app_base);
      }
    }
  }
  if (!target_app) {
    host_log("receiver: target Application failed for %s", app_class);
    return false;
  }
  {
    jclass tc_cls = env->GetObjectClass(target_ctx);
    if (tc_cls) {
      set_obj_field(env, target_ctx, tc_cls, "mApp",
                    "Landroid/app/Application;", target_app);
      env->DeleteLocalRef(tc_cls);
    }
  }
  if (original_intent) {
    jclass intent_cls = env->FindClass("android/content/Intent");
    if (intent_cls) {
      jmethodID set_loader = env->GetMethodID(
          intent_cls, "setExtrasClassLoader", "(Ljava/lang/ClassLoader;)V");
      if (set_loader) {
        env->CallVoidMethod(original_intent, set_loader, loader);
        if (env->ExceptionCheck())
          clear_exception(env, "Intent.setExtrasClassLoader");
      }
      env->DeleteLocalRef(intent_cls);
    }
  }
  jobject receiver_clazz = class_for_name(env, cls, loader);
  if (!receiver_clazz) {
    host_log("receiver: class not found %s", cls);
    return false;
  }
  jobject receiver = new_instance(env, receiver_clazz);
  if (!receiver) {
    host_log("receiver: instantiate failed %s", cls);
    return false;
  }
  jclass br_cls = env->FindClass("android/content/BroadcastReceiver");
  jmethodID on_receive =
      br_cls ? env->GetMethodID(br_cls, "onReceive",
                                "(Landroid/content/Context;Landroid/content/Intent;)V")
             : nullptr;
  bool ok = false;
  if (on_receive && target_ctx && original_intent) {
    env->CallVoidMethod(receiver, on_receive, target_ctx, original_intent);
    if (env->ExceptionCheck()) {
      clear_exception(env, "onReceive");
    } else {
      ok = true;
    }
  } else {
    clear_exception(env, "onReceive lookup");
  }
  host_log("receiver: %s delivered=%d", cls, ok ? 1 : 0);
  return ok;
}

}  // namespace desk
