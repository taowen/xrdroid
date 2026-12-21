// SPDX-License-Identifier: GPL-3.0-or-later
#include "bridge.h"
#include "../package/intent_resolver.h"

namespace venture::private_app {
namespace {
struct ResolveFields {
  jfieldID priority, preferred, is_default, match;

  explicit ResolveFields(JNIEnv* env, jclass type)
      : priority(field(env, type, "priority", "I")),
        preferred(field(env, type, "preferredOrder", "I")),
        is_default(field(env, type, "isDefault", "Z")),
        match(field(env, type, "match", "I")) {}

  IntentMatch read(JNIEnv* env, jobject info) const {
    if (!info) throw std::invalid_argument("Missing intent candidate");
    return {env->GetIntField(info, priority), env->GetIntField(info, preferred),
            env->GetBooleanField(info, is_default) != JNI_FALSE, env->GetIntField(info, match)};
  }
};
}

extern "C" JNIEXPORT jintArray JNICALL XR_METHOD(rankCandidates)(
    JNIEnv* env, jclass, jobjectArray matches, jintArray components) {
  try {
    if (!matches || !components || env->GetArrayLength(matches) != env->GetArrayLength(components))
      throw std::invalid_argument("Invalid intent candidates");
    auto type = env->FindClass("android/content/pm/ResolveInfo");
    if (!type) return nullptr;
    const ResolveFields fields(env, type);
    const auto count = env->GetArrayLength(matches);
    std::vector<jint> ids(count);
    if (count) env->GetIntArrayRegion(components, 0, count, ids.data());
    if (env->ExceptionCheck()) return nullptr;
    std::vector<IntentCandidate> candidates;
    candidates.reserve(count);
    for (jsize i = 0; i < count; ++i) {
      auto item = env->GetObjectArrayElement(matches, i);
      candidates.push_back({fields.read(env, item), ids[i], i});
      env->DeleteLocalRef(item);
    }
    auto order = rank_candidates(std::move(candidates));
    auto size = static_cast<jsize>(order.size());
    auto result = env->NewIntArray(size);
    if (result && size) env->SetIntArrayRegion(result, 0, size, order.data());
    return result;
  } catch (const std::exception& e) { fail(env, e); return nullptr; }
}

extern "C" JNIEXPORT jboolean JNICALL XR_METHOD(preferredActivity)(
    JNIEnv* env, jclass, jobject first, jobject second) {
  try {
    auto type = env->FindClass("android/content/pm/ResolveInfo");
    if (!type) return false;
    const ResolveFields fields(env, type);
    return fields.read(env, first).preference() > fields.read(env, second).preference();
  } catch (const std::exception& e) { fail(env, e); return false; }
}
}
