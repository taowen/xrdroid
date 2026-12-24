// SPDX-License-Identifier: GPL-3.0-or-later
#include "jni_support.h"
#include "package_endpoint.h"

#include <android/binder_parcel_jni.h>
#include <dlfcn.h>
#include <string>
#include <unistd.h>

namespace desk::host {
namespace {

// Resolved by XrArchivePackages.<clinit>. No guest objects survive a transaction.
struct Methods {
  jmethodID enforce, available, read_int, read_long, read_string, write_int, write_object;
  jmethodID equals, component_package, component, action, package;
  jmethodID read_component, read_intent, find, resolve, resolve_reply;
  jfieldID info, owner, enabled;
  jfieldID host_package;
  jmethodID position, obtain, append;
  jmethodID write_string, accepts, list_constructor, add, slice_constructor;
  jfieldID activity_actions;
  jmethodID map_get;
  jfieldID activities, providers, services;
  jclass list, slice, parcel;
  AParcel* (*from_java)(JNIEnv*, jobject);
} ids{};

// API 29 lacks AParcel_fromJavaParcel. Both paths use the same Parcel cursor.
struct Parcel {
  JNIEnv* env;
  jobject object;
  AParcel* native;
  Parcel(JNIEnv* e, jobject p) : env(e), object(p), native(p && ids.from_java ? ids.from_java(e, p) : nullptr) {}
  ~Parcel() { if (native) AParcel_delete(native); }

  bool read(jint& n) const {
    if (native) return AParcel_readInt32(native, &n) == STATUS_OK;
    n = env->CallIntMethod(object, ids.read_int);
    return !env->ExceptionCheck();
  }
  bool write(jint n) const {
    if (native) return AParcel_writeInt32(native, n) == STATUS_OK;
    env->CallVoidMethod(object, ids.write_int, n);
    return !env->ExceptionCheck();
  }
};

struct Request {
  JNIEnv* env;
  jclass type;
  jobject snapshot, archive, owner;
  const Parcel& in;
  const Parcel& out;
  jint user;
  bool disabled = false;

