// Android Framework class/member cache resolved during the host attach stage.
//
// Reconstructed from libnative.so FUN_001816dc (classes, index 0x1816dc) and
// FUN_00182460 (fields/methods, index 0x182460).  The original resolves every
// class up front with FindClass/NewGlobalRef and every field/method with the
// JNI Get*ID functions, keeping the IDs for the framework hooks that run
// later.  The cache is keyed by names here so the same lookups can be reused
// from every engine module.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include "members.h"
#include "application_thread.h"

#include "common/log.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace desk {

// Idempotence state for the ported cache.
std::atomic<bool> g_fw_ready{false};
std::atomic<bool> g_fw_complete{false};
std::atomic<bool> g_fw_initializing{false};
std::mutex g_fw_mutex;
char g_fw_status[256] = {};

namespace {

using namespace framework;

jclass g_fw_classes[kFrameworkClassCount] = {};
constexpr size_t kFrameworkExtraClassCount = 64;
char g_fw_extra_storage[kFrameworkExtraClassCount][192] = {};
const char* g_fw_extra_names[kFrameworkExtraClassCount] = {};
jclass g_fw_extra_classes[kFrameworkExtraClassCount] = {};
struct FrameworkMemberCache {
  jmethodID method;
  jfieldID field;
  // Alternate method signature kept in its own slot so a hit only returns the
  // method ID resolved for the exact signature the caller asked for.
  jmethodID fallback_method;
};
FrameworkMemberCache g_fw_members[kFrameworkMemberCount] = {};
constexpr size_t kFrameworkDynamicCount =
    sizeof(kFrameworkDynamicSeeds) / sizeof(kFrameworkDynamicSeeds[0]);
DynamicMethod g_fw_dynamic_methods[kFrameworkDynamicCount] = {};
std::atomic<bool> g_fw_dynamic_resolved[kFrameworkDynamicCount]{};
std::mutex g_dynamic_publish;

size_t class_slot(JNIEnv* env, const char* name) {
  if (!env || !name)
    return kFrameworkClassCount;
  for (size_t i = 0; i < kFrameworkClassCount; i++) {
    if (strcmp(kFrameworkClassNames[i], name) == 0)
      return i;
  }
  return kFrameworkClassCount;
}

// Resolve JNI descriptor of a Method's declaring class parameter/return type
// via java.lang.Class methods available on every supported API level.
bool class_name_to_descriptor(JNIEnv* env, jobject cls, char* out,
                              size_t out_size) {
  if (!env || !cls || out_size < 2)
    return false;
  jclass obj_cls = env->GetObjectClass(cls);
  if (!obj_cls)
    return false;
  jmethodID is_primitive =
      env->GetMethodID(obj_cls, "isPrimitive", "()Z");
  jmethodID get_name =
      env->GetMethodID(obj_cls, "getName", "()Ljava/lang/String;");
  jboolean primitive = JNI_FALSE;
  if (is_primitive) {
    primitive = env->CallBooleanMethod(cls, is_primitive);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      primitive = JNI_FALSE;
    }
  }
  jstring jname = get_name
                      ? static_cast<jstring>(
                            env->CallObjectMethod(cls, get_name))
                      : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    jname = nullptr;
  }
  char name[256] = {};
  bool ok = jname && jni_copy_string(env, jname, name, sizeof(name));
  if (jname)
    env->DeleteLocalRef(jname);
  env->DeleteLocalRef(obj_cls);
  if (!ok || !name[0])
    return false;
  if (primitive) {
    char c = 0;
    if (strcmp(name, "int") == 0) c = 'I';
    else if (strcmp(name, "boolean") == 0) c = 'Z';
    else if (strcmp(name, "byte") == 0) c = 'B';
    else if (strcmp(name, "char") == 0) c = 'C';
    else if (strcmp(name, "short") == 0) c = 'S';
    else if (strcmp(name, "long") == 0) c = 'J';
    else if (strcmp(name, "float") == 0) c = 'F';
    else if (strcmp(name, "double") == 0) c = 'D';
    else if (strcmp(name, "void") == 0) c = 'V';
    if (!c || out_size < 2)
      return false;
    out[0] = c;
    out[1] = '\0';
    return true;
  }
  for (char* p = name; *p; ++p)
    if (*p == '.')
      *p = '/';
  size_t len = strlen(name);
  // Class.getName() of an array already is a valid JNI descriptor; only
  // ordinary class names get wrapped in L...;
  if (name[0] == '[') {
    if (len + 1 > out_size)
      return false;
    memcpy(out, name, len + 1);
    return true;
  }
  if (len + 3 > out_size)
    return false;
  out[0] = 'L';
  memcpy(out + 1, name, len);
  out[len + 1] = ';';
  out[len + 2] = '\0';
  return true;
}

