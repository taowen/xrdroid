#define XR_USE_PLATFORM_ANDROID
#include "quest_layer/android_window.h"
#include "quest_layer/records.h"
#include <mutex>

namespace venture::quest_layer {
namespace {
struct ThreadEnv {
  explicit ThreadEnv(JavaVM* vm) : vm(vm) {
    if (vm && vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED)
      attached = vm->AttachCurrentThread(&env, nullptr) == JNI_OK;
  }
  ~ThreadEnv() { if (attached) vm->DetachCurrentThread(); }
  JavaVM* vm;
  JNIEnv* env = nullptr;
  bool attached = false;
};

// Loader initialization can precede instance creation on another thread.
// Never keep a borrowed JNI handle or keep a destroyed window alive here.
struct LoaderWindow {
  std::mutex mutex;
  JavaVM* vm = nullptr;
  jweak activity = nullptr;
  ~LoaderWindow() {
    if (!activity) return;
    ThreadEnv thread(vm);
    if (thread.env) thread.env->DeleteWeakGlobalRef(activity);
  }
} loader;

jobject window_owner(JNIEnv* env, jobject context) {
  if (!context) return nullptr;
  jclass activity = env->FindClass("android/app/Activity");
  jclass wrapper = activity ? env->FindClass("android/content/ContextWrapper") : nullptr;
  jmethodID base = wrapper ? env->GetMethodID(wrapper, "getBaseContext", "()Landroid/content/Context;") : nullptr;
  if (!base) return nullptr;
  // An ordinary Activity ends at ContextImpl. A hosted Activity or Application
  // wraps the actual Android Activity through its guest ContextWrapper.
  jobject owner = nullptr;
  for (int i = 0; i < 8 && context && env->IsInstanceOf(context, wrapper); ++i) {
    if (env->IsInstanceOf(context, activity)) owner = context;
    jobject next = env->CallObjectMethod(context, base);
    if (env->ExceptionCheck() || env->IsSameObject(next, context)) break;
    context = next;
  }
  if (!owner || env->ExceptionCheck()) return nullptr;
  jmethodID destroyed = env->GetMethodID(activity, "isDestroyed", "()Z");
  if (!destroyed || env->CallBooleanMethod(owner, destroyed) || env->ExceptionCheck()) return nullptr;
  return owner;
}
}  // namespace

XrResult AndroidWindow::remember(JavaVM* vm, jobject context) {
  ThreadEnv thread(vm);
  auto* env = thread.env;
  if (!env || env->PushLocalFrame(16) < 0) return XR_ERROR_INITIALIZATION_FAILED;
  jobject owner = window_owner(env, context);
  jweak ref = owner ? env->NewWeakGlobalRef(owner) : nullptr;
  env->PopLocalFrame(nullptr);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return XR_ERROR_INITIALIZATION_FAILED;
  }
  std::lock_guard lock(loader.mutex);
  if (loader.activity) env->DeleteWeakGlobalRef(loader.activity);
  loader.vm = vm;
  loader.activity = ref;
  return XR_SUCCESS;
}

bool AndroidWindow::bind(XrInstanceCreateInfoAndroidKHR& info) {
  auto* vm = static_cast<JavaVM*>(info.applicationVM);
  if (!vm) {
    std::lock_guard lock(loader.mutex);
    vm = loader.vm;
  }
  ThreadEnv thread(vm);
  auto* env = thread.env;
  if (!env || env->PushLocalFrame(16) < 0) return false;
  jobject context = static_cast<jobject>(info.applicationActivity);
  if (!context) {
    std::lock_guard lock(loader.mutex);
    if (vm == loader.vm && loader.activity) context = env->NewLocalRef(loader.activity);
  }
  jobject owner = window_owner(env, context);
  if (owner) activity_ = env->NewGlobalRef(owner);
  env->PopLocalFrame(nullptr);
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (!activity_) return false;
  vm_ = vm;
  info.applicationVM = vm;
  info.applicationActivity = activity_;
  records::write("Bound Android window owner for XR instance");
  return true;
}

AndroidWindow::~AndroidWindow() {
  if (!activity_) return;
  ThreadEnv thread(vm_);
  if (thread.env) thread.env->DeleteGlobalRef(activity_);
}
}  // namespace venture::quest_layer
