// SPDX-License-Identifier: GPL-3.0-or-later
// Port of libnative 0x1c1a78 (IActivityManager bindService/bindIsolatedService/
// bindServiceInstance transaction hook) on top of the generic IAM dispatcher.
#include "binding_endpoint.h"
#include "binding_connections.h"
#include "engine_internal.h"

#include <climits>
#include <string>
#include <unistd.h>

namespace desk::host {
namespace {

struct Binding {
  const char* name;
  bool instance;
  jint code = -1;
  bool wide = false;
  jmethodID invoke = nullptr;
};
Binding methods[] = {{"bindService", false}, {"bindIsolatedService", true},
                     {"bindServiceInstance", true}};

struct Bindings {
  bool ready = false;
  jclass routes, stub, parcel;
  jobject creator;
  jmethodID unresolved = nullptr;
  jfieldID service_name, service_process, service_flags, service_package;
  jfieldID services, enabled, owner, filters, archive;
  jint unbind = -1;
  jmethodID write_binder, binder, number, wide, string, available;
  jmethodID write_int, write_long, write_string, enforce, append, write_object;
  jmethodID position, seek, obtain, read_intent;
  jmethodID as_interface, ensure_archive, binding_target, host;
  jmethodID component, class_name, component_package, package, equals, selector;
  jmethodID map_get, size, get, match, priority, resolver, put_extra, service_active;
} api{};

jint transaction(JNIEnv* env, jclass stub, const char* name) {
  auto field = std::string("TRANSACTION_") + name;
  auto id = env->GetStaticFieldID(stub, field.c_str(), "I");
  if (!id) {
    env->ExceptionClear();
    return -1;
  }
  return env->GetStaticIntField(stub, id);
}

void resolve(JNIEnv* env, jclass manager, jclass stub, Binding& method) {
  jint code = transaction(env, stub, method.name);
  if (code <= 0 && std::string(method.name) == "bindIsolatedService")
    code = transaction(env, stub, "bindServiceInstance");
  if (code <= 0) return;
  for (bool wide : {true, false}) {
    std::string signature = "(Landroid/app/IApplicationThread;Landroid/os/IBinder;"
        "Landroid/content/Intent;Ljava/lang/String;Landroid/app/IServiceConnection;";
    signature += wide ? "J" : "I";
    if (method.instance) signature += "Ljava/lang/String;";
    signature += "Ljava/lang/String;I)I";
    if (auto id = env->GetMethodID(manager, method.name, signature.c_str())) {
      method.invoke = id;
      method.code = code;
      method.wide = wide;
      return;
    }
    env->ExceptionClear();
  }
}

jclass retain(JNIEnv* env, const char* name) {
  if (env->ExceptionCheck()) return nullptr;
  auto type = env->FindClass(name);
  return type ? static_cast<jclass>(env->NewGlobalRef(type)) : nullptr;
}

IamOutcome answer(JNIEnv* env, jobject out, bool accepted) {
  if (!env->ExceptionCheck()) env->CallVoidMethod(out, api.write_int, 0);
  if (!env->ExceptionCheck()) env->CallVoidMethod(out, api.write_int, accepted ? 1 : 0);
  return env->ExceptionCheck() ? IamOutcome{} : IamOutcome{IamAction::Reply, 0, nullptr};
}

// Keep caller, Activity token and resolved type. Route callbacks via the mapped
// connection. The outbound stub always uses the device's ordinary bindService ABI.
IamOutcome rewrite_binding(JNIEnv* env, jobject in, jobject target,
                           jint prefix, jint tail, jint end, jobject connection,
                           jlong flags, jint user) {
  const auto& regular = methods[0];
  if (regular.code <= 0 || (!regular.wide && (flags >> 32))) return {};
  auto host = env->CallStaticObjectMethod(api.routes, api.host);
  if (!host || env->ExceptionCheck()) return {};
  auto edited = env->CallStaticObjectMethod(api.parcel, api.obtain);
  if (!edited || env->ExceptionCheck()) return {};
  env->CallVoidMethod(edited, api.append, in, 0, prefix);
  if (!env->ExceptionCheck()) env->CallVoidMethod(edited, api.write_object, target, 0);
  if (!env->ExceptionCheck()) env->CallVoidMethod(edited, api.append, in, tail, end - tail);
  if (!env->ExceptionCheck()) env->CallVoidMethod(edited, api.write_binder, connection);
  if (!env->ExceptionCheck()) {
    if (regular.wide) env->CallVoidMethod(edited, api.write_long, flags);
    else env->CallVoidMethod(edited, api.write_int, static_cast<jint>(flags));
  }
  if (!env->ExceptionCheck()) env->CallVoidMethod(edited, api.write_string, host);
  if (!env->ExceptionCheck()) env->CallVoidMethod(edited, api.write_int, user);
  if (env->ExceptionCheck()) return {};
  return {IamAction::ForwardJava, regular.code, edited};
}

jobject resolve_service(JNIEnv* env, jobject worker, jobject intent, bool& guest,
                        std::string& callback_package, std::string& callback_class) {
  guest = false;
  callback_package.clear();
  callback_class.clear();
  if (env->ExceptionCheck() || env->PushLocalFrame(32) < 0) return nullptr;
  auto fail = [&]() -> jobject {
    env->ExceptionClear();
    env->PopLocalFrame(nullptr);
    return nullptr;
  };
  auto read_string = [&](jstring value, std::string& out) -> bool {
    if (!value || env->ExceptionCheck()) return false;
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (!chars) return false;
    out.assign(chars);
    env->ReleaseStringUTFChars(value, chars);
    return !env->ExceptionCheck();
  };

  auto selector = env->CallObjectMethod(intent, api.selector);
  if (env->ExceptionCheck()) return fail();
  auto component = env->CallObjectMethod(intent, api.component);
  if (env->ExceptionCheck()) return fail();
  jobject source = intent;
  if (!component && selector) {
    component = env->CallObjectMethod(selector, api.component);
    if (env->ExceptionCheck()) return fail();
    source = selector;
  }
  jobject package_obj = component
      ? env->CallObjectMethod(component, api.component_package)
      : env->CallObjectMethod(source, api.package);
  if (!package_obj || env->ExceptionCheck()) return fail();
  if (component) {
    auto cls_obj = static_cast<jstring>(env->CallObjectMethod(component, api.class_name));
    if (!read_string(cls_obj, callback_class)) return fail();
  }
  if (!read_string(static_cast<jstring>(package_obj), callback_package) ||
      callback_package.empty()) return fail();

  env->CallStaticVoidMethod(api.routes, api.ensure_archive, worker);
  if (env->ExceptionCheck()) return fail();
  auto archive = env->GetStaticObjectField(api.routes, api.archive);
  if (!archive) return fail();
  jobject owner = env->GetObjectField(archive, api.owner);
  if (!owner || env->ExceptionCheck()) return fail();
  guest = env->CallBooleanMethod(owner, api.equals, package_obj) == JNI_TRUE;
  if (env->ExceptionCheck()) return fail();
  if (!guest) {
    env->PopLocalFrame(nullptr);
    return nullptr;
  }
  auto services = static_cast<jobjectArray>(env->GetObjectField(archive, api.services));
  if (!services || env->ExceptionCheck()) return fail();

  // An explicit component wins by normalized service class name. Otherwise
  // select the highest priority + match score across all services.
  std::string wanted_class;
  if (component) {
    if (callback_class.empty()) return fail();
    wanted_class = callback_class;
    if (wanted_class.front() == '.' || wanted_class.find('.') == std::string::npos)
      wanted_class = callback_package + (wanted_class.front() == '.' ? "" : ".") + wanted_class;
  }
  jobject wanted = wanted_class.empty()
      ? nullptr : env->NewStringUTF(wanted_class.c_str());
  if (!wanted_class.empty() && !wanted) return fail();
  jobject filters = nullptr, resolver = nullptr, tag = nullptr;
  if (!wanted) {
    filters = env->GetStaticObjectField(api.routes, api.filters);
    resolver = env->CallObjectMethod(worker, api.resolver);
    tag = env->NewStringUTF("XrGame");
    if (!filters || !resolver || !tag || env->ExceptionCheck()) return fail();
  }

  const jsize count = env->GetArrayLength(services);
  jsize best_index = -1;
  int best_score = INT_MIN;
  for (jsize i = 0; i < count; ++i) {
    if (env->PushLocalFrame(16) < 0) return fail();
    auto info = env->GetObjectArrayElement(services, i);
    bool explicit_match = false;
    if (info && env->GetBooleanField(info, api.enabled) && !env->ExceptionCheck()) {
      auto name = env->GetObjectField(info, api.service_name);
      if (name) {
        if (wanted) {
          explicit_match = env->CallBooleanMethod(name, api.equals, wanted) == JNI_TRUE;
          if (env->ExceptionCheck()) explicit_match = false;
        } else {
          auto list = env->CallObjectMethod(filters, api.map_get, name);
          auto size = list ? env->CallIntMethod(list, api.size) : 0;
          if (env->ExceptionCheck()) size = 0;
          for (jint j = 0; j < size && !env->ExceptionCheck(); ++j) {
            auto filter = env->CallObjectMethod(list, api.get, j);
            if (!filter) continue;
            jint match = env->CallIntMethod(filter, api.match, resolver, source, JNI_TRUE, tag);
            if (match >= 0 && !env->ExceptionCheck()) {
              jint priority = env->CallIntMethod(filter, api.priority);
              const int score = static_cast<int>(priority) + static_cast<int>(match);
              if (!env->ExceptionCheck() && score > best_score) {
                best_score = score;
                best_index = i;
              }
            }
            env->DeleteLocalRef(filter);
          }
        }
      }
    }
    env->PopLocalFrame(nullptr);
    if (env->ExceptionCheck()) return fail();
    if (wanted && explicit_match) {
      best_index = i;
      break;
    }
  }
  if (best_index < 0) {
    env->PopLocalFrame(nullptr);
    return nullptr;
  }
  auto info = env->GetObjectArrayElement(services, best_index);
  if (!info || env->ExceptionCheck()) return fail();
  if (callback_class.empty() || callback_package.empty()) {
    if (callback_class.empty()) {
      auto name = static_cast<jstring>(env->GetObjectField(info, api.service_name));
      if (!read_string(name, callback_class)) return fail();
    }
    if (callback_package.empty()) {
      auto package = static_cast<jstring>(env->GetObjectField(info, api.service_package));
      if (!read_string(package, callback_package)) return fail();
    }
  }
  return env->PopLocalFrame(info);
}

IamOutcome dispatch(JNIEnv* env, jint code, jobject in, jobject out,
                    jobject worker, jobject system) {
  const Binding* bind = nullptr;
  for (auto& method : methods)
    if (method.code == code) bind = &method;
  if (!bind && code != api.unbind) return {};
  auto descriptor = env->NewStringUTF("android.app.IActivityManager");
  if (!descriptor) return {};
  env->CallVoidMethod(in, api.enforce, descriptor);
  if (env->ExceptionCheck()) return {};
  if (!bind) {
    auto original = env->CallObjectMethod(in, api.binder);
    if (!original || env->ExceptionCheck() || env->CallIntMethod(in, api.available) != 0
        || env->ExceptionCheck()) return {};
    int result = unbind_connections(env, system, original);
    if (result < 0) return {};
    return answer(env, out, result != 0);
  }
  if (!worker) return {};
  env->CallObjectMethod(in, api.binder);  // caller
  if (env->ExceptionCheck()) return {};
  env->CallObjectMethod(in, api.binder);  // activity token
  if (env->ExceptionCheck()) return {};
  jint prefix = env->CallIntMethod(in, api.position);
  if (env->ExceptionCheck()) return {};
  auto intent = env->CallObjectMethod(in, api.read_intent, api.creator);
  if (!intent || env->ExceptionCheck()) return {};
  jint tail = env->CallIntMethod(in, api.position);
  if (env->ExceptionCheck()) return {};
  env->CallObjectMethod(in, api.string);  // resolvedType
  if (env->ExceptionCheck()) return {};
  jint end = env->CallIntMethod(in, api.position);
  if (env->ExceptionCheck()) return {};
  auto connection = env->CallObjectMethod(in, api.binder);
  if (!connection || env->ExceptionCheck()) return {};
  jlong flags = bind->wide ? env->CallLongMethod(in, api.wide)
                           : static_cast<uint32_t>(env->CallIntMethod(in, api.number));
  if (env->ExceptionCheck()) return {};
  auto instance = bind->instance
      ? static_cast<jstring>(env->CallObjectMethod(in, api.string)) : nullptr;
  if (env->ExceptionCheck()) return {};
  env->CallObjectMethod(in, api.string);  // callingPackage
  if (env->ExceptionCheck()) return {};
  auto user = env->CallIntMethod(in, api.number);
  if (env->ExceptionCheck() || user != static_cast<jint>(real_uid() / 100000)
      || env->CallIntMethod(in, api.available) != 0 || env->ExceptionCheck()) return {};

  bool guest = false;
  std::string callback_package, callback_class;
  auto info = resolve_service(env, worker, intent, guest, callback_package, callback_class);
  if (env->ExceptionCheck()) return {};
  if (!guest) return {};  // non-guest bindings pass through untouched
  if (!info) return answer(env, out, false);
  auto name = static_cast<jstring>(env->GetObjectField(info, api.service_name));
  if (!name || env->ExceptionCheck()) return answer(env, out, false);
  // Without BIND_AUTO_CREATE Android only attaches to an already running
  // service. A virtual guest service shares its Android stub process with
  // siblings, so the system cannot distinguish a cold sibling from a live
  // one; reject before rewriting or reserving a slot.
  if ((flags & 1LL) == 0) {
    const bool active = env->CallStaticBooleanMethod(api.routes, api.service_active,
                                                      worker, name) == JNI_TRUE;
    if (env->ExceptionCheck()) { env->ExceptionClear(); return answer(env, out, false); }
    if (!active) return answer(env, out, false);
  }
  const bool named = instance && env->GetStringLength(instance) > 0;
  const bool isolated = (env->GetIntField(info, api.service_flags) & 2) != 0;
  if (env->ExceptionCheck()) return {};
  auto process = static_cast<jstring>(env->GetObjectField(info, api.service_process));
  if (env->ExceptionCheck()) return {};
  // 0x1c1a78: an explicit instanceName or an isolated service gets its own
  // virtual service slot keyed by iso#<instance|class>.
  jstring key = nullptr;
  if (named || isolated) {
    auto label = named ? instance : name;
    auto chars = env->GetStringUTFChars(label, nullptr);
    if (!chars) return {};
    std::string identity = "iso#";
    identity += chars;
    env->ReleaseStringUTFChars(label, chars);
    key = env->NewStringUTF(identity.c_str());
    if (!key) return {};
  }
  auto target = env->CallStaticObjectMethod(api.routes, api.binding_target, worker, intent, name,
                                            process, key, static_cast<jboolean>(isolated));
  if (!target || env->ExceptionCheck()) return answer(env, out, false);
  auto pkg = static_cast<jstring>(env->GetObjectField(info, api.service_package));
  if (!pkg || env->ExceptionCheck()) return answer(env, out, false);
  auto cb_pkg = env->NewStringUTF(callback_package.c_str());
  auto cb_cls = env->NewStringUTF(callback_class.c_str());
  auto mapped = (cb_pkg && cb_cls)
                    ? map_connection(env, connection, pkg, name, key, cb_pkg, cb_cls)
                    : nullptr;
  if (cb_pkg) env->DeleteLocalRef(cb_pkg);
  if (cb_cls) env->DeleteLocalRef(cb_cls);
  if (!mapped || env->ExceptionCheck()) return answer(env, out, false);
  auto rewritten = rewrite_binding(env, in, target, prefix, tail, end, mapped, flags, user);
  return rewritten;
}

}  // namespace

bool init_binding_hooks(JNIEnv* env) {
  if (api.ready) return true;
  api.routes = retain(env, "com/xrdroid/venture/XrStubRoutes");
  api.stub = retain(env, "android/app/IActivityManager$Stub");
  api.parcel = retain(env, "android/os/Parcel");
  if (!api.routes || !api.stub || !api.parcel) return false;
  auto stub = api.stub;
  auto manager = env->FindClass("android/app/IActivityManager");
  auto intent = manager ? env->FindClass("android/content/Intent") : nullptr;
  auto info = intent ? env->FindClass("android/content/pm/ServiceInfo") : nullptr;
  if (!info || !init_connections(env, manager)) return false;
  api.unbind = transaction(env, stub, "unbindService");
  auto creator = env->GetStaticFieldID(intent, "CREATOR", "Landroid/os/Parcelable$Creator;");
  if (!creator) return false;
  auto value = env->GetStaticObjectField(intent, creator);
  if (!value || !(api.creator = env->NewGlobalRef(value))) return false;
  api.service_package = env->GetFieldID(info, "packageName", "Ljava/lang/String;");
  api.service_name = env->GetFieldID(info, "name", "Ljava/lang/String;");
  api.service_process = env->GetFieldID(info, "processName", "Ljava/lang/String;");
  api.service_flags = env->GetFieldID(info, "flags", "I");
  if (!api.service_package || !api.service_name || !api.service_process || !api.service_flags)
    return false;
  for (auto& method : methods) resolve(env, manager, stub, method);

  auto parcel = [&](const char* name, const char* sig) -> jmethodID {
    return env->ExceptionCheck() ? nullptr : env->GetMethodID(api.parcel, name, sig);
  };
  auto method = [&](jclass cls, const char* name, const char* sig) -> jmethodID {
    return env->ExceptionCheck() ? nullptr : env->GetStaticMethodID(cls, name, sig);
  };
  api.enforce = parcel("enforceInterface", "(Ljava/lang/String;)V");
  api.write_binder = parcel("writeStrongBinder", "(Landroid/os/IBinder;)V");
  api.binder = parcel("readStrongBinder", "()Landroid/os/IBinder;");
  api.number = parcel("readInt", "()I");
  api.wide = parcel("readLong", "()J");
  api.string = parcel("readString", "()Ljava/lang/String;");
  api.available = parcel("dataAvail", "()I");
  api.append = parcel("appendFrom", "(Landroid/os/Parcel;II)V");
  api.write_object = parcel("writeTypedObject", "(Landroid/os/Parcelable;I)V");
  api.write_int = parcel("writeInt", "(I)V");
  api.write_long = parcel("writeLong", "(J)V");
  api.write_string = parcel("writeString", "(Ljava/lang/String;)V");
  api.position = parcel("dataPosition", "()I");
  api.seek = parcel("setDataPosition", "(I)V");
  api.obtain = method(api.parcel, "obtain", "()Landroid/os/Parcel;");
  api.read_intent = parcel("readTypedObject", "(Landroid/os/Parcelable$Creator;)Ljava/lang/Object;");
  api.as_interface = method(stub, "asInterface", "(Landroid/os/IBinder;)Landroid/app/IActivityManager;");
  api.ensure_archive = method(api.routes, "ensureArchive", "(Landroid/content/Context;)V");
  api.binding_target = method(api.routes, "bindingTarget",
      "(Landroid/content/Context;Landroid/content/Intent;Ljava/lang/String;Ljava/lang/String;"
      "Ljava/lang/String;Z)Landroid/content/Intent;");
  api.host = method(api.routes, "hostPackage", "()Ljava/lang/String;");
  api.service_active = method(api.routes, "serviceActive",
      "(Landroid/content/Context;Ljava/lang/String;)Z");
  api.archive = env->GetStaticFieldID(api.routes, "archive", "Landroid/content/pm/PackageInfo;");
  api.filters = env->GetStaticFieldID(api.routes, "serviceFilters", "Ljava/util/Map;");
  api.selector = env->GetMethodID(intent, "getSelector", "()Landroid/content/Intent;");
  api.put_extra = env->GetMethodID(intent, "putExtra",
      "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;");
  auto package_info = env->FindClass("android/content/pm/PackageInfo");
  if (!api.archive || !api.filters || !package_info || !api.selector) return false;
  api.services = env->GetFieldID(package_info, "services", "[Landroid/content/pm/ServiceInfo;");
  api.owner = env->GetFieldID(package_info, "packageName", "Ljava/lang/String;");
  api.enabled = env->GetFieldID(info, "enabled", "Z");
  auto member = [&](const char* cls, const char* name, const char* signature) -> jmethodID {
    if (env->ExceptionCheck()) return nullptr;
    auto owner = env->FindClass(cls);
    return owner ? env->GetMethodID(owner, name, signature) : nullptr;
  };
  api.component = member("android/content/Intent", "getComponent", "()Landroid/content/ComponentName;");
  api.package = member("android/content/Intent", "getPackage", "()Ljava/lang/String;");
  api.component_package = member("android/content/ComponentName", "getPackageName", "()Ljava/lang/String;");
  api.class_name = member("android/content/ComponentName", "getClassName", "()Ljava/lang/String;");
  api.equals = member("java/lang/String", "equals", "(Ljava/lang/Object;)Z");
  api.map_get = member("java/util/Map", "get", "(Ljava/lang/Object;)Ljava/lang/Object;");
  api.size = member("java/util/List", "size", "()I");
  api.get = member("java/util/List", "get", "(I)Ljava/lang/Object;");
  api.resolver = member("android/content/Context", "getContentResolver", "()Landroid/content/ContentResolver;");
  api.match = member("android/content/IntentFilter", "match",
      "(Landroid/content/ContentResolver;Landroid/content/Intent;ZLjava/lang/String;)I");
  api.priority = member("android/content/IntentFilter", "getPriority", "()I");
  if (env->ExceptionCheck() || !api.enforce || !api.binder || !api.number || !api.wide ||
      !api.string || !api.available || !api.append || !api.write_object || !api.write_int ||
      !api.write_long || !api.write_string || !api.position || !api.seek || !api.obtain ||
      !api.read_intent || !api.ensure_archive || !api.binding_target || !api.host ||
      !api.service_active || !api.services || !api.owner || !api.enabled || !api.component ||
      !api.package ||
      !api.component_package || !api.class_name || !api.equals || !api.map_get || !api.size ||
      !api.get || !api.resolver || !api.match || !api.priority)
    return false;
  api.ready = true;
  return true;
}

IamOutcome handle_binding(JNIEnv* env, jint code, jobject in, jobject out,
                          jobject worker, jobject system) {
  if (!api.ready) return {};
  return dispatch(env, code, in, out, worker, system);
}

}  // namespace desk::host


extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrActivityManager_nativeInstallHooks(
    JNIEnv* env, jclass, jobject app, jstring guest) {
  if (!env || !app || !guest) return JNI_FALSE;
  const char* text = env->GetStringUTFChars(guest, nullptr);
  if (!text) return JNI_FALSE;
  const bool ok = desk::host::install_hook_groups(env, app, desk::engine_native_role(), text);
  env->ReleaseStringUTFChars(guest, text);
  return ok ? JNI_TRUE : JNI_FALSE;
}