// Build "(<params>)<ret>" for a reflected java.lang.reflect.Method.
bool reflected_method_descriptor(JNIEnv* env, jobject method, char* out,
                                 size_t out_size, jint* count) {
  if (!env || !method || out_size < 4)
    return false;
  jclass method_cls = env->GetObjectClass(method);
  if (!method_cls)
    return false;
  jmethodID get_return =
      env->GetMethodID(method_cls, "getReturnType", "()Ljava/lang/Class;");
  jmethodID get_params =
      env->GetMethodID(method_cls, "getParameterTypes",
                       "()[Ljava/lang/Class;");
  jobject ret_cls =
      get_return ? env->CallObjectMethod(method, get_return) : nullptr;
  jobjectArray params =
      get_params ? static_cast<jobjectArray>(
                       env->CallObjectMethod(method, get_params))
                 : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    ret_cls = nullptr;
    params = nullptr;
  }
  bool ok = false;
  if (ret_cls && params && out_size > 4) {
    size_t pos = 0;
    out[pos++] = '(';
    jsize n = env->GetArrayLength(params);
    if (count) *count = n;
    for (jsize i = 0; i < n && pos + 2 < out_size; i++) {
      jobject p = env->GetObjectArrayElement(params, i);
      char desc[256] = {};
      bool pd = p && class_name_to_descriptor(env, p, desc, sizeof(desc));
      if (p)
        env->DeleteLocalRef(p);
      if (!pd) {
        pos = 0;
        break;
      }
      size_t dl = strlen(desc);
      if (pos + dl + 4 >= out_size) {
        pos = 0;
        break;
      }
      memcpy(out + pos, desc, dl);
      pos += dl;
    }
    if (pos > 0) {
      out[pos++] = ')';
      char rdesc[256] = {};
      if (class_name_to_descriptor(env, ret_cls, rdesc, sizeof(rdesc))) {
        size_t rl = strlen(rdesc);
        if (pos + rl + 1 <= out_size) {
          memcpy(out + pos, rdesc, rl);
          pos += rl;
          out[pos] = '\0';
          ok = true;
        }
      }
    }
    if (!ok && n >= 0)
      out[0] = '\0';
  }
  if (ret_cls)
    env->DeleteLocalRef(ret_cls);
  if (params)
    env->DeleteLocalRef(params);
  env->DeleteLocalRef(method_cls);
  return ok;
}

