// NativeTransport JNI methods, binder callbacks and parcel helpers.
//
// Part of the native platform JNI layer; module layout documented in
// platform_internal.h.

#include "platform_internal.h"

namespace desk {

void append_text(char* buf, size_t size, size_t* length, const char* text) {
  if (!text)
    return;
  size_t n = strlen(text);
  if (*length + n + 1 > size)
    n = size - *length - 1;
  if (static_cast<int>(n) > 0) {
    memcpy(buf + *length, text, n);
    *length += n;
  }
  buf[*length] = '\0';
}

// ---------------------------------------------------------------------------
// JNI methods: com.sanbuff.ai.platform.NativeTransport
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// AIBinder class callbacks / parcel helpers shared by the transport and the
// agent capture path.
// ---------------------------------------------------------------------------
void* binder_class_on_create(void*) {
  return reinterpret_cast<void*>(1);
}

void binder_class_on_destroy(void*) {}

binder_status_t binder_class_on_transact(AIBinder*, transaction_code_t,
                                         const AParcel*, AParcel*) {
  return STATUS_UNKNOWN_TRANSACTION;
}

// 0x1ae24c / 0x19c408 - AParcel_readString allocator.  `length` includes the
// terminating NUL; -1 denotes a null string.
bool binder_parcel_string_alloc(void* data, int32_t length, char** buffer) {
  if (length < 0) {
    *static_cast<char**>(data) = nullptr;
    if (buffer)
      *buffer = nullptr;
    return true;
  }
  char* p = static_cast<char*>(malloc(static_cast<size_t>(length)));
  if (buffer)
    *buffer = p;
  if (!p)
    return false;
  *static_cast<char**>(data) = p;
  return true;
}

// 0x1ae340 - read a shared-memory reply: 24-byte header
//   u32 magic (0x44414456, bytes "VDAD"), u32 version (1),
//   u64 meta (low32 -> out_meta1, high32 -> out_meta2),
//   u64 length, payload bytes.
char* read_shared_reply(int fd, int32_t* out_meta1, int32_t* out_meta2) {
  size_t size = ASharedMemory_getSize(fd);
  if (size == 0) {
    struct stat st {};
    if (fstat(fd, &st) == 0 && st.st_size > 0)
      size = static_cast<size_t>(st.st_size);
  }
  if (size < 0x18)
    return nullptr;
  void* map = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
  if (map == MAP_FAILED)
    return nullptr;
  const uint64_t* words = static_cast<const uint64_t*>(map);
  const uint32_t magic = static_cast<uint32_t>(words[0] & 0xffffffffu);
  const uint32_t version = static_cast<uint32_t>(words[0] >> 32);
  const uint64_t meta = words[1];
  const uint64_t length = words[2] & 0xffffffffu;
  char* result = nullptr;
  if (magic == 0x44414456u && version == 1 && length + 0x18 <= size) {
    result = static_cast<char*>(malloc(static_cast<size_t>(length) + 1));
    if (result) {
      memcpy(result, static_cast<const char*>(map) + 0x18,
             static_cast<size_t>(length));
      result[length] = '\0';
    }
  }
  if (out_meta1)
    *out_meta1 = static_cast<int32_t>(meta & 0xffffffffu);
  if (out_meta2)
    *out_meta2 = static_cast<int32_t>(meta >> 32);
  munmap(map, size);
  return result;
}

// 0x1aeb8c - nativeSetExecutor(key, IBinder): convert the Java binder, check
// that it speaks com.vdesk.agent.IExecutor, then store it in the target slot
// (or clear the slot when the incoming binder is null / invalid).
void JNICALL transport_nativeSetExecutor(JNIEnv* env, jclass, jstring key,
                                         jobject binder) {
  std::string name = p_jstring(env, key);
  AIBinder* converted = nullptr;
  if (binder) {
    converted = AIBinder_fromJavaBinder(env, binder);
    if (converted) {
      static AIBinder_Class* executor_class = nullptr;
      if (!executor_class)
        executor_class = AIBinder_Class_define(
            "com.vdesk.agent.IExecutor", binder_class_on_create,
            binder_class_on_destroy, binder_class_on_transact);
      bool associated =
          executor_class &&
          AIBinder_associateClass(converted, executor_class);
      if (!associated) {
        static AIBinder_Class* fallback_class = nullptr;
        if (!fallback_class)
          fallback_class = AIBinder_Class_define(
              "", binder_class_on_create, binder_class_on_destroy,
              binder_class_on_transact);
        associated = fallback_class &&
                     AIBinder_associateClass(converted, fallback_class);
      }
      if (!associated) {
        AIBinder_decStrong(converted);
        converted = nullptr;
      }
    }
  }
  pthread_mutex_lock(&g_target_mutex);
  if (!name.empty()) {
    TargetSlot* slot = find_target_locked(name.c_str());
    if (!converted) {
      if (slot)
        release_target_slot_locked(slot);
    } else {
      if (!slot)
        slot = alloc_target_locked(name.c_str());
      if (slot) {
        if (slot->executor)
          AIBinder_decStrong(slot->executor);
        slot->executor = converted;
        slot->arena_size = 0;
        converted = nullptr;
        snprintf(g_last_target, sizeof(g_last_target), "%s", name.c_str());
      }
    }
  }
  pthread_mutex_unlock(&g_target_mutex);
  if (converted)
    AIBinder_decStrong(converted);
}

jstring JNICALL transport_nativeExecAs(JNIEnv* env, jclass cls, jstring key,
                                       jstring command, jint mode);

jstring JNICALL transport_nativeExec(JNIEnv* env, jclass cls, jstring key,
                                     jstring command) {
  return transport_nativeExecAs(env, cls, key, command, 0);
}

// 0x1aef18 - nativeExec / nativeExecAs wrapper around the engine target
// dispatch (0x1acd80).  `key` may be null (falls back to the last target).
jstring JNICALL transport_nativeExecAs(JNIEnv* env, jclass,
                                       jstring key, jstring command,
                                       jint mode) {
  if (!command)
    return nullptr;
  const char* key_utf = nullptr;
  if (key) {
    key_utf = env->GetStringUTFChars(key, nullptr);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      return nullptr;
    }
  }
  const char* cmd_utf = env->GetStringUTFChars(command, nullptr);
  if (!cmd_utf) {
    env->ExceptionClear();
    if (key_utf)
      env->ReleaseStringUTFChars(key, key_utf);
    return nullptr;
  }
  char* result = engine_target_dispatch(key_utf, cmd_utf,
                                        static_cast<int>(mode));
  env->ReleaseStringUTFChars(command, cmd_utf);
  if (key_utf)
    env->ReleaseStringUTFChars(key, key_utf);
  jstring out = nullptr;
  if (result) {
    out = env->NewStringUTF(result);
    if (env->ExceptionCheck())
      env->ExceptionClear();
    free(result);
  }
  return out;
}

