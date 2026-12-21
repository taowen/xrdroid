// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from XRDroid unity_pause_bridge.
#include "unity_pause_bridge.h"

#include <android/log.h>
#include <dlfcn.h>
#include <atomic>
#include <cstring>
#include <mutex>

namespace venture::quest_layer {
namespace {

constexpr char tag[] = "VentureQuestLayer";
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

bool unityJavaPauseOnStack(JNIEnv* env) {
    if (env->ExceptionCheck() || env->PushLocalFrame(12) < 0) return false;
    const bool found = [&] {
        const auto threadClass = env->FindClass("java/lang/Thread");
        if (!threadClass) return false;
        const auto elementClass = env->FindClass("java/lang/StackTraceElement");
        if (!elementClass) return false;
        const auto currentThread = env->GetStaticMethodID(threadClass, "currentThread", "()Ljava/lang/Thread;");
        if (!currentThread) return false;
        const auto stackTrace = env->GetMethodID(threadClass, "getStackTrace", "()[Ljava/lang/StackTraceElement;");
        if (!stackTrace) return false;
        const auto className = env->GetMethodID(elementClass, "getClassName", "()Ljava/lang/String;");
        if (!className) return false;
        const auto methodName = env->GetMethodID(elementClass, "getMethodName", "()Ljava/lang/String;");
        if (!methodName) return false;

        const auto thread = env->CallStaticObjectMethod(threadClass, currentThread);
        if (env->ExceptionCheck() || !thread) return false;
        const auto stack = static_cast<jobjectArray>(env->CallObjectMethod(thread, stackTrace));
        if (env->ExceptionCheck() || !stack) return false;
        const auto count = env->GetArrayLength(stack);
        for (jsize index = 0; index < count; ++index) {
            const auto frame = env->GetObjectArrayElement(stack, index);
            if (env->ExceptionCheck() || !frame) return false;
            const auto method = static_cast<jstring>(env->CallObjectMethod(frame, methodName));
            if (env->ExceptionCheck()) return false;
            if (equals(env, method, "nativePause")) {
                const auto owner = static_cast<jstring>(env->CallObjectMethod(frame, className));
                if (env->ExceptionCheck()) return false;
                const bool unity =
                    equals(env, owner, "com.unity3d.player.UnityPlayerForActivityOrService") ||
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

jint detachCurrentThread(JavaVM* vm) {
    Dl_info caller{};
    const auto address = __builtin_extract_return_addr(__builtin_return_address(0));
    if (dladdr(address, &caller) && caller.dli_fname) {
        const auto slash = std::strrchr(caller.dli_fname, '/');
        JNIEnv* env = nullptr;
        if (std::strcmp(slash ? slash + 1 : caller.dli_fname, "libOculusXRPlugin.so") == 0 &&
            original->GetEnv(vm, reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK &&
            unityJavaPauseOnStack(env)) {
            // The plugin can retain ownership from a native attach even after Unity enters Java.
            // Detaching with managed frames is invalid and ART aborts the guest.
            static std::atomic_flag logged{};
            if (!logged.test_and_set()) {
                __android_log_print(ANDROID_LOG_INFO, tag, "Kept Unity pause thread attached");
            }
            return JNI_ERR;
        }
    }
    return original->DetachCurrentThread(vm);
}

}  // namespace

void installUnityPauseBridge(JavaVM* vm) {
    std::call_once(installed, [vm] {
        Dl_info self{};
        if (!dladdr(reinterpret_cast<const void*>(detachCurrentThread), &self) || !self.dli_fname ||
            !dlopen(self.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE)) {
            __android_log_print(ANDROID_LOG_WARN, tag, "Could not retain Unity pause bridge");
            return;
        }
        // The JavaVM holds this callback for the lifetime of the isolated XR guest process.
        original = vm->functions;
        bridge = *original;
        bridge.DetachCurrentThread = detachCurrentThread;
        __atomic_store_n(&vm->functions, &bridge, __ATOMIC_RELEASE);
    });
}

}  // namespace venture::quest_layer