// FUN_00189aac / FUN_00189db0 / FUN_0018b660: resolve a method by class and
// name through Class.getDeclaredMethods.  Every candidate is validated
// against the declaring class, static/instance modifier, method name and the
// complete descriptor built from its parameter and return types before the
// JNI method ID is accepted.
bool resolve_dynamic_method_ex(JNIEnv* env, const char* class_name,
                               const char* method_name, jmethodID* out_method,
                               bool* out_static, char* out_descriptor,
                               size_t out_size, jint* count = nullptr) {
  if (out_method)
    *out_method = nullptr;
  if (out_static)
    *out_static = false;
  if (out_descriptor && out_size)
    out_descriptor[0] = '\0';
  if (!env || !class_name || !method_name || !*method_name)
    return false;
  jclass cls = framework_find_class(env, class_name);
  if (!cls)
    return false;
  jclass cls_cls = env->FindClass("java/lang/Class");
  if (!cls_cls) {
    env->ExceptionClear();
    return false;
  }
  jmethodID get_declared =
      env->GetMethodID(cls_cls, "getDeclaredMethods",
                       "()[Ljava/lang/reflect/Method;");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    get_declared = nullptr;
  }
  jobjectArray methods =
      get_declared
          ? static_cast<jobjectArray>(
                env->CallObjectMethod(cls, get_declared))
          : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    methods = nullptr;
  }
  jmethodID result = nullptr;
  bool result_static = false;
  char result_desc[256] = {};
  jclass method_cls = nullptr;
  jclass modifier_cls = nullptr;
  jmethodID get_name = nullptr;
  jmethodID get_modifiers = nullptr;
  jmethodID is_static_mod = nullptr;
  if (methods) {
    method_cls = env->FindClass("java/lang/reflect/Method");
    if (method_cls) {
      get_name =
          env->GetMethodID(method_cls, "getName", "()Ljava/lang/String;");
      get_modifiers =
          env->GetMethodID(method_cls, "getModifiers", "()I");
    }
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      get_name = nullptr;
      get_modifiers = nullptr;
    }
    modifier_cls = env->FindClass("java/lang/reflect/Modifier");
    if (modifier_cls) {
      is_static_mod = env->GetStaticMethodID(
          modifier_cls, "isStatic", "(I)Z");
    }
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      is_static_mod = nullptr;
    }
    jsize n = env->GetArrayLength(methods);
    for (jsize i = 0; i < n && !result; i++) {
      jobject m = env->GetObjectArrayElement(methods, i);
      if (!m)
        continue;
      jstring jname = get_name
                          ? static_cast<jstring>(
                                env->CallObjectMethod(m, get_name))
                          : nullptr;
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        jname = nullptr;
      }
      char name[128] = {};
      bool match = jname && jni_copy_string(env, jname, name, sizeof(name)) &&
                   strcmp(name, method_name) == 0;
      if (jname)
        env->DeleteLocalRef(jname);
      if (!match) {
        env->DeleteLocalRef(m);
        continue;
      }
      // Modifier validation: an unknown modifier must not be treated as an
      // instance method.
      bool static_flag = false;
      bool modifiers_ok = false;
      if (get_modifiers && is_static_mod) {
        jint modifiers = env->CallIntMethod(m, get_modifiers);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
        } else {
          jboolean st = env->CallStaticBooleanMethod(
              modifier_cls, is_static_mod, modifiers);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
          } else {
            static_flag = st == JNI_TRUE;
            modifiers_ok = true;
          }
        }
      }
      if (!modifiers_ok) {
        env->DeleteLocalRef(m);
        continue;
      }
      char desc[256] = {};
      if (!reflected_method_descriptor(env, m, desc, sizeof(desc), count)) {
        env->DeleteLocalRef(m);
        continue;
      }
      jmethodID mid = env->FromReflectedMethod(m);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        mid = nullptr;
      }
      if (!mid) {
        mid = static_flag
                  ? env->GetStaticMethodID(cls, method_name, desc)
                  : env->GetMethodID(cls, method_name, desc);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          mid = nullptr;
        }
      }
      if (mid) {
        result = mid;
        result_static = static_flag;
        snprintf(result_desc, sizeof(result_desc), "%s", desc);
      }
      env->DeleteLocalRef(m);
    }
    if (method_cls)
      env->DeleteLocalRef(method_cls);
    if (modifier_cls)
      env->DeleteLocalRef(modifier_cls);
    env->DeleteLocalRef(methods);
  }
  env->DeleteLocalRef(cls_cls);
  if (!result)
    return false;
  if (out_method)
    *out_method = result;
  if (out_static)
    *out_static = result_static;
  if (out_descriptor && out_size)
    snprintf(out_descriptor, out_size, "%s", result_desc);
  return true;
}

[[maybe_unused]] jmethodID resolve_dynamic_method(JNIEnv* env,
                                                  const char* class_name,
                                                  const char* method_name) {
  jmethodID mid = nullptr;
  if (!resolve_dynamic_method_ex(env, class_name, method_name, &mid, nullptr,
                                 nullptr, 0))
    return nullptr;
  return mid;
}

