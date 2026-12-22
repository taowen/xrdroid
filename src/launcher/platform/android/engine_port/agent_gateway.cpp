// AgentGateway TCP gateway server and JNI methods.
//
// Part of the native platform JNI layer; module layout documented in
// platform_internal.h.

#include "platform_internal.h"

namespace desk {

// ---------------------------------------------------------------------------
// AgentGateway TCP gateway (original 0x5d4a00 / 0x354b30 / 0x5d4c20)
// ---------------------------------------------------------------------------
pthread_mutex_t g_gateway_mutex = PTHREAD_MUTEX_INITIALIZER;
int g_gateway_running = 0;
int g_gateway_fd = -1;
char g_gateway_token[33] = {};
JavaVM* g_gateway_vm = nullptr;
jobject g_gateway_bridge = nullptr;
jmethodID g_gateway_handle = nullptr;

void make_gateway_token() {
  unsigned char raw[16];
  ssize_t got = -1;
  int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (fd >= 0) {
    got = read(fd, raw, sizeof(raw));
    close(fd);
  }
  if (got != static_cast<ssize_t>(sizeof(raw))) {
    for (unsigned char& byte : raw)
      byte = static_cast<unsigned char>(rand());
  }
  static const char kHex[] = "0123456789abcdef";
  for (int i = 0; i < 16; ++i) {
    g_gateway_token[i * 2] = kHex[raw[i] >> 4];
    g_gateway_token[i * 2 + 1] = kHex[raw[i] & 0xf];
  }
  g_gateway_token[32] = '\0';
}

bool gateway_send_all(int fd, const char* data, size_t len) {
  size_t off = 0;
  while (off < len) {
    ssize_t n = send(fd, data + off, len - off, MSG_NOSIGNAL);
    if (n <= 0) {
      if (n < 0 && errno == EINTR)
        continue;
      return false;
    }
    off += static_cast<size_t>(n);
  }
  return true;
}

bool gateway_send_response(int fd, int status, const char* body,
                           bool keep_alive) {
  size_t blen = body ? strlen(body) : 0;
  char header[512];
  int n = 0;
  if (status == 401) {
    // 0x1b0120 unauthorized reply has no Content-Type header and closes.
    n = snprintf(header, sizeof(header),
                 "HTTP/1.1 401 Unauthorized\r\nContent-Length: %zu\r\n"
                 "Connection: close\r\n\r\n",
                 blen);
  } else {
    n = snprintf(header, sizeof(header),
                 "HTTP/1.1 200 OK\r\n"
                 "Content-Type: text/plain; charset=utf-8\r\n"
                 "Content-Length: %zu\r\nConnection: keep-alive\r\n\r\n",
                 blen);
  }
  if (n <= 0 || static_cast<size_t>(n) >= sizeof(header))
    return false;
  return gateway_send_all(fd, header, static_cast<size_t>(n)) &&
         (blen == 0 || gateway_send_all(fd, body, blen));
}

bool gateway_header_value(const std::string& headers, const char* name,
                          char* out, size_t out_size) {
  if (!out || out_size == 0)
    return false;
  out[0] = '\0';
  size_t name_len = strlen(name);
  size_t pos = headers.find("\r\n");
  if (pos == std::string::npos)
    return false;
  pos += 2;
  while (pos < headers.size()) {
    size_t end = headers.find("\r\n", pos);
    if (end == std::string::npos || end == pos)
      return false;
    if (end - pos > name_len && headers[pos + name_len] == ':' &&
        strncasecmp(headers.c_str() + pos, name, name_len) == 0) {
      size_t value_pos = pos + name_len + 1;
      while (value_pos < end &&
             (headers[value_pos] == ' ' || headers[value_pos] == '\t'))
        ++value_pos;
      size_t value_len = end - value_pos;
      if (out_size <= value_len)
        value_len = out_size - 1;
      memcpy(out, headers.data() + value_pos, value_len);
      out[value_len] = '\0';
      return true;
    }
    pos = end + 2;
  }
  return false;
}

// 0x1b0618 - read one HTTP request with X-Agent-Token authentication.
// Returns 0 (ok), -2 (unauthorized), -1 (I/O or malformed).  Method and path
// are bounded by the caller's 8/256 byte buffers; Content-Length is parsed
// through a 32-byte value buffer with atol(), capped at 4 MiB, and a partial
// body on peer shutdown is accepted with its actual length.
int gateway_read_request(int fd, std::string* buffer, std::string* method,
                         std::string* path, std::string* body) {
  std::string raw;
  size_t header_end = std::string::npos;
  for (;;) {
    if (raw.size() > 0x1fff)
      return -1;
    char tmp[0x2000];
    size_t want = 0x2000 - raw.size();
    ssize_t n = read(fd, tmp, want);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return -1;
    }
    if (n < 1)
      return -1;
    raw.append(tmp, static_cast<size_t>(n));
    header_end = raw.find("\r\n\r\n");
    if (header_end != std::string::npos)
      break;
  }
  size_t sp1 = raw.find(' ');
  if (sp1 == std::string::npos)
    return -1;
  if (sp1 >= 8)
    return -1;
  size_t sp2 = raw.find(' ', sp1 + 1);
  if (sp2 == std::string::npos)
    return -1;
  size_t path_len = sp2 - (sp1 + 1);
  if (path_len >= 256)
    return -1;
  *method = raw.substr(0, sp1);
  *path = raw.substr(sp1 + 1, path_len);
  std::string headers = raw.substr(0, header_end);
  char token_value[80];
  if (!gateway_header_value(headers, "X-Agent-Token", token_value,
                            sizeof(token_value)) ||
      strcmp(token_value, g_gateway_token) != 0)
    return -2;
  char length_value[32];
  long content_length = 0;
  if (gateway_header_value(headers, "Content-Length", length_value,
                           sizeof(length_value)))
    content_length = atol(length_value);
  if (content_length < 0 || content_length > 0x400000)
    return -1;
  size_t body_start = header_end + 4;
  size_t available = raw.size() > body_start ? raw.size() - body_start : 0;
  size_t take = available < static_cast<size_t>(content_length)
                    ? available
                    : static_cast<size_t>(content_length);
  std::string result(raw.data() + body_start, take);
  while (result.size() < static_cast<size_t>(content_length)) {
    size_t remaining = static_cast<size_t>(content_length) - result.size();
    char tmp[0x2000];
    size_t chunk = remaining < sizeof(tmp) ? remaining : sizeof(tmp);
    ssize_t n = read(fd, tmp, chunk);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    if (n < 1)
      break;
    result.append(tmp, static_cast<size_t>(n));
  }
  *body = result;
  buffer->clear();
  return 0;
}