void JNICALL transport_nativeSetTargetPid(JNIEnv* env, jclass, jstring key,
                                          jint pid) {
  std::string name = p_jstring(env, key);
  if (name.empty())
    return;
  pthread_mutex_lock(&g_target_mutex);
  TargetSlot* slot = find_target_locked(name.c_str());
  if (slot)
    slot->pid = static_cast<int>(pid);
  pthread_mutex_unlock(&g_target_mutex);
}

jstring JNICALL transport_nativeRealMaps(JNIEnv* env, jclass, jstring key,
                                         jstring filter) {
  std::string name = p_jstring(env, key);
  std::string needle = p_jstring(env, filter);
  std::string out = real_maps_by_target(name.c_str(), needle.c_str());
  return new_string(env, out.c_str());
}

jstring JNICALL transport_nativeListTargets(JNIEnv* env, jclass) {
  std::string buf = "[";
  bool first = true;
  pthread_mutex_lock(&g_target_mutex);
  for (const TargetSlot& slot : g_targets) {
    if (slot.name[0] == '\0' || slot.executor == nullptr)
      continue;
    // 0x1af348 bounds the JSON buffer to 0x558 bytes; stop before a quoted
    // name would exceed the same limit.
    size_t need = strlen(slot.name) + (first ? 2 : 3);
    if (buf.size() + need + 1 > 0x558)
      break;
    if (!first)
      buf += ',';
    first = false;
    buf += '"';
    buf += slot.name;
    buf += '"';
  }
  pthread_mutex_unlock(&g_target_mutex);
  buf += ']';
  return new_string(env, buf.c_str());
}

jintArray JNICALL transport_nativeProfileMetrics(JNIEnv* env, jclass,
                                                 jstring key) {
  jint values[3] = {0, 0, 0};
  std::string name = p_jstring(env, key);
  if (!name.empty()) {
    int width = 0, height = 0, density = 0;
    if (engine_profile_metrics(name.c_str(), &width, &height, &density) == 0) {
      values[0] = width;
      values[1] = height;
      values[2] = density;
    }
  }
  jintArray array = env->NewIntArray(3);
  if (array)
    env->SetIntArrayRegion(array, 0, 3, values);
  return array;
}