// Resolve outside the lock. Class loading can re-enter the engine.
// Publish the method ID, descriptor and arity together, exactly once.
const DynamicMethod* dynamic_seed(JNIEnv* env, size_t i) {
  if (!g_fw_dynamic_resolved[i].load(std::memory_order_acquire)) {
    const auto& seed = kFrameworkDynamicSeeds[i];
    DynamicMethod candidate{};
    candidate.name = seed.method_name;
    if (!resolve_dynamic_method_ex(env, seed.class_name, candidate.name, &candidate.id,
                                   &candidate.is_static, candidate.descriptor,
                                   sizeof(candidate.descriptor), &candidate.count))
      return nullptr;
    std::lock_guard lock(g_dynamic_publish);
    if (!g_fw_dynamic_resolved[i].load(std::memory_order_relaxed)) {
      g_fw_dynamic_methods[i] = candidate;
      g_fw_dynamic_resolved[i].store(true, std::memory_order_release);
    }
  }
  return &g_fw_dynamic_methods[i];
}

}  // namespace

// Dynamic method lookup result for callers that need the descriptor (for
// example to distinguish void from reference return types before invoking).
jmethodID framework_get_dynamic_method(JNIEnv* env, const char* class_name,
                                       const char* method_name,
                                       bool* out_static, char* out_descriptor,
                                       size_t out_size, jint* out_count) {
  if (out_count) *out_count = -1;
  if (out_static)
    *out_static = false;
  if (out_descriptor && out_size)
    out_descriptor[0] = '\0';
  if (!env || !class_name || !method_name)
    return nullptr;
  for (size_t i = 0; i < kFrameworkDynamicCount; i++) {
    const auto& d = kFrameworkDynamicSeeds[i];
    if (strcmp(d.class_name, class_name) != 0 ||
        strcmp(d.method_name, method_name) != 0)
      continue;
    const auto* method = dynamic_seed(env, i);
    if (!method) return nullptr;
    if (out_static) *out_static = method->is_static;
    if (out_count) *out_count = method->count;
    if (out_descriptor && out_size)
      snprintf(out_descriptor, out_size, "%s", method->descriptor);
    return method->id;
  }
  jmethodID mid = nullptr;
  bool is_static = false;
  char desc[256] = {};
  if (!resolve_dynamic_method_ex(env, class_name, method_name, &mid,
                                 &is_static, desc, sizeof(desc), out_count))
    return nullptr;
  if (out_static)
    *out_static = is_static;
  if (out_descriptor && out_size)
    snprintf(out_descriptor, out_size, "%s", desc);
  return mid;
}

// FUN_00181284 - FindClass + NewGlobalRef cached by class name.
jclass framework_find_class(JNIEnv* env, const char* name) {
  if (!env || !name)
    return nullptr;
  size_t slot = class_slot(env, name);
  if (slot == kFrameworkClassCount) {
    // Not part of the pre-seeded list: allocate one of the overflow slots so
    // repeated callers still share a global reference.
    size_t free_slot = kFrameworkExtraClassCount;
    for (size_t i = 0; i < kFrameworkExtraClassCount; i++) {
      if (g_fw_extra_classes[i] &&
          strcmp(g_fw_extra_names[i], name) == 0)
        return g_fw_extra_classes[i];
      if (!g_fw_extra_classes[i] && free_slot == kFrameworkExtraClassCount)
        free_slot = i;
    }
    if (free_slot == kFrameworkExtraClassCount) {
      // Table full: do not create an untracked GlobalRef that can never be
      // released.  Failed lookups return null and keep the slot table intact.
      return nullptr;
    }
    jclass local = env->FindClass(name);
    if (!local) {
      env->ExceptionClear();
      return nullptr;
    }
    jclass global = static_cast<jclass>(env->NewGlobalRef(local));
    env->DeleteLocalRef(local);
    if (!global) {
      env->ExceptionClear();
      return nullptr;
    }
    // Keep the name string alive in a static buffer (seeded names are
    // literals; overflow names are literals from callers in this library).
    g_fw_extra_names[free_slot] = name;
    g_fw_extra_classes[free_slot] = global;
    return global;
  }
  if (g_fw_classes[slot])
    return g_fw_classes[slot];
  jclass local = env->FindClass(name);
  if (!local) {
    env->ExceptionClear();
    return nullptr;
  }
  jclass global = static_cast<jclass>(env->NewGlobalRef(local));
  env->DeleteLocalRef(local);
  if (!global) {
    env->ExceptionClear();
    return nullptr;
  }
  g_fw_classes[slot] = global;
  return global;
}

