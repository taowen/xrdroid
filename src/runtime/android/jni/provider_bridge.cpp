// SPDX-License-Identifier: GPL-3.0-or-later
#include "../core/dispatcher.h"
#include "bridge.h"

namespace venture::private_app {
namespace {
std::string optional_string(JNIEnv* env, jobject object, jfieldID id) {
  auto value = static_cast<jstring>(env->GetObjectField(object, id));
  if (env->ExceptionCheck()) throw std::runtime_error("Unable to read provider string");
  if (!value) return {};
  auto result = text(env, value);
  env->DeleteLocalRef(value);
  return result;
}
}

extern "C" JNIEXPORT jintArray JNICALL XR_METHOD(registerProviders)(
    JNIEnv* env, jclass, jstring host, jobjectArray providers) {
  try {
    if (!providers) throw std::invalid_argument("Missing providers");
    auto type = env->FindClass("android/content/pm/ProviderInfo");
    if (!type) return nullptr;
    auto names = field(env, type, "authority", "Ljava/lang/String;");
    auto process = field(env, type, "processName", "Ljava/lang/String;");
    auto order = field(env, type, "initOrder", "I");
    auto enabled = field(env, type, "enabled", "Z");
    auto multi = field(env, type, "multiprocess", "Z");
    std::vector<ProviderRegistry::Declaration> declarations;
    const auto count = env->GetArrayLength(providers);
    declarations.reserve(count);
    for (jsize i = 0; i < count; ++i) {
      auto info = env->GetObjectArrayElement(providers, i);
      if (!info) throw std::invalid_argument("Missing provider declaration");
      declarations.push_back({optional_string(env, info, names), optional_string(env, info, process),
                              env->GetIntField(info, order), env->GetBooleanField(info, enabled) != JNI_FALSE,
                              env->GetBooleanField(info, multi) != JNI_FALSE});
      env->DeleteLocalRef(info);
    }
    const auto& startup = runtime().register_providers(text(env, host), std::move(declarations)).startup();
    const auto size = static_cast<jsize>(startup.size());
    auto result = env->NewIntArray(size);
    if (result && size) env->SetIntArrayRegion(result, 0, size, startup.data());
    return result;
  } catch (const std::exception& e) { fail(env, e); return nullptr; }
}

extern "C" JNIEXPORT jint JNICALL XR_METHOD(providerIndex)(
    JNIEnv* env, jclass, jstring authority, jboolean include_disabled) {
  try { return runtime().providers().find(text(env, authority), include_disabled); }
  catch (const std::exception& e) { fail(env, e); return -1; }
}

extern "C" JNIEXPORT jstring JNICALL XR_METHOD(providerAuthorities)(JNIEnv* env, jclass, jint index) {
  try { return android::java_string(env, runtime().providers().names(index)); }
  catch (const std::exception& e) { fail(env, e); return nullptr; }
}
}