jstring JNICALL transport_nativeCatalogJson(JNIEnv* env, jclass, jstring name) {
  std::string scope = p_jstring(env, name);
  std::string json = build_catalog_json(name ? scope.c_str() : nullptr);
  return new_string(env, json.c_str());
}

jstring JNICALL transport_nativeCatalogToolsJson(JNIEnv* env, jclass) {
  std::string json = build_tools_json();
  return new_string(env, json.c_str());
}

jstring JNICALL transport_nativeCatalogGroup(JNIEnv* env, jclass, jstring cmd) {
  if (!cmd)
    return new_string(env, "other");
  std::string command = p_jstring(env, cmd);
  return new_string(env, group_of(command.c_str()));
}

jint JNICALL transport_nativeCapabilityLevel(JNIEnv* env, jclass,
                                             jstring command) {
  if (!command)
    return 2;
  std::string cmd = p_jstring(env, command);
  return capability_class(cmd.c_str());
}

jboolean JNICALL transport_nativeIsDeveloperOnly(JNIEnv* env, jclass,
                                                 jstring command) {
  if (!command)
    return JNI_FALSE;
  std::string cmd = p_jstring(env, command);
  return is_engine_only_token(cmd.c_str()) ? JNI_TRUE : JNI_FALSE;
}

void JNICALL transport_nativeSessionRecord(JNIEnv* env, jclass, jstring key,
                                           jstring target, jstring command,
                                           jboolean ok, jint bytes, jlong ms,
                                           jint depth) {
  std::string key_s = p_jstring(env, key);
  std::string target_s = p_jstring(env, target);
  std::string command_s = p_jstring(env, command);
  if (command_s.empty())
    return;
  pthread_mutex_lock(&g_session_mutex);
  SessionState* state = get_or_create_session_locked(key_s.c_str());
  if (state) {
    if (!target_s.empty())
      state->last_target = target_s;
    state->seq += 1;
    if (state->count == 256) {
      state->ring[state->head] = SessionRecord{};
      state->head = (state->head + 1) % 256;
      state->count -= 1;
    }
    int index = (state->head + state->count) % 256;
    SessionRecord& rec = state->ring[index];
    rec = SessionRecord{};
    rec.seq = state->seq;
    rec.ts = wall_clock_ms();
    rec.ms = ms < 0 ? 0 : static_cast<long long>(ms);
    rec.bytes = bytes < 0 ? 0 : static_cast<int>(bytes);
    rec.depth = static_cast<int>(depth);
    rec.ok = ok ? 1 : 0;
    rec.kind = command_s;
    rec.group = group_of(command_s.c_str());
    rec.target = target_s.empty() ? std::string() : target_s;
    state->count += 1;
  }
  pthread_mutex_unlock(&g_session_mutex);
}

jstring JNICALL transport_nativeSessionJson(JNIEnv* env, jclass, jstring key,
                                            jint limit) {
  std::string key_s = p_jstring(env, key);
  std::string json = build_session_json(key_s.c_str(), static_cast<int>(limit));
  if (json.empty())
    return nullptr;
  return new_string(env, json.c_str());
}

void JNICALL transport_nativeSessionClear(JNIEnv* env, jclass, jstring key) {
  std::string key_s = p_jstring(env, key);
  pthread_mutex_lock(&g_session_mutex);
  SessionState* state = get_or_create_session_locked(key_s.c_str());
  clear_session_locked(state);
  pthread_mutex_unlock(&g_session_mutex);
}

jstring JNICALL transport_nativeAuthCheck(JNIEnv* env, jclass, jstring command,
                                          jint level, jboolean vip,
                                          jboolean developer, jboolean debug,
                                          jboolean verify) {
  if (!command)
    return nullptr;
  std::string cmd = p_jstring(env, command);
  char token[64];
  extract_command(cmd.c_str(), token, sizeof(token));
  int capability = capability_class(cmd.c_str());
  bool dev = is_engine_only_token(cmd.c_str());
  AuthResult auth = compute_auth(cmd.c_str(), static_cast<int>(level),
                                 vip == JNI_TRUE, developer == JNI_TRUE,
                                 debug == JNI_TRUE, verify == JNI_TRUE);
  std::string out = "{";
  bool first = true;
  json_pair_bool(out, first, "allow", auth.allow);
  json_pair(out, first, "why", auth.why ? auth.why : "");
  json_pair_int(out, first, "level", capability);
  json_pair_bool(out, first, "dev", dev);
  out += '}';
  return new_string(env, out.c_str());
}