bool json_find_string(const std::string& json, const char* key,
                      std::string* out) {
  std::string needle = "\"";
  needle += key;
  needle += "\"";
  size_t pos = json.find(needle);
  if (pos == std::string::npos)
    return false;
  pos = json.find(':', pos + needle.size());
  if (pos == std::string::npos)
    return false;
  ++pos;
  while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' ||
                               json[pos] == '\n' || json[pos] == '\r'))
    ++pos;
  if (pos >= json.size() || json[pos] != '"')
    return false;
  ++pos;
  std::string value;
  while (pos < json.size()) {
    char ch = json[pos++];
    if (ch == '"')
      break;
    if (ch == '\\' && pos < json.size()) {
      char esc = json[pos++];
      switch (esc) {
        case '"': value += '"'; break;
        case '\\': value += '\\'; break;
        case '/': value += '/'; break;
        case 'b': value += '\b'; break;
        case 'f': value += '\f'; break;
        case 'n': value += '\n'; break;
        case 'r': value += '\r'; break;
        case 't': value += '\t'; break;
        case 'u': {
          if (pos + 4 <= json.size()) {
            unsigned cp = 0;
            for (int i = 0; i < 4; ++i) {
              char h = json[pos + i];
              cp <<= 4;
              if (h >= '0' && h <= '9')
                cp |= static_cast<unsigned>(h - '0');
              else if (h >= 'a' && h <= 'f')
                cp |= static_cast<unsigned>(h - 'a' + 10);
              else if (h >= 'A' && h <= 'F')
                cp |= static_cast<unsigned>(h - 'A' + 10);
            }
            pos += 4;
            if (cp < 0x80) {
              value += static_cast<char>(cp);
            } else if (cp < 0x800) {
              value += static_cast<char>(0xc0 | (cp >> 6));
              value += static_cast<char>(0x80 | (cp & 0x3f));
            } else {
              value += static_cast<char>(0xe0 | (cp >> 12));
              value += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
              value += static_cast<char>(0x80 | (cp & 0x3f));
            }
          }
          break;
        }
        default:
          value += esc;
          break;
      }
    } else {
      value += ch;
    }
  }
  *out = value;
  return true;
}

