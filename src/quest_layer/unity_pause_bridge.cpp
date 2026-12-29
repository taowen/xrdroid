// SPDX-License-Identifier: GPL-3.0-or-later
#include "quest_layer/unity_pause_bridge.h"

#include <android/log.h>
#include <dlfcn.h>

#include <atomic>
#include <cstring>
#include <mutex>

namespace venture::quest_layer {
namespace {
constexpr char kTag[] = "VentureQuestLayer";
std::once_flag installed;
JNIInvokeInterface bridge{};
const JNIInvokeInterface* original = nullptr;

bool equals(JNIEnv* env, jstring value, const char* expected) {
  if (!value) return false;
  const auto* chars = env->GetStringUTFChars(value, nullptr);
  if (!chars) return false;
  const bool match = std::strcmp(chars, expected) == 0;
  env->ReleaseStringUTFChars(value, chars);
  return match;
}

bool unity_java_pause_on_stack(JNIEnv* env) {
  if (env->ExceptionCheck() || env->PushLocalFrame(12) < 0) return false;
  const bool found = [&] {
    const auto thread_class = env->FindClass("java/lang/Thread");
    if (!thread_class) return false;
    const auto element_class = env->FindClass("java/lang/StackTraceElement");
    if (!element_class) return false;
    const auto current_thread = env->GetStaticMethodID(thread_class, "currentThread", "()Ljava/lang/Thread;");
    if (!current_thread) return false;
    const auto stack_trace = env->GetMethodID(thread_class, "getStackTrace", "()[Ljava/lang/StackTraceElement;");
    if (!stack_trace) return false;
    const auto class_name = env->GetMethodID(element_class, "getClassName", "()Ljava/lang/String;");
    if (!class_name) return false;
    const auto method_name = env->GetMethodID(element_class, "getMethodName", "()Ljava/lang/String;");
    if (!method_name) return false;

    const auto thread = env->CallStaticObjectMethod(thread_class, current_thread);
    if (env->ExceptionCheck() || !thread) return false;
    const auto stack = static_cast<jobjectArray>(env->CallObjectMethod(thread, stack_trace));
    if (env->ExceptionCheck() || !stack) return false;
    const auto count = env->GetArrayLength(stack);
    for (jsize index = 0; index < count; ++index) {
      const auto frame = env->GetObjectArrayElement(stack, index);
      if (env->ExceptionCheck() || !frame) return false;
      const auto method = static_cast<jstring>(env->CallObjectMethod(frame, method_name));
      if (env->ExceptionCheck()) return false;
      if (equals(env, method, "nativePause")) {
        const auto owner = static_cast<jstring>(env->CallObjectMethod(frame, class_name));
        if (env->ExceptionCheck()) return false;
        const bool unity = equals(env, owner, "com.unity3d.player.UnityPlayerForActivityOrService") ||
                           equals(env, owner, "com.unity3d.player.UnityPlayer");
        env->DeleteLocalRef(owner);
        if (unity) return true;
      }
      env->DeleteLocalRef(method);
      env->DeleteLocalRef(frame);
    }
    return false;
  }();
  if (env->ExceptionCheck()) env->ExceptionClear();
  env->PopLocalFrame(nullptr);
  return found;
}

jint detach_current_thread(JavaVM* vm) {
  Dl_info caller{};
  const auto address = __builtin_extract_return_addr(__builtin_return_address(0));
  if (dladdr(address, &caller) && caller.dli_fname) {
    const auto* slash = std::strrchr(caller.dli_fname, '/');
    JNIEnv* env = nullptr;
    if (std::strcmp(slash ? slash + 1 : caller.dli_fname, "libOculusXRPlugin.so") == 0 &&
        original->GetEnv(vm, reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK &&
        unity_java_pause_on_stack(env)) {
      // The plugin can retain ownership from a native attach even after Unity enters Java.
      // Detaching with managed frames is invalid and ART aborts the process.
      static std::atomic_flag logged{};
      if (!logged.test_and_set()) {
        __android_log_print(ANDROID_LOG_INFO, kTag, "Kept Unity pause thread attached");
      }
      return JNI_ERR;
    }
  }
  return original->DetachCurrentThread(vm);
}
}  // namespace

void install_unity_pause_bridge(JavaVM* vm) {
  std::call_once(installed, [vm] {
    Dl_info self{};
    if (!dladdr(reinterpret_cast<const void*>(detach_current_thread), &self) || !self.dli_fname ||
        !dlopen(self.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE)) {
      __android_log_print(ANDROID_LOG_WARN, kTag, "Could not retain Unity pause bridge");
      return;
    }
    // The JavaVM holds this callback for the lifetime of the game process.
    original = vm->functions;
    bridge = *original;
    bridge.DetachCurrentThread = detach_current_thread;
    __atomic_store_n(&vm->functions, &bridge, __ATOMIC_RELEASE);
  });
}
}  // namespace venture::quest_layer