// FUN_001861e8 / FUN_00186410 / FUN_00186304 / FUN_00186678.
jmethodID framework_get_method(JNIEnv* env, const char* class_name,
                               const char* name, const char* sig,
                               bool is_static, bool seed_only) {
  if (!env || !class_name || !name || !sig)
    return nullptr;
  for (size_t i = 0; i < kFrameworkMemberCount; i++) {
    const auto& s = kFrameworkMemberSeeds[i];
    bool static_flag = s.kind == kFwStaticMethod;
    if (s.kind == kFwMethod || s.kind == kFwStaticMethod) {
      const bool primary = strcmp(s.signature, sig) == 0;
      const bool fallback =
          s.fallback_signature && strcmp(s.fallback_signature, sig) == 0;
      if (static_flag == is_static &&
          strcmp(s.class_name, class_name) == 0 &&
          strcmp(s.member_name, name) == 0 && (primary || fallback)) {
        jmethodID* cached = primary ? &g_fw_members[i].method
                                    : &g_fw_members[i].fallback_method;
        if (*cached)
          return *cached;
        jclass cls = framework_find_class(env, class_name);
        if (!cls)
          return nullptr;
        jmethodID mid = is_static
                            ? env->GetStaticMethodID(cls, name, sig)
                            : env->GetMethodID(cls, name, sig);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          return nullptr;
        }
        *cached = mid;
        return mid;
      }
    }
  }
  if (seed_only)
    return nullptr;
  jclass cls = framework_find_class(env, class_name);
  if (!cls)
    return nullptr;
  jmethodID mid = is_static ? env->GetStaticMethodID(cls, name, sig)
                            : env->GetMethodID(cls, name, sig);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  return mid;
}

// FUN_00185eec / FUN_00186544 / FUN_00186008 / FUN_00186794 / FUN_00186124.
jfieldID framework_get_field(JNIEnv* env, const char* class_name,
                             const char* name, const char* sig, bool is_static) {
  if (!env || !class_name || !name || !sig)
    return nullptr;
  for (size_t i = 0; i < kFrameworkMemberCount; i++) {
    const auto& s = kFrameworkMemberSeeds[i];
    bool static_flag = s.kind == kFwStaticField;
    if (s.kind == kFwField || s.kind == kFwStaticField) {
      const bool primary_name = strcmp(s.member_name, name) == 0;
      const bool fallback_name =
          s.fallback_name && strcmp(s.fallback_name, name) == 0;
      const bool primary_sig = strcmp(s.signature, sig) == 0;
      const bool fallback_sig =
          s.fallback_signature && strcmp(s.fallback_signature, sig) == 0;
      if (static_flag == is_static &&
          strcmp(s.class_name, class_name) == 0 &&
          (primary_name || fallback_name) &&
          (primary_sig || (s.fallback_signature && fallback_sig))) {
        if (g_fw_members[i].field)
          return g_fw_members[i].field;
        jclass cls = framework_find_class(env, class_name);
        if (!cls)
          return nullptr;
        const char* try_names[2] = {s.member_name, s.fallback_name};
        const char* try_sigs[2] = {s.signature, s.fallback_signature};
        jfieldID fid = nullptr;
        for (int t = 0; t < 2 && !fid; t++) {
          const char* field_name = t == 0 ? try_names[0]
                                          : (s.fallback_name ? s.fallback_name : s.member_name);
          const char* field_sig = t == 0 ? try_sigs[0]
                                         : (s.fallback_signature ? s.fallback_signature : s.signature);
          if (!field_name || !field_sig) continue;
          fid = is_static ? env->GetStaticFieldID(cls, field_name, field_sig)
                          : env->GetFieldID(cls, field_name, field_sig);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            fid = nullptr;
          }
        }
        if (!fid)
          return nullptr;
        g_fw_members[i].field = fid;
        return fid;
      }
    }
  }
  jclass cls = framework_find_class(env, class_name);
  if (!cls)
    return nullptr;
  jfieldID fid = is_static ? env->GetStaticFieldID(cls, name, sig)
                           : env->GetFieldID(cls, name, sig);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  return fid;
}