// FUN_001b19f8 - call AgentHostBridge.handle(verb, path, body) through JNI.
std::string gateway_bridge_call(const char* verb, const char* path,
                                const char* body) {
  pthread_mutex_lock(&g_gateway_mutex);
  JavaVM* vm = g_gateway_vm;
  jobject global_bridge = g_gateway_bridge;
  jmethodID handle = g_gateway_handle;
  if (!vm || !global_bridge || !handle) {
    pthread_mutex_unlock(&g_gateway_mutex);
    return "ERR bridge not ready";
  }
  jobject local_bridge = nullptr;
  JNIEnv* env = nullptr;
  bool attached = false;
  bool attach_failed = false;
  if (vm) {
    jint rc = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (rc == JNI_EDETACHED) {
      if (vm->AttachCurrentThread(&env, nullptr) == JNI_OK && env)
        attached = true;
      else
        attach_failed = true;
    } else if (rc != JNI_OK) {
      env = nullptr;
    }
    if (env && global_bridge)
      local_bridge = env->NewLocalRef(global_bridge);
  }
  pthread_mutex_unlock(&g_gateway_mutex);
  if (attach_failed)
    return "ERR attach";
  if (!env)
    return "ERR jnienv";
  if (!local_bridge) {
    if (attached)
      vm->DetachCurrentThread();
    return "ERR bridge not ready";
  }
  std::string result = "ERR bridge exception";
  jstring jverb = env->NewStringUTF(verb);
  jstring jpath = env->NewStringUTF(path);
  jstring jbody = env->NewStringUTF(body ? body : "");
  jobject reply = nullptr;
  if (jverb && jpath && jbody)
    reply = env->CallObjectMethod(local_bridge, handle, jverb, jpath, jbody);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    reply = nullptr;
    result = "ERR bridge exception";
  } else if (!reply) {
    result = "ERR null";
  } else {
    const char* utf =
        env->GetStringUTFChars(static_cast<jstring>(reply), nullptr);
    if (!utf) {
      env->ExceptionClear();
      result = "ERR null";
    } else {
      result = utf;
      env->ReleaseStringUTFChars(static_cast<jstring>(reply), utf);
    }
    env->DeleteLocalRef(reply);
  }
  if (jverb)
    env->DeleteLocalRef(jverb);
  if (jpath)
    env->DeleteLocalRef(jpath);
  if (jbody)
    env->DeleteLocalRef(jbody);
  env->DeleteLocalRef(local_bridge);
  if (attached)
    vm->DetachCurrentThread();
  return result;
}

void* gateway_connection_thread(void* arg) {
  int fd = static_cast<int>(reinterpret_cast<intptr_t>(arg));
  std::string buffer;
  for (;;) {
    std::string method, path, body;
    int rc = gateway_read_request(fd, &buffer, &method, &path, &body);
    if (rc == -2) {
      gateway_send_response(fd, 401, "ERR unauthorized", false);
      break;
    }
    if (rc != 0)
      break;
    std::string response;
    if (method == "POST" && path == "/exec") {
      std::string target, command, caller;
      json_find_string(body, "target", &target);
      json_find_string(body, "cmd", &command);
      if (!json_find_string(body, "caller", &caller) || caller.empty())
        caller = "local";
      int level = 0;
      if (caller == "pc")
        level = 1;
      else if (caller == "debug")
        level = 2;
      else if (caller == "cloud")
        level = 3;
      char* result = engine_target_dispatch(target.c_str(), command.c_str(),
                                            level);
      response = result ? result : "ERR null";
      free(result);
    } else if (method == "POST" &&
               (path.rfind("/host", 0) == 0 ||
                path.rfind("/artifact", 0) == 0 ||
                path.rfind("/instr", 0) == 0)) {
      response = gateway_bridge_call("POST", path.c_str(), body.c_str());
    } else if (method == "GET" &&
               (path.rfind("/targets", 0) == 0 ||
                path.rfind("/foreground", 0) == 0 ||
                path.rfind("/profile", 0) == 0 ||
                path.rfind("/caps", 0) == 0 ||
                path.rfind("/instr/progress", 0) == 0)) {
      response = gateway_bridge_call("GET", path.c_str(), "");
    } else {
      response = "ERR not found";
    }
    if (!gateway_send_response(fd, 200, response.c_str(), true))
      break;
  }
  close(fd);
  return nullptr;
}

