// SPDX-License-Identifier: GPL-3.0-or-later
#include "application_thread.h"
#include "engine_internal.h"
#include "common/log.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace desk::framework {
namespace {
constexpr char owner[] = "android/app/ActivityThread$ApplicationThread";

static jobject application_thread(JNIEnv* env, jobject at, jclass at_cls) {
  jmethodID get_thread = env->GetMethodID(
      at_cls, "getApplicationThread",
      "()Landroid/app/ActivityThread$ApplicationThread;");
  if (env->ExceptionCheck() || !get_thread) {
    env->ExceptionClear();
    get_thread = env->GetMethodID(at_cls, "getApplicationThread",
                                  "()Landroid/app/IApplicationThread;");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      get_thread = nullptr;
    }
  }
  if (!get_thread) {
    char desc[256] = {};
    bool is_static = false;
    get_thread = framework_get_dynamic_method(env, "android/app/ActivityThread",
        "getApplicationThread", &is_static, desc, sizeof(desc));
    if (is_static || strncmp(desc, "()L", 3) != 0) get_thread = nullptr;
  }
  jobject app_thread = get_thread ? env->CallObjectMethod(at, get_thread)
                                  : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    app_thread = nullptr;
  }
  return app_thread;
}

// Some releases expose a method to JNI lookup but not to reflection.
struct Fallback {
  const char* name;
  const char* descriptor;
  jint count;
};
constexpr Fallback fallbacks[] = {
    {"scheduleReceiver", "(Landroid/content/Intent;Landroid/content/pm/ActivityInfo;"
                         "Landroid/content/res/CompatibilityInfo;ILjava/lang/String;"
                         "Landroid/os/Bundle;ZZIIILjava/lang/String;)V", 12},
    {"scheduleReceiver", "(Landroid/content/Intent;Landroid/content/pm/ActivityInfo;"
                         "Landroid/content/res/CompatibilityInfo;ILjava/lang/String;"
                         "Landroid/os/Bundle;ZII)V", 9},
    {"scheduleCreateService", "(Landroid/os/IBinder;Landroid/content/pm/ServiceInfo;"
                              "Landroid/content/res/CompatibilityInfo;I)V", 4},
    {"scheduleCreateService", "(Landroid/os/IBinder;Landroid/content/pm/ServiceInfo;"
                              "Landroid/content/res/CompatibilityInfo;)V", 3},
    {"scheduleBindService", "(Landroid/os/IBinder;Landroid/content/Intent;ZIJ)V", 5},
    {"scheduleBindService", "(Landroid/os/IBinder;Landroid/content/Intent;ZI)V", 4},
    {"scheduleUnbindService", "(Landroid/os/IBinder;Landroid/content/Intent;)V", 2},
};

bool resolve(JNIEnv* env, jclass cls, DynamicMethod& m, bool& reflected) {
  m.id = framework_get_dynamic_method(env, owner, m.name, &m.is_static, m.descriptor,
                                      sizeof(m.descriptor), &m.count);
  if (env->ExceptionCheck()) env->ExceptionClear();
  reflected = m.id && !m.is_static;
  if (reflected) return true;
  for (const auto& fallback : fallbacks) {
    if (strcmp(fallback.name, m.name)) continue;
    m.id = env->GetMethodID(cls, m.name, fallback.descriptor);
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (!m.id) continue;
    m.is_static = false;
    m.count = fallback.count;
    snprintf(m.descriptor, sizeof(m.descriptor), "%s", fallback.descriptor);
    return true;
  }
  return false;
}

jint process_state(JNIEnv* env, jobject at) {
  auto field = framework_get_field(env, "android/app/ActivityThread", "mProcessState", "I", false);
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (!field) return -1;
  auto value = env->GetIntField(at, field);
  if (!env->ExceptionCheck()) return value;
  env->ExceptionClear();
  return -1;
}