  bool own(jobject name) const {
    return name && env->CallBooleanMethod(owner, ids.equals, name) && !env->ExceptionCheck();
  }
  bool current_user() const {
    jint value;
    return in.read(value) && value == user;
  }
  bool flags_and_user() {
    // AIDL flags widened from int to long. Only userId follows them.
    const jint remaining = env->CallIntMethod(in.object, ids.available);
    if (env->ExceptionCheck()) return false;
    int64_t flags;
    if (remaining == 12) {
      if (in.native) {
        if (AParcel_readInt64(in.native, &flags) != STATUS_OK) return false;
      } else {
        flags = env->CallLongMethod(in.object, ids.read_long);
        if (env->ExceptionCheck()) return false;
      }
    } else if (remaining == 8) {
      jint word;
      if (!in.read(word)) return false;
      flags = word;
    } else return false;
    disabled = (flags & 0x200) != 0;  // PackageManager.MATCH_DISABLED_COMPONENTS
    return current_user();
  }
  bool typed(jobject result) const {
    if (env->ExceptionCheck() || !out.write(0)) return false;
    env->CallVoidMethod(out.object, ids.write_object, result, 0);
    return true;
  }
};

struct Query {
  const char* name;
  BinderDecision (*callback)(Request&, jfieldID);
  const char* field = nullptr;
  const char* signature = nullptr;
  jint code = 0;
  jfieldID member = nullptr;
};

template<bool (*handler)(Request&, jfieldID)>
BinderDecision local_reply(Request& r, jfieldID member) {
  if (!r.out.object || !handler(r, member)) return {};
  return {BinderAction::Reply};
}

// 0x1cd9e0 reports the package that actually owns the loading process.
// Preserve the complete AIDL header and version-dependent payload, including
// every dex path, loader context and ISA. Never marshall Binder objects.
BinderDecision notify_dex_load(Request& r, jfieldID) {
  auto env = r.env;
  auto data = r.in.object;
  jint begin = env->CallIntMethod(data, ids.position);
  if (env->ExceptionCheck()) return {};
  auto name = env->CallObjectMethod(data, ids.read_string);
  if (env->ExceptionCheck() || !r.own(name)) return {};
  auto host = static_cast<jstring>(env->GetObjectField(r.snapshot, ids.host_package));
  if (!host || env->ExceptionCheck() || !env->GetStringLength(host) || r.own(host)) return {};
  jint end = env->CallIntMethod(data, ids.position);
  if (env->ExceptionCheck()) return {};
  jint tail = env->CallIntMethod(data, ids.available);
  if (env->ExceptionCheck() || begin < 0 || end <= begin || tail <= 0) return {};
  auto edited = env->CallStaticObjectMethod(ids.parcel, ids.obtain);
  if (!edited || env->ExceptionCheck()) return {};
  env->CallVoidMethod(edited, ids.append, data, 0, begin);
  if (!env->ExceptionCheck()) env->CallVoidMethod(edited, ids.write_string, host);
  if (!env->ExceptionCheck()) env->CallVoidMethod(edited, ids.append, data, end, tail);
  return {BinderAction::Rewrite, edited};
}

bool metadata(Request& r, jfieldID member) {
  auto key = r.env->CallObjectMethod(r.in.object, ids.read_string);
  if (r.env->ExceptionCheck() || !r.own(key) || !r.flags_and_user()) return false;
  return r.typed(member ? r.env->GetObjectField(r.archive, member) : r.archive);
}

bool instant(Request& r, jfieldID) {
  auto key = r.env->CallObjectMethod(r.in.object, ids.read_string);
  return !r.env->ExceptionCheck() && r.own(key) && r.current_user() && r.out.write(0) && r.out.write(0);
}

jobject owned_component(Request& r) {
  auto key = r.env->CallStaticObjectMethod(r.type, ids.read_component, r.in.object);
  if (!key || r.env->ExceptionCheck()) return nullptr;
  auto pkg = r.env->CallObjectMethod(key, ids.component_package);
  return !r.env->ExceptionCheck() && r.own(pkg) ? key : nullptr;
}

bool get_setting(Request& r, jfieldID) {
  return owned_component(r) && r.current_user() && r.out.write(0) && r.out.write(0);
}

bool set_setting(Request& r, jfieldID) {
  jint state, flags;
  return owned_component(r) && r.in.read(state) && r.in.read(flags) && r.current_user() && r.out.write(0);
}

bool component(Request& r, jfieldID member) {
  auto key = owned_component(r);
  if (!key || !r.flags_and_user()) return false;
  auto entries = r.env->GetObjectField(r.archive, member);
  if (r.env->ExceptionCheck()) return false;
  return r.typed(r.env->CallStaticObjectMethod(r.type, ids.find, entries, key, r.disabled));
}

bool provider(Request& r, jfieldID member) {
  auto key = r.env->CallObjectMethod(r.in.object, ids.read_string);
  if (!key || r.env->ExceptionCheck() || !r.flags_and_user()) return false;
  auto entries = r.env->GetObjectField(r.archive, member);
  if (r.env->ExceptionCheck()) return false;
  auto match = r.env->CallStaticObjectMethod(r.type, ids.resolve, entries, key);
  if (!match || r.env->ExceptionCheck()) return false;
  return r.typed(r.disabled || r.env->GetBooleanField(match, ids.enabled) ? match : nullptr);
}

// The archive runs under the process UID. Do not translate another UID
// or a request for another user, and never change permission checks.
bool package_uid(Request& r, jfieldID) {
  auto key = r.env->CallObjectMethod(r.in.object, ids.read_string);
  return !r.env->ExceptionCheck() && r.own(key) && r.flags_and_user()
      && r.out.write(0) && r.out.write(static_cast<jint>(current_virtual_uid() >= 0 ? current_virtual_uid() : real_uid()));
}

template<bool array>
bool uid_owner(Request& r, jfieldID) {
  jint uid;
  if (!r.in.read(uid) || uid != static_cast<jint>(current_virtual_uid() >= 0 ? current_virtual_uid() : real_uid())) return false;
  if (!r.out.write(0) || (array && !r.out.write(1))) return false;
  r.env->CallVoidMethod(r.out.object, ids.write_string, r.owner);
  return true;
}

// All four intent operations use the same AIDL input.
// Leave unscoped Android intents with the real package manager.
bool read_intent(Request& r, jobject& intent, jobject& key) {
  auto env = r.env;
  intent = env->CallStaticObjectMethod(r.type, ids.read_intent, r.in.object);
  if (!intent || env->ExceptionCheck()) return false;
  auto pkg = env->CallObjectMethod(intent, ids.package);
  if (env->ExceptionCheck() || (pkg && !r.own(pkg))) return false;
  key = env->CallObjectMethod(intent, ids.component);
  if (env->ExceptionCheck() || (!pkg && !key)) return false;
  if (key) {
    auto owner = env->CallObjectMethod(key, ids.component_package);
    if (env->ExceptionCheck() || !r.own(owner)) return false;
  }
  env->CallObjectMethod(r.in.object, ids.read_string);  // resolvedType
  return !env->ExceptionCheck() && r.flags_and_user();
}

// 0x1ce554 consults the action index only if no component was supplied.
// Preserve the reference's lookup order and delegate a complete miss.
bool resolve_intent(Request& r, jfieldID) {
  auto env = r.env;
  jobject intent, key;
  if (!read_intent(r, intent, key)) return false;
  if (!key) {
    auto action = env->CallObjectMethod(intent, ids.action);
    if (!action || env->ExceptionCheck()) return false;
    auto actions = env->GetObjectField(r.snapshot, ids.activity_actions);
    if (!actions || env->ExceptionCheck()) return false;
    key = env->CallObjectMethod(actions, ids.map_get, action);
    if (!key || env->ExceptionCheck()) return false;
  }
  for (auto field : {ids.activities, ids.providers, ids.services}) {
    auto entries = env->GetObjectField(r.archive, field);
    if (env->ExceptionCheck()) return false;
    if (!entries) continue;
    auto match = env->CallStaticObjectMethod(r.type, ids.find, entries, key, JNI_TRUE);
    if (env->ExceptionCheck()) return false;
    if (match)
      return r.typed(env->CallStaticObjectMethod(r.type, ids.resolve_reply, match, r.disabled));
  }
  return false;
}

// 0x1cf434 visits each declared component once, even with duplicate filters.
// Bound JNI locals per row for large manifests.
bool query_intent(Request& r, jfieldID member) {
  auto env = r.env;
  jobject intent, key;
  if (!read_intent(r, intent, key)) return false;
  auto entries = static_cast<jobjectArray>(env->GetObjectField(r.archive, member));
  if (env->ExceptionCheck()) return false;
  auto action = env->CallObjectMethod(intent, ids.action);
  if (env->ExceptionCheck()) return false;
  auto results = env->NewObject(ids.list, ids.list_constructor);
  if (!results) return false;
  const auto count = entries ? env->GetArrayLength(entries) : 0;
  for (jsize i = 0; i < count; ++i) {
    auto entry = env->GetObjectArrayElement(entries, i);
    if (env->ExceptionCheck()) return false;
    if (!entry) continue;
    auto accepted = env->CallBooleanMethod(r.snapshot, ids.accepts, entry, key, action);
    if (env->ExceptionCheck()) return false;
    if (accepted) {
      auto row = env->CallStaticObjectMethod(r.type, ids.resolve_reply, entry, r.disabled);
      if (env->ExceptionCheck()) return false;
      if (row) {
        env->CallBooleanMethod(results, ids.add, row);
        env->DeleteLocalRef(row);
        if (env->ExceptionCheck()) return false;
      }
    }
    env->DeleteLocalRef(entry);
  }
  return r.typed(env->NewObject(ids.slice, ids.slice_constructor, results));
}

// 0x149ce8 and 0x1cef00 use the first service for a nonempty action on a miss.
bool service(Request& r, jfieldID member) {
  auto env = r.env;
  jobject intent, key;
  if (!read_intent(r, intent, key)) return false;
  auto entries = static_cast<jobjectArray>(env->GetObjectField(r.archive, member));
  if (env->ExceptionCheck()) return false;
  if (!entries || !env->GetArrayLength(entries)) return r.typed(nullptr);
  auto match = key ? env->CallStaticObjectMethod(r.type, ids.find, entries, key, JNI_TRUE) : nullptr;
  if (env->ExceptionCheck()) return false;
  if (!match) {
    auto action = static_cast<jstring>(env->CallObjectMethod(intent, ids.action));
    if (env->ExceptionCheck()) return false;
    if (!action || !env->GetStringLength(action)) return r.typed(nullptr);
    match = env->GetObjectArrayElement(entries, 0);
    if (!match || env->ExceptionCheck()) return r.typed(nullptr);
  }
  return r.typed(env->CallStaticObjectMethod(r.type, ids.resolve_reply, match, r.disabled));
}

// 0x146e94. The device Stub owns the transaction numbers.
Query queries[] = {
    {"notifyDexLoad", notify_dex_load},
    {"getComponentEnabledSetting", local_reply<get_setting>},
    {"setComponentEnabledSetting", local_reply<set_setting>},
    {"isInstantApp", local_reply<instant>},
    {"getPackageUid", local_reply<package_uid>},
    {"getPackagesForUid", local_reply<uid_owner<true>>},
    {"getNameForUid", local_reply<uid_owner<false>>},
    {"resolveIntent", local_reply<resolve_intent>},
    {"queryIntentServices", local_reply<query_intent>, "services", "[Landroid/content/pm/ServiceInfo;"},
    {"queryIntentReceivers", local_reply<query_intent>, "receivers", "[Landroid/content/pm/ActivityInfo;"},
    {"getPackageInfo", local_reply<metadata>},
    {"getApplicationInfo", local_reply<metadata>, "applicationInfo", "Landroid/content/pm/ApplicationInfo;"},
    {"getActivityInfo", local_reply<component>, "activities", "[Landroid/content/pm/ActivityInfo;"},
    {"getReceiverInfo", local_reply<component>, "receivers", "[Landroid/content/pm/ActivityInfo;"},
    {"getServiceInfo", local_reply<component>, "services", "[Landroid/content/pm/ServiceInfo;"},
    {"getProviderInfo", local_reply<component>, "providers", "[Landroid/content/pm/ProviderInfo;"},
    {"resolveContentProvider", local_reply<provider>, "providers", "[Landroid/content/pm/ProviderInfo;"},
    {"resolveService", local_reply<service>, "services", "[Landroid/content/pm/ServiceInfo;"},
};

}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrArchivePackages_registerQueries(JNIEnv* env, jclass type) {
  auto stub = env->FindClass("android/content/pm/IPackageManager$Stub");
  auto info = stub ? env->FindClass("android/content/pm/PackageInfo") : nullptr;
  auto entry = info ? env->FindClass("android/content/pm/ComponentInfo") : nullptr;
  auto parcel = entry ? env->FindClass("android/os/Parcel") : nullptr;
  auto key = parcel ? env->FindClass("android/content/ComponentName") : nullptr;
  auto intent = key ? env->FindClass("android/content/Intent") : nullptr;
  auto string = intent ? env->FindClass("java/lang/String") : nullptr;
  auto snapshot = string ? env->FindClass("com/xrdroid/venture/XrArchivePackages$Snapshot") : nullptr;
  auto list = snapshot ? env->FindClass("java/util/ArrayList") : nullptr;
  auto slice = list ? env->FindClass("android/content/pm/ParceledListSlice") : nullptr;
  if (!slice) return;
  ids.list = static_cast<jclass>(env->NewGlobalRef(list));
  if (!ids.list) return;
  ids.slice = static_cast<jclass>(env->NewGlobalRef(slice));
  if (!ids.slice) return;
  ids.info = env->GetFieldID(snapshot, "info", "Landroid/content/pm/PackageInfo;");
  if (!ids.info) return;
  ids.host_package = env->GetFieldID(snapshot, "hostPackage", "Ljava/lang/String;");
  if (!ids.host_package) return;
  ids.parcel = static_cast<jclass>(env->NewGlobalRef(parcel));
  if (!ids.parcel) return;
  ids.obtain = env->GetStaticMethodID(parcel, "obtain", "()Landroid/os/Parcel;");
  if (!ids.obtain) return;
  ids.activities = env->GetFieldID(info, "activities", "[Landroid/content/pm/ActivityInfo;");
  if (!ids.activities) return;
  ids.providers = env->GetFieldID(info, "providers", "[Landroid/content/pm/ProviderInfo;");
  if (!ids.providers) return;
  ids.services = env->GetFieldID(info, "services", "[Landroid/content/pm/ServiceInfo;");
  if (!ids.services) return;
  ids.from_java = reinterpret_cast<decltype(ids.from_java)>(dlsym(RTLD_DEFAULT, "AParcel_fromJavaParcel"));
  ids.owner = env->GetFieldID(info, "packageName", "Ljava/lang/String;");
  if (!ids.owner) return;
  ids.enabled = env->GetFieldID(entry, "enabled", "Z");
  if (!ids.enabled) return;
  auto method = [&](jclass cls, const char* name, const char* sig) {
    if (env->ExceptionCheck()) return jmethodID{};
    return cls == type ? env->GetStaticMethodID(cls, name, sig) : env->GetMethodID(cls, name, sig);
  };
  ids.activity_actions = env->GetFieldID(snapshot, "activityActions", "Ljava/util/Map;");
  if (!ids.activity_actions) return;
  auto map = env->FindClass("java/util/Map");
  if (!map) return;
  ids.map_get = method(map, "get", "(Ljava/lang/Object;)Ljava/lang/Object;");
  ids.accepts = method(snapshot, "accepts",
      "(Landroid/content/pm/ComponentInfo;Landroid/content/ComponentName;Ljava/lang/String;)Z");
  ids.list_constructor = method(list, "<init>", "()V");
  ids.add = method(list, "add", "(Ljava/lang/Object;)Z");
  ids.slice_constructor = method(slice, "<init>", "(Ljava/util/List;)V");
  ids.write_string = method(parcel, "writeString", "(Ljava/lang/String;)V");
  ids.position = method(parcel, "dataPosition", "()I");
  ids.append = method(parcel, "appendFrom", "(Landroid/os/Parcel;II)V");
  ids.enforce = method(parcel, "enforceInterface", "(Ljava/lang/String;)V");
  ids.available = method(parcel, "dataAvail", "()I");
  ids.read_int = method(parcel, "readInt", "()I");
  ids.read_long = method(parcel, "readLong", "()J");
  ids.read_string = method(parcel, "readString", "()Ljava/lang/String;");
  ids.write_int = method(parcel, "writeInt", "(I)V");
  ids.write_object = method(parcel, "writeTypedObject", "(Landroid/os/Parcelable;I)V");
  ids.equals = method(string, "equals", "(Ljava/lang/Object;)Z");
  ids.component_package = method(key, "getPackageName", "()Ljava/lang/String;");
  ids.component = method(intent, "getComponent", "()Landroid/content/ComponentName;");
  ids.package = method(intent, "getPackage", "()Ljava/lang/String;");
  ids.action = method(intent, "getAction", "()Ljava/lang/String;");
  ids.read_component = method(type, "readComponent", "(Landroid/os/Parcel;)Landroid/content/ComponentName;");
  ids.read_intent = method(type, "readIntent", "(Landroid/os/Parcel;)Landroid/content/Intent;");
  ids.find = method(type, "find",
      "([Landroid/content/pm/ComponentInfo;Landroid/content/ComponentName;Z)Landroid/content/pm/ComponentInfo;");
  ids.resolve = method(type, "resolve",
      "([Landroid/content/pm/ProviderInfo;Ljava/lang/String;)Landroid/content/pm/ProviderInfo;");
  ids.resolve_reply = method(type, "resolveReply",
      "(Landroid/content/pm/ComponentInfo;Z)Landroid/content/pm/ResolveInfo;");
  if (env->ExceptionCheck()) return;
  if (!init_package_endpoint(env, type, stub, parcel)) return;
  int count = 0;
  for (auto& query : queries) {
    const auto field = std::string("TRANSACTION_") + query.name;
    auto id = env->GetStaticFieldID(stub, field.c_str(), "I");
    if (!id) {
      clear_exception(env, field.c_str());
      continue;
    }
    jint code = env->GetStaticIntField(stub, id);
    if (env->ExceptionCheck()) return;
    if (code <= 0) continue;
    if (query.field) {
      query.member = env->GetFieldID(info, query.field, query.signature);
      if (!query.member) return;
    }
    query.code = code;
    ++count;
  }
  host_log("NC1 IPackageManager registered %d transactions, AParcel=%d", count, ids.from_java != nullptr);
}

BinderDecision dispatch_package_query(JNIEnv* env, jclass type, jint code,
    jobject snapshot, jobject data, jobject reply, jint user) {
  if (code <= 0) return {};
  for (const auto& query : queries) {
    if (query.code != code) continue;
    auto descriptor = env->NewStringUTF("android.content.pm.IPackageManager");
    if (!descriptor) return {};
    env->CallVoidMethod(data, ids.enforce, descriptor);
    if (env->ExceptionCheck()) return {};
    auto archive = env->GetObjectField(snapshot, ids.info);
    if (!archive || env->ExceptionCheck()) return {};
    auto owner = env->GetObjectField(archive, ids.owner);
    if (!owner || env->ExceptionCheck()) return {};
    Parcel in(env, data), out(env, reply);
    Request request{env, type, snapshot, archive, owner, in, out, user};
    return query.callback(request, query.member);
  }
  return {};
}

}  // namespace desk::host
