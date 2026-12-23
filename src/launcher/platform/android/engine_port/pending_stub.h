// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "vapp_native.h"

namespace desk {
jobject claim_receiver(JNIEnv* env, jclass type, jobject stub);

// Android serializes Activity lifecycle on the main looper. Receiver
// publication and claim share StubReceiverBase.class, released before delivery.
// Never retain a borrowed reference or call guest code during a claim.
inline jobject claim_stub(JNIEnv* env, jclass type, jobject expected,
                          bool receiver, VAppState& state) {
  if (!type || !expected ||
      (!receiver && (!state.reentry_active || state.reentry_flag)))
    return nullptr;
  auto owner = env->GetStaticFieldID(type, receiver ? "sLastStub" : "sInstance",
      receiver ? "Lcom/sanbuff/stub/StubReceiverBase;"
               : "Lcom/sanbuff/stub/StubActivity;");
  if (!owner) return nullptr;
  auto intent = env->GetStaticFieldID(type, receiver ? "sLastIntent" : "sLaunchIntent",
                                      "Landroid/content/Intent;");
  if (!intent) return nullptr;
  jobject current = env->GetStaticObjectField(type, owner);
  if (env->ExceptionCheck()) return nullptr;
  bool match = env->IsSameObject(current, expected);
  env->DeleteLocalRef(current);
  if (!match) return nullptr;
  jobject result = env->GetStaticObjectField(type, intent);
  if (env->ExceptionCheck()) return nullptr;
  if (receiver) {
    // ELF 0x17cb7c branches to the two clears only for a published Intent.
    if (!result) return nullptr;
    env->SetStaticObjectField(type, owner, nullptr);
    if (env->ExceptionCheck()) return nullptr;
    env->SetStaticObjectField(type, intent, nullptr);
  } else {
    state.reentry_flag = 1;
  }
  return result;
}
}  // namespace desk