// FUN_0017c9fc -> FUN_001816dc / FUN_00182460.  Called from
// enter_host_attach() once the engine runs in the host process.  Resolved
// entries are retained permanently; a later call after a partial result only
// retries the unresolved entries without duplicating global references.
namespace {

// Log unresolved classes/members in small batches so logcat line limits never
// truncate the diagnostic list.
void log_missing_framework_entries() {
  std::vector<std::string> missing;
  for (size_t i = 0; i < kFrameworkClassCount; i++)
    if (!g_fw_classes[i]) missing.emplace_back(kFrameworkClassNames[i]);
  for (size_t i = 0; i < kFrameworkMemberCount; i++) {
    const auto& s = kFrameworkMemberSeeds[i];
    const bool is_field = s.kind == kFwField || s.kind == kFwStaticField;
    const bool resolved =
        is_field ? g_fw_members[i].field != nullptr
                 : (g_fw_members[i].method != nullptr ||
                    g_fw_members[i].fallback_method != nullptr);
    if (resolved) continue;
    std::string item(s.class_name);
    item += "#";
    item += s.member_name;
    item += is_field ? ":" : "()";
    missing.push_back(std::move(item));
  }
  for (size_t i = 0; i < kFrameworkDynamicCount; i++) {
    if (!g_fw_dynamic_resolved[i]) {
      std::string item(kFrameworkDynamicSeeds[i].class_name);
      item += "#";
      item += kFrameworkDynamicSeeds[i].method_name;
      missing.push_back(std::move(item));
    }
  }
  // Log in small batches so logcat line limits never truncate the list.
  const size_t kBatch = 8;
  for (size_t base = 0; base < missing.size(); base += kBatch) {
    std::string batch;
    const size_t end = std::min(base + kBatch, missing.size());
    for (size_t i = base; i < end; ++i) {
      if (!batch.empty()) batch += ", ";
      batch += missing[i];
    }
    venture::log::warn("xrdroid", "Framework cache unresolved [{}/{}]: {}", base + 1,
                       missing.size(), batch);
  }
}

}  // namespace

