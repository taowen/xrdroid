// SPDX-License-Identifier: GPL-3.0-or-later
#include "binder_channel.h"

namespace desk::host {

bool BinderChannel::init(JNIEnv* env, jclass type, jclass parcel) {
  auto iface = env->FindClass("android/os/IInterface");
  auto binder = iface ? env->FindClass("android/os/IBinder") : nullptr;
  if (!binder) return false;
  system = env->GetFieldID(type, "system", "Landroid/os/IInterface;");
  if (!system) return false;
  as_binder = env->GetMethodID(iface, "asBinder", "()Landroid/os/IBinder;");
  if (!as_binder) return false;
  transact = env->GetMethodID(binder, "transact", "(ILandroid/os/Parcel;Landroid/os/Parcel;I)Z");
  if (!transact) return false;
  position = env->GetMethodID(parcel, "dataPosition", "()I");
  if (!position) return false;
  seek = env->GetMethodID(parcel, "setDataPosition", "(I)V");
  if (!seek) return false;
  recycle_method = env->GetMethodID(parcel, "recycle", "()V");
  if (!recycle_method) return false;
  return true;
}

bool BinderChannel::forward(JNIEnv* env, jobject self, jint code, jobject data, jobject reply, jint flags) {
  auto original = env->GetObjectField(self, system);
  if (!original || env->ExceptionCheck()) return false;
  auto remote = env->CallObjectMethod(original, as_binder);
  if (!remote || env->ExceptionCheck()) return false;
  return env->CallBooleanMethod(remote, transact, code, data, reply, flags);
}

void BinderChannel::recycle(JNIEnv* env, jobject parcel) {
  auto pending = env->ExceptionOccurred();
  if (pending) env->ExceptionClear();
  env->CallVoidMethod(parcel, recycle_method);
  if (pending) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->Throw(pending);
    env->DeleteLocalRef(pending);
  }
}

bool BinderChannel::complete(JNIEnv* env, jobject self, jint code, jobject data,
                             jobject reply, jint flags, jint start, BinderDecision decision) {
  if (!env->ExceptionCheck()) env->CallVoidMethod(data, seek, start);
  if (decision.action == BinderAction::Rewrite) {
    if (decision.code > 0) code = decision.code;
    auto edited = decision.replacement;
    if (!edited) return false;
    if (!env->ExceptionCheck()) env->CallVoidMethod(edited, seek, 0);
    bool ok = !env->ExceptionCheck() && forward(env, self, code, edited, reply, flags);
    recycle(env, edited);
    return ok;
  }
  if (env->ExceptionCheck()) return false;
  return decision.action == BinderAction::Reply || forward(env, self, code, data, reply, flags);
}

}  // namespace desk::host