void* gateway_accept_thread(void*) {
  for (;;) {
    pthread_mutex_lock(&g_gateway_mutex);
    int fd = g_gateway_fd;
    int running = g_gateway_running;
    pthread_mutex_unlock(&g_gateway_mutex);
    if (!running || fd < 0)
      return nullptr;
    int client = accept(fd, nullptr, nullptr);
    if (client < 0) {
      if (errno == EINTR)
        continue;
      return nullptr;
    }
    pthread_t worker;
    if (pthread_create(&worker, nullptr, gateway_connection_thread,
                       reinterpret_cast<void*>(static_cast<intptr_t>(client))) == 0) {
      pthread_detach(worker);
    } else {
      close(client);
    }
  }
}


// ---------------------------------------------------------------------------
// JNI methods: com.sanbuff.ai.platform.AgentGateway
// ---------------------------------------------------------------------------
jint JNICALL gateway_nativeStart(JNIEnv* env, jclass, jstring path,
                                 jobject bridge) {
  if (!env)
    return 0;
  pthread_mutex_lock(&g_gateway_mutex);
  if (g_gateway_running) {
    pthread_mutex_unlock(&g_gateway_mutex);
    return 0;
  }
  JavaVM* vm = nullptr;
  if (env->GetJavaVM(&vm) != JNI_OK || !vm) {
    pthread_mutex_unlock(&g_gateway_mutex);
    return 0;
  }
  jobject bridge_global = nullptr;
  jmethodID handle = nullptr;
  if (bridge) {
    jclass bridge_cls = env->GetObjectClass(bridge);
    if (bridge_cls) {
      handle = env->GetMethodID(
          bridge_cls, "handle",
          "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)"
          "Ljava/lang/String;");
      env->DeleteLocalRef(bridge_cls);
    }
    if (env->ExceptionCheck() || !handle) {
      env->ExceptionClear();
      pthread_mutex_unlock(&g_gateway_mutex);
      return 0;
    }
    bridge_global = env->NewGlobalRef(bridge);
    if (!bridge_global) {
      pthread_mutex_unlock(&g_gateway_mutex);
      return 0;
    }
  } else {
    pthread_mutex_unlock(&g_gateway_mutex);
    return 0;
  }
  make_gateway_token();
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    env->DeleteGlobalRef(bridge_global);
    pthread_mutex_unlock(&g_gateway_mutex);
    return 0;
  }
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
      listen(fd, 16) != 0) {
    close(fd);
    env->DeleteGlobalRef(bridge_global);
    pthread_mutex_unlock(&g_gateway_mutex);
    return 0;
  }
  socklen_t len = sizeof(addr);
  if (getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
    close(fd);
    env->DeleteGlobalRef(bridge_global);
    pthread_mutex_unlock(&g_gateway_mutex);
    return 0;
  }
  int port = ntohs(addr.sin_port);
  char path_buf[512];
  path_buf[0] = '\0';
  jstring_to_buf(env, path, path_buf, sizeof(path_buf));
  bool wrote = false;
  if (path_buf[0]) {
    FILE* fp = fopen(path_buf, "w");
    if (fp) {
      fprintf(fp, "port=%d\ntoken=%s\n", port, g_gateway_token);
      fclose(fp);
      chmod(path_buf, 0600);
      wrote = true;
    }
  }
  if (!wrote) {
    close(fd);
    env->DeleteGlobalRef(bridge_global);
    pthread_mutex_unlock(&g_gateway_mutex);
    return 0;
  }
  jobject old_bridge = g_gateway_bridge;
  g_gateway_vm = vm;
  g_gateway_bridge = bridge_global;
  g_gateway_handle = handle;
  g_gateway_fd = fd;
  g_gateway_running = 1;
  pthread_t thread;
  if (pthread_create(&thread, nullptr, gateway_accept_thread, nullptr) == 0)
    pthread_detach(thread);
  pthread_mutex_unlock(&g_gateway_mutex);
  if (old_bridge)
    env->DeleteGlobalRef(old_bridge);
  return port;
}

void JNICALL gateway_nativeStop(JNIEnv*, jclass) {
  pthread_mutex_lock(&g_gateway_mutex);
  g_gateway_running = 0;
  if (g_gateway_fd >= 0) {
    close(g_gateway_fd);
    g_gateway_fd = -1;
  }
  pthread_mutex_unlock(&g_gateway_mutex);
}

jint JNICALL gateway_nativeRunning(JNIEnv*, jclass) {
  pthread_mutex_lock(&g_gateway_mutex);
  int running = g_gateway_running ? 1 : 0;
  pthread_mutex_unlock(&g_gateway_mutex);
  return running;
}

}  // namespace desk