void framework_cache_init(JNIEnv* env) {
  if (!env)
    return;
  std::lock_guard lock(g_fw_mutex);
  if (g_fw_complete.load(std::memory_order_relaxed))
    return;
  g_fw_initializing.store(true, std::memory_order_release);
  struct Reset {
    ~Reset() { g_fw_initializing.store(false, std::memory_order_release); }
  } reset;

  size_t classes_ok = 0;
  size_t stubs_ok = 0;
  size_t members_ok = 0;
  size_t dynamic_ok = 0;

  // 1) FUN_001816dc: resolve every framework class up front.
  for (size_t i = 0; i < kFrameworkClassCount; i++)
    if (g_fw_classes[i] || framework_find_class(env, kFrameworkClassNames[i]))
      ++classes_ok;

  for (size_t i = 0; i < kFrameworkDynamicStubCount; i++) {
    char stub[192];
    size_t out = 0;
    for (const char* p = kFrameworkDynamicStubs[i];
         *p && out + 8 < sizeof(stub); ++p)
      stub[out++] = (*p == '.') ? '/' : *p;
    if (out + 6 >= sizeof(stub))
      continue;
    memcpy(stub + out, "$Stub", 6);
    size_t slot = kFrameworkExtraClassCount;
    size_t free_slot = kFrameworkExtraClassCount;
    for (size_t k = 0; k < kFrameworkExtraClassCount; k++) {
      if (!g_fw_extra_classes[k]) {
        if (free_slot == kFrameworkExtraClassCount)
          free_slot = k;
        continue;
      }
      if (g_fw_extra_names[k] && strcmp(g_fw_extra_names[k], stub) == 0) {
        slot = k;
        break;
      }
    }
    if (slot == kFrameworkExtraClassCount) {
      if (free_slot == kFrameworkExtraClassCount)
        continue;
      jclass local = env->FindClass(stub);
      if (!local) {
        env->ExceptionClear();
        continue;
      }
      jclass global = static_cast<jclass>(env->NewGlobalRef(local));
      env->DeleteLocalRef(local);
      if (!global) {
        env->ExceptionClear();
        continue;
      }
      snprintf(g_fw_extra_storage[free_slot], sizeof(g_fw_extra_storage[free_slot]),
               "%s", stub);
      g_fw_extra_names[free_slot] = g_fw_extra_storage[free_slot];
      g_fw_extra_classes[free_slot] = global;
      slot = free_slot;
    }
    if (slot < kFrameworkExtraClassCount)
      ++stubs_ok;
  }

  // 2) FUN_00182460: resolve fields and methods.
  for (size_t i = 0; i < kFrameworkMemberCount; i++) {
    const auto& s = kFrameworkMemberSeeds[i];
    void* resolved = nullptr;
    if (s.kind == kFwField || s.kind == kFwStaticField) {
      if (!g_fw_members[i].field)
        g_fw_members[i].field =
            framework_get_field(env, s.class_name, s.member_name,
                                s.signature, s.kind == kFwStaticField);
      if (!g_fw_members[i].field && s.fallback_name)
        g_fw_members[i].field =
            framework_get_field(env, s.class_name, s.fallback_name,
                                s.fallback_signature ? s.fallback_signature
                                                     : s.signature,
                                s.kind == kFwStaticField);
      resolved = g_fw_members[i].field;
    } else {
      if (!g_fw_members[i].method)
        g_fw_members[i].method =
            framework_get_method(env, s.class_name, s.member_name,
                                 s.signature, s.kind == kFwStaticMethod, true);
      if (s.fallback_signature && !g_fw_members[i].fallback_method)
        g_fw_members[i].fallback_method =
            framework_get_method(env, s.class_name, s.member_name,
                                 s.fallback_signature,
                                 s.kind == kFwStaticMethod, true);
      resolved = g_fw_members[i].method
                     ? g_fw_members[i].method
                     : g_fw_members[i].fallback_method;
    }
    if (resolved)
      ++members_ok;
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }

  // 3) FUN_00189aac reflection based lookups.
  for (size_t i = 0; i < kFrameworkDynamicCount; i++) {
    if (dynamic_seed(env, i))
      ++dynamic_ok;
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }

  // 4) NC_STUB_SVC_ARGS uses cached java.lang.Integer.valueOf(int).
  if (!g_svc_args_class) {
    jclass local = env->FindClass("java/lang/Integer");
    if (local) {
      g_svc_args_class = static_cast<jclass>(env->NewGlobalRef(local));
      env->DeleteLocalRef(local);
      if (g_svc_args_class)
        g_svc_args_method = env->GetStaticMethodID(
            g_svc_args_class, "valueOf", "(I)Ljava/lang/Integer;");
    }
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }

  const bool complete = classes_ok == kFrameworkClassCount &&
                        stubs_ok == kFrameworkDynamicStubCount &&
                        members_ok == kFrameworkMemberCount &&
                        dynamic_ok == kFrameworkDynamicCount;
  if (!complete)
    log_missing_framework_entries();
  snprintf(g_fw_status, sizeof(g_fw_status),
           "%s classes=%zu/%zu stubs=%zu/%zu members=%zu/%zu dynamic=%zu/%zu",
           complete ? "ok" : "partial", classes_ok, kFrameworkClassCount,
           stubs_ok, kFrameworkDynamicStubCount, members_ok,
           kFrameworkMemberCount, dynamic_ok, kFrameworkDynamicCount);
  g_fw_complete.store(complete, std::memory_order_release);
  g_fw_ready.store(true, std::memory_order_release);
}

const char* framework_cache_status() {
  return g_fw_status[0] ? g_fw_status : "not_initialized";
}


}  // namespace desk