// 0x194320 counts every ASCII 'I', including those inside class names.
// The later loop advances by parameter. Preserve the two distinct counts.
bool pack(const DynamicMethod& m, const ScheduleArgs& args, jobject compat,
          jint state, jvalue (&values)[20], jint& last_int, const ReceiverArgs* receiver) {
  std::string_view sig(m.descriptor);
  if (m.count < 1 || m.count > 20 || args.int_count < 0 || args.int_count > 4 ||
      sig.empty() || sig.front() != '(') return false;
  if (receiver) {
    // Result, ordered flag, user and process state have fixed meanings.
    // API 34+ adds assumeDelivered, sender UID and package.
    constexpr std::string_view prefix =
        "(Landroid/content/Intent;Landroid/content/pm/ActivityInfo;"
        "Landroid/content/res/CompatibilityInfo;ILjava/lang/String;Landroid/os/Bundle;";
    if (!args.activity_info || !args.intent || sig.substr(0, prefix.size()) != prefix) return false;
    auto tail = sig.substr(prefix.size());
    if (!((m.count == 9 && tail == "ZII)V") ||
          (m.count == 12 && tail == "ZZIIILjava/lang/String;)V"))) return false;
  }
  sig.remove_prefix(1);
  const auto raw_i = std::count(sig.begin(), sig.end(), 'I');
  int integer = 0, strings = 0, flags = 0;
  bool has_token = false, has_info = false, has_intent = false;
  for (int i = 0; i < m.count; ++i) {
    auto start = sig.find_first_not_of('[');
    if (start == sig.npos) return false;
    const char kind = sig[start];
    auto end = kind == 'L' ? sig.find(';', start) : start;
    if (end == sig.npos || !strchr("LZBCSIJFD", kind)) return false;
    auto type = sig.substr(0, end + 1);
    sig.remove_prefix(end + 1);
    auto& v = values[i];
    if (type == "Landroid/content/Intent;") {
      v.l = args.intent;
      has_intent = true;
    } else if (type == "Landroid/content/pm/ActivityInfo;") v.l = args.activity_info;
    else if (type == "Landroid/content/pm/ServiceInfo;") {
      v.l = args.service_info;
      has_info = true;
    } else if (type == "Landroid/content/res/CompatibilityInfo;") v.l = compat;
    else if (type == "Landroid/os/IBinder;") {
      v.l = args.token;
      has_token = true;
    } else if (type == "Landroid/os/Bundle;") v.l = args.bundle;
    else if (type == "Ljava/lang/String;" && receiver)
      v.l = strings++ == 0 ? receiver->data : receiver->sender;
    else if (type == "Z")
      v.z = receiver && flags++ ? receiver->assume_delivered : args.flag != 0;
    else if (type == "I") {
      v.i = integer < args.int_count ? args.ints[integer] : integer + 1 == raw_i ? state : 0;
      if (receiver && integer == 2) v.i = state;
      last_int = v.i;
      ++integer;
    }
    // Other slots (including bindSeq J) retain the original zero initialization.
  }
  return sig == ")V" && (!args.token || has_token) && (!args.service_info || has_info) &&
         (!args.intent || has_intent);
}
}  // namespace

ScheduleResult schedule(JNIEnv* env, jobject at, jclass type, const char* name,
                        const ScheduleArgs& args, jobject compat, const ReceiverArgs* receiver) {
  auto thread = application_thread(env, at, type);
  if (!thread) return ScheduleResult::unavailable;
  auto cls = env->FindClass(owner);
  if (!cls || !env->IsInstanceOf(thread, cls)) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    return ScheduleResult::unavailable;
  }
  DynamicMethod method{};
  method.name = name;
  bool reflected = false;
  if (!resolve(env, cls, method, reflected)) return ScheduleResult::unavailable;
  jvalue values[20]{};
  const jint state = process_state(env, at);
  jint last_int = -1;
  if (!pack(method, args, compat, state, values, last_int, receiver)) {
    venture::log::error("xrdroid", "Unsupported Framework schedule {} {}", name, std::string_view(method.descriptor));
    return ScheduleResult::unavailable;
  }
  env->CallVoidMethodA(thread, method.id, values);
  if (env->ExceptionCheck()) return ScheduleResult::threw;
  venture::log::info("xrdroid", "Framework schedule {} source={} argc={} state={} lastInt={} flag={} {}",
                     name, reflected ? "dynamic" : "fallback", method.count, state, last_int,
                     args.flag, std::string_view(method.descriptor));
  return ScheduleResult::queued;
}
}  // namespace desk::framework