jstring JNICALL transport_nativeDispatch(JNIEnv* env, jclass, jstring command,
                                         jstring target, jint level,
                                         jboolean vip, jboolean developer,
                                         jboolean debug, jboolean verified,
                                         jstring scope) {
  std::string cmd = p_jstring(env, command);
  std::string target_s = p_jstring(env, target);
  std::string scope_s = p_jstring(env, scope);
  char token[64] = {};
  extract_command(cmd.c_str(), token, sizeof(token));
  const char* route = route_of_token(token);
  int capability = capability_class(cmd.c_str());
  bool dev = is_engine_only_token(cmd.c_str());

  auto respond = [&](const char* status, const std::string& out_value,
                     const char* route_value, const char* why) -> jstring {
    std::string out = "{";
    bool first = true;
    json_pair(out, first, "status", status);
    json_pair(out, first, "out", out_value.c_str());
    json_pair(out, first, "route", route_value ? route_value : "");
    json_pair(out, first, "why", why ? why : "");
    json_pair_int(out, first, "level", capability);
    json_pair_bool(out, first, "dev", dev);
    out += '}';
    return new_string(env, out.c_str());
  };

  if (strcmp(route, "unknown") == 0)
    return respond("denied", "", route, "unknown-command");

  bool is_target = strcmp(route, "target") == 0;
  bool host_ready = strcmp(route, "host") == 0 && host_handled_token(token);
  bool routable = is_target || host_ready;

  if (capability == 2 && routable) {
    if (level == 3 && !vip && !developer && !verified)
      return respond("need_token", "", route, "");
    AuthResult auth = compute_auth(cmd.c_str(), static_cast<int>(level),
                                   vip == JNI_TRUE, developer == JNI_TRUE,
                                   debug == JNI_TRUE, verified == JNI_TRUE);
    if (!auth.allow)
      return respond("denied", "", route, auth.why ? auth.why : "");
  }

  if (is_target) {
    std::string out;
    char* dispatched = engine_target_dispatch(
        target_s.c_str(), cmd.c_str(), static_cast<int>(level));
    if (dispatched) {
      out = dispatched;
      free(dispatched);
    }
    return respond("handled", out, "target", "");
  }
  if (host_ready) {
    std::string out;
    if (host_command(token, cmd.c_str(), target_s.c_str(), scope_s.c_str(),
                     &out))
      return respond("handled", out, "host", "");
  }
  return respond("deferred", "", route, "");
}

jstring JNICALL transport_nativeAgentPrompt(JNIEnv* env, jclass,
                                            jstring scenario) {
  if (!scenario)
    return nullptr;
  std::string value = p_jstring(env, scenario);
  if (value != "loop")
    return nullptr;
  return new_string(env, kAgentLoopPrompt);
}

jstring JNICALL transport_nativeActionCommand(JNIEnv* env, jclass,
                                              jstring kind,
                                              jstring arguments) {
  if (!kind)
    return nullptr;
  std::string k = p_jstring(env, kind);
  if (k.empty())
    return nullptr;
  const char* base = nullptr;
  bool append_args = false;
  if (k == "state") {
    base = "dump";
  } else if (k == "page") {
    base = "probe";
  } else if (k == "idle") {
    base = "waitidle";
    append_args = true;
  } else if (k == "js") {
    base = "js";
    append_args = true;
  } else {
    return nullptr;
  }
  std::string args = p_jstring(env, arguments);
  const char* p = args.c_str();
  while (*p == ' ' || *p == '\t')
    ++p;
  std::string result = base;
  if (append_args && *p) {
    result += ' ';
    result += p;
  }
  return new_string(env, result.c_str());
}

jint JNICALL transport_nativeCommandRole(JNIEnv* env, jclass,
                                         jstring command) {
  if (!command)
    return 0;
  std::string value = p_jstring(env, command);
  char token[64];
  extract_command(value.c_str(), token, sizeof(token));
  if (strcmp(token, "dump") == 0)
    return 1;
  if (strcmp(token, "js") == 0)
    return 2;
  return 0;
}

jboolean JNICALL transport_nativeMemorySkipped(JNIEnv* env, jclass,
                                               jstring command) {
  if (!command)
    return JNI_FALSE;
  std::string value = p_jstring(env, command);
  return in_list(kMemorySkipped,
                 sizeof(kMemorySkipped) / sizeof(kMemorySkipped[0]),
                 value.c_str())
             ? JNI_TRUE
             : JNI_FALSE;
}


}  // namespace desk
