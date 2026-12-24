// Host-side command implementations (prop/shell/logcat/dumpsys) and authorization.
//
// Part of the native platform JNI layer; module layout documented in
// platform_internal.h.

#include "platform_internal.h"
#include "engine_internal.h"

#include <cctype>

namespace desk {

// ---------------------------------------------------------------------------
// Target maps reader shared by nativeRealMaps and the host "realmaps" command.
// ---------------------------------------------------------------------------
bool real_maps_ci_find(const char* line, const char* needle) {
  if (!needle || !*needle)
    return true;
  size_t n = strlen(needle);
  for (const char* p = line; *p; ++p) {
    size_t i = 0;
    while (i < n && p[i] &&
           tolower(static_cast<unsigned char>(p[i])) ==
               tolower(static_cast<unsigned char>(needle[i])))
      ++i;
    if (i == n)
      return true;
  }
  return false;
}

std::string real_maps_by_target(const char* name, const char* needle) {
  int pid = 0;
  pthread_mutex_lock(&g_target_mutex);
  TargetSlot* slot = name && *name ? find_target_locked(name) : nullptr;
  if (slot)
    pid = slot->pid;
  pthread_mutex_unlock(&g_target_mutex);
  if (pid < 1)
    return "ERR 目标 pid 未知（重新 vopen 后再试）";
  char path[64];
  snprintf(path, sizeof(path), "/proc/%d/maps", pid);
  FILE* fp = fopen(path, "rb");
  if (!fp) {
    char message[160];
    snprintf(message, sizeof(message), "ERR 打不开 %s（errno=%d）", path, errno);
    return message;
  }
  std::string out;
  bool found = false;
  char line[4096];
  while (fgets(line, sizeof(line), fp)) {
    if (!real_maps_ci_find(line, needle))
      continue;
    size_t n = strlen(line);
    if (out.size() + n > 0x800000)
      break;
    out += line;
    found = true;
    if (out.size() > 0x400000)
      break;
  }
  fclose(fp);
  if (!found)
    return "ERR 读取 maps 失败";
  return out;
}

// ---------------------------------------------------------------------------
// Host "prop" command (0x1c1828): only debug.vdesk.* properties are visible.
// ---------------------------------------------------------------------------
std::string prop_command(const char* args) {
  const char* p = args ? args : "";
  while (*p == ' ' || *p == '\t')
    ++p;
  const char* sp = strchr(p, ' ');
  size_t verb_len = sp ? static_cast<size_t>(sp - p) : strlen(p);
  if (verb_len >= 16)
    return "ERR 用法: prop get <name> | prop set <name> <value>";
  char verb[16];
  memcpy(verb, p, verb_len);
  verb[verb_len] = '\0';
  const char* rest = sp ? sp + 1 : "";
  while (*rest == ' ' || *rest == '\t')
    ++rest;
  if (strcmp(verb, "get") == 0) {
    if (!*rest)
      return "ERR 用法: prop get <name>";
    if (strncmp(rest, "debug.vdesk.", 12) != 0)
      return "ERR 只允许 debug.vdesk.*";
    char value[92] = {};
    if (__system_property_get(rest, value) < 1)
      return "";
    return value;
  }
  if (strcmp(verb, "set") == 0) {
    const char* val = strchr(rest, ' ');
    if (!val || val == rest)
      return "ERR 用法: prop set <name> <value>";
    size_t name_len = static_cast<size_t>(val - rest);
    if (name_len >= 256)
      return "ERR 属性名过长";
    char name[260];
    memcpy(name, rest, name_len);
    name[name_len] = '\0';
    if (strncmp(name, "debug.vdesk.", 12) != 0)
      return "ERR 只允许 debug.vdesk.*";
    const char* value = val + 1;
    while (*value == ' ' || *value == '\t')
      ++value;
    int rc = __system_property_set(name, value);
    if (rc == 0)
      return "ok";
    char msg[160];
    snprintf(msg, sizeof(msg),
             "ERR set(%d)（应用 UID 无权写系统属性：bionic 属性区对 app 只读，需 "
             "root/system）",
             rc);
    return msg;
  }
  return "ERR 用法: prop get <name> | prop set <name> <value>";
}

// ---------------------------------------------------------------------------
// Host "shell" command (0x1c059c): argument-vector restricted shell.
// ---------------------------------------------------------------------------
bool shell_program_allowed(const char* name) {
  static const char* const kAllowed[] = {
      "grep",   "cut",  "sort",   "uniq",  "head", "tail",
      "wc",     "ls",   "stat",   "readlink", "sha256sum", "md5sum",
      "base64", "od",   "strings", "getprop", "ps", "find",
      "unzip",  "cat",
  };
  for (const char* allowed : kAllowed) {
    if (strcmp(allowed, name) == 0)
      return true;
  }
  return false;
}

// 0x1c1e04: runs argv[0] with argv, capturing combined stdout/stderr.
// Returns false only when pipe()/fork()/allocation failed (original NULL).
// On timeout the child is SIGKILLed, *timed_out is set, and whatever output
// was captured is still returned (the shell caller turns that into its error,
// logcat/dumpsys ignore the flag and keep the partial output).
bool run_subprocess(char* const argv[], const char* cwd, int timeout_ms,
                    std::string* out, bool* timed_out, int* out_exit_code) {
  if (out)
    out->clear();
  if (timed_out)
    *timed_out = false;
  int fds[2];
  if (pipe(fds) != 0)
    return false;
  pid_t pid = fork();
  if (pid < 0) {
    close(fds[0]);
    close(fds[1]);
    return false;
  }
  if (pid == 0) {
    dup2(fds[1], STDOUT_FILENO);
    dup2(fds[1], STDERR_FILENO);
    close(fds[0]);
    close(fds[1]);
    if (cwd && *cwd)
      chdir(cwd);
    execvp(argv[0], argv);
    _exit(127);
  }
  close(fds[1]);
  fcntl(fds[0], F_SETFL, O_NONBLOCK);
  std::string captured;
  char buf[0x2000];
  long long start = wall_clock_ms();
  long long deadline = start + timeout_ms;
  bool killed = false;
  for (;;) {
    long long now = wall_clock_ms();
    if (now >= deadline) {
      if (!killed) {
        kill(pid, SIGKILL);
        killed = true;
        if (timed_out)
          *timed_out = true;
        deadline = now + 300;
      } else {
        break;
      }
    }
    long long remain = deadline - now;
    struct pollfd pfd;
    pfd.fd = fds[0];
    pfd.events = POLLIN;
    pfd.revents = 0;
    int wait_ms = remain > 100 ? 100 : static_cast<int>(remain);
    if (wait_ms < 0)
      wait_ms = 0;
    int pr = poll(&pfd, 1, wait_ms);
    if (pr < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    if (pr == 0) {
      if (killed)
        break;
      continue;
    }
    ssize_t n = read(fds[0], buf, sizeof(buf));
    if (n > 0) {
      if (captured.size() < 0x40000) {
        size_t take = static_cast<size_t>(n);
        if (captured.size() + take > 0x40000)
          take = 0x40000 - captured.size();
        captured.append(buf, take);
      }
    } else if (n == 0) {
      break;
    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
      break;
    }
  }
  close(fds[0]);
  int status = 0;
  waitpid(pid, &status, 0);
  if (out_exit_code) {
    if (WIFEXITED(status))
      *out_exit_code = WEXITSTATUS(status);
    else {
      int sig = status & 0x7f;
      *out_exit_code = sig <= 1 ? -1 : sig + 0x80;
    }
  }
  if (captured.size() >= 0x40000)
    captured += "\n…(截断)";
  if (out)
    *out = captured;
  return true;
}

std::string shell_command(const char* args) {
  const char* text = args ? args : "";
  for (const char* p = text; *p; ++p) {
    if (strchr(";&|><$`\n", *p))
      return "ERR shell 不允许 shell 元字符/管道/重定向";
  }
  std::vector<std::string> parts;
  const char* p = text;
  while (*p) {
    while (*p == ' ' || *p == '\t')
      ++p;
    if (!*p)
      break;
    const char* start = p;
    while (*p && *p != ' ' && *p != '\t')
      ++p;
    if (parts.size() < 63)
      parts.emplace_back(start, static_cast<size_t>(p - start));
  }
  if (parts.empty())
    return "ERR 用法: shell <命令> [参数...]";
  if (!shell_program_allowed(parts[0].c_str())) {
    char msg[160];
    snprintf(msg, sizeof(msg), "ERR shell 命令不在白名单: %s",
             parts[0].c_str());
    return msg;
  }
  const std::string& prog = parts[0];
  char host_files[600] = {};
  if (!host_files_root(host_files, sizeof(host_files)))
    snprintf(host_files, sizeof(host_files), "/data/user/%d/files",
             static_cast<int>(real_uid() / 100000));
  char alias_files[400] = {};
  if (g_host_package[0])
    snprintf(alias_files, sizeof(alias_files), "/data/data/%s/files",
             g_host_package);
  for (size_t i = 1; i < parts.size(); ++i) {
    const std::string& arg = parts[i];
    if (!arg.empty() && arg[0] == '-') {
      if (prog == "find" &&
          (arg == "-exec" || arg == "-execdir" || arg == "-delete" ||
           arg == "-ok" || arg == "-fprint")) {
        char msg[200];
        snprintf(msg, sizeof(msg), "ERR shell find 该参数被禁用: %s",
                 arg.c_str());
        return msg;
      }
      if (prog == "unzip" && arg != "-l" && arg != "-p" && arg != "-Z")
        return "ERR shell unzip 仅允许 -l/-p/-Z";
      if (prog == "grep" && (arg == "-f" || arg == "--file"))
        return "ERR shell grep -f 被禁用";
    } else {
      if (arg.find("..") != std::string::npos)
        return "ERR shell 禁止 .. 路径";
      if (arg[0] == '/') {
        const size_t flen = strlen(host_files);
        bool inside = strncmp(arg.c_str(), host_files, flen) == 0 &&
                      (arg.size() == flen || arg[flen] == '/');
        if (!inside && alias_files[0]) {
          const size_t alen = strlen(alias_files);
          inside = strncmp(arg.c_str(), alias_files, alen) == 0 &&
                   (arg.size() == alen || arg[alen] == '/');
        }
        if (!inside) {
          char msg[400];
          snprintf(msg, sizeof(msg), "ERR shell 路径越界: %s", arg.c_str());
          return msg;
        }
      }
    }
  }
  std::vector<char*> argv;
  for (std::string& part : parts)
    argv.push_back(const_cast<char*>(part.c_str()));
  argv.push_back(nullptr);
  std::string out;
  bool timed_out = false;
  int exit_code = 0;
  if (!run_subprocess(argv.data(), host_files, 10000,
                      &out, &timed_out, &exit_code))
    return "ERR shell: fork/exec 失败";
  if (timed_out)
    return "ERR shell 超时（>10s）";
  if (exit_code == 0)
    return out;
  char prefix[64];
  snprintf(prefix, sizeof(prefix), "ERR shell exit=%d", exit_code);
  if (out.empty())
    return prefix;
  std::string result = prefix;
  result += '\n';
  result += out;
  return result;
}

// Host "logcat" command (0x1c0c88).
std::string logcat_command(const char* args) {
  const char* p = args ? args : "";
  while (*p == ' ' || *p == '\t')
    ++p;
  int count = 200;
  std::string buffer;
  std::string filter;
  static const char* const kBuffers[] = {"main", "system", "crash", "all",
                                         "events", "radio", "kernel"};
  bool have_buffer = false;
  const char* tok_end = p;
  while (*tok_end && *tok_end != ' ' && *tok_end != '\t')
    ++tok_end;
  size_t tok_len = static_cast<size_t>(tok_end - p);
  if (tok_len > 0 && tok_len < 16) {
    for (const char* name : kBuffers) {
      if (strlen(name) == tok_len && strncmp(p, name, tok_len) == 0) {
        buffer.assign(p, tok_len);
        have_buffer = true;
        p = tok_end;
        while (*p == ' ' || *p == '\t')
          ++p;
        break;
      }
    }
  }
  if (*p) {
    tok_end = p;
    while (*tok_end && *tok_end != ' ' && *tok_end != '\t')
      ++tok_end;
    bool numeric = tok_end > p;
    for (const char* q = p; q < tok_end; ++q) {
      if (*q < '0' || *q > '9') {
        numeric = false;
        break;
      }
    }
    if (numeric) {
      count = atoi(std::string(p, static_cast<size_t>(tok_end - p)).c_str());
      p = tok_end;
      while (*p == ' ' || *p == '\t')
        ++p;
      if (*p)
        filter.assign(p, strnlen(p, 255));
    } else {
      filter.assign(p, strnlen(p, 255));
    }
  }
  if (count < 1)
    count = 1;
  if (count > 2000)
    count = 2000;
  char count_buf[16];
  snprintf(count_buf, sizeof(count_buf), "%d", count);
  char arg0[] = "/system/bin/logcat";
  char arg1[] = "-d";
  char arg2[] = "-v";
  char arg3[] = "time";
  char arg4[] = "-b";
  char arg5[] = "-t";
  std::vector<char*> argv;
  argv.push_back(arg0);
  argv.push_back(arg1);
  argv.push_back(arg2);
  argv.push_back(arg3);
  if (have_buffer) {
    argv.push_back(arg4);
    argv.push_back(const_cast<char*>(buffer.c_str()));
  }
  argv.push_back(arg5);
  argv.push_back(count_buf);
  argv.push_back(nullptr);
  std::string out;
  bool timed_out = false;
  // 0x1c0c88 always uses a 5000 ms deadline for logcat.
  if (!run_subprocess(argv.data(), nullptr, 5000, &out, &timed_out,
                      nullptr))
    return "ERR logcat: fork/exec 失败";
  if (filter.empty())
    return out;
  std::string filtered;
  size_t pos = 0;
  while (pos <= out.size()) {
    size_t nl = out.find('\n', pos);
    if (nl == std::string::npos)
      nl = out.size();
    if (nl > pos) {
      std::string line = out.substr(pos, nl - pos);
      if (line.find(filter) != std::string::npos) {
        if (filtered.size() + line.size() + 1 > 0x3ffff)
          break;
        filtered += line;
        filtered += '\n';
      }
    }
    if (nl == out.size())
      break;
    pos = nl + 1;
  }
  return filtered;
}

// Host "dumpsys" command (0x1c14b8).
std::string dumpsys_command(const char* args) {
  const char* p = args ? args : "";
  while (*p == ' ' || *p == '\t')
    ++p;
  if (!*p)
    return "ERR 用法: dumpsys <服务> [参数]";
  static const char* const kServices[] = {
      "activity", "window", "meminfo", "package", "batterystats",
      "connectivity", "display", "power", "audio", "media.audio_flinger",
      "input", "input_method", "usagestats"};
  std::vector<std::string> parts;
  while (*p) {
    while (*p == ' ' || *p == '\t')
      ++p;
    if (!*p)
      break;
    const char* start = p;
    while (*p && *p != ' ' && *p != '\t')
      ++p;
    if (parts.size() < 30)
      parts.emplace_back(start, static_cast<size_t>(p - start));
  }
  if (parts.empty())
    return "ERR 用法: dumpsys <服务> [参数]";
  bool ok = false;
  for (const char* svc : kServices) {
    if (parts[0] == svc) {
      ok = true;
      break;
    }
  }
  if (!ok) {
    char msg[256];
    snprintf(msg, sizeof(msg), "ERR dumpsys 服务不在白名单: %s",
             parts[0].c_str());
    return msg;
  }
  char bin[] = "/system/bin/dumpsys";
  std::vector<char*> argv;
  argv.push_back(bin);
  for (std::string& part : parts)
    argv.push_back(const_cast<char*>(part.c_str()));
  argv.push_back(nullptr);
  std::string out;
  bool timed_out = false;
  if (!run_subprocess(argv.data(), nullptr, 5000, &out, &timed_out, nullptr))
    return "ERR dumpsys: fork/exec 失败";
  if (out.find("Permission Denial") != std::string::npos) {
    char msg[512];
    snprintf(msg, sizeof(msg),
             "ERR dumpsys %s 需要 android.permission.DUMP（普通机型应用 UID "
             "不可用）。替代：diag state / perf / logcat crash / prop get "
             "debug.vdesk.*",
             parts[0].c_str());
    return msg;
  }
  return out;
}

// Host command dispatcher (0x1c0284) for the subset handled natively here.
// Returns true and fills `out` when the command is handled.
bool host_command(const char* token, const char* command_text,
                  const char* target, const char* scope, std::string* out) {
  if (strcmp(token, "caps") == 0) {
    const char* args = command_text + strlen("caps");
    *out = build_catalog_json(args);
    return true;
  }
  if (strcmp(token, "session") == 0) {
    *out = build_session_json(scope, 10);
    return true;
  }
  if (strcmp(token, "sessionclear") == 0) {
    pthread_mutex_lock(&g_session_mutex);
    SessionState* state =
        get_or_create_session_locked(scope ? scope : "");
    clear_session_locked(state);
    pthread_mutex_unlock(&g_session_mutex);
    *out = "ok";
    return true;
  }
  if (strcmp(token, "realmaps") == 0) {
    if (!target || !*target) {
      *out = "ERR 没有选中目标（先 vopen 或用 target 指定）";
      return true;
    }
    const char* args = command_text + strlen("realmaps");
    while (*args == ' ' || *args == '\t')
      ++args;
    *out = real_maps_by_target(target, args);
    return true;
  }
  if (strcmp(token, "prop") == 0) {
    const char* args = command_text + strlen("prop");
    *out = prop_command(args);
    return true;
  }
  if (strcmp(token, "shell") == 0) {
    const char* args = command_text + strlen("shell");
    *out = shell_command(args);
    return true;
  }
  if (strcmp(token, "logcat") == 0) {
    const char* args = command_text + strlen("logcat");
    *out = logcat_command(args);
    return true;
  }
  if (strcmp(token, "dumpsys") == 0) {
    const char* args = command_text + strlen("dumpsys");
    *out = dumpsys_command(args);
    return true;
  }
  return false;
}

// 0x1c0100: host commands accepted by the native transport.
bool host_handled_token(const char* token) {
  if (!token)
    return false;
  static const char* const kHostHandled[] = {
      "caps", "session", "sessionclear", "prop", "realmaps",
      "shell", "logcat", "dumpsys",
  };
  for (const char* name : kHostHandled) {
    if (strcmp(name, token) == 0)
      return true;
  }
  return false;
}

// 0x1b2b38: capability class for a command token (0 observe, 1 act/admin,
// 2 privileged or engine-only).
int capability_class(const char* command) {
  char buf[128];
  char token[64];
  if (!command)
    return 2;
  snprintf(buf, sizeof(buf), "%s", command);
  extract_command(buf, token, sizeof(token));
  if (!token[0])
    return 2;
  if (in_list(kPrivilegedCommands,
              sizeof(kPrivilegedCommands) / sizeof(kPrivilegedCommands[0]),
              token) ||
      in_list(kEngineOnly, sizeof(kEngineOnly) / sizeof(kEngineOnly[0]),
              token))
    return 2;
  const char* group = group_of(token);
  if (strcmp(group, "observe") == 0)
    return 0;
  if (strcmp(group, "act") == 0 || strcmp(group, "admin") == 0)
    return 1;
  return 2;
}

bool is_engine_only_token(const char* token) {
  return token && *token &&
         in_list(kEngineOnly, sizeof(kEngineOnly) / sizeof(kEngineOnly[0]),
                 token);
}

// 0x1b8ac8: capability-level / dev-only authorization rules.
AuthResult compute_auth(const char* command, int level, bool vip, bool developer,
                        bool debug, bool verify) {
  char buf[256];
  char token[64];
  if (!command)
    command = "";
  snprintf(buf, sizeof(buf), "%s", command);
  extract_command(buf, token, sizeof(token));
  int capability = capability_class(buf);
  bool dev_only = is_engine_only_token(token);
  bool allow = false;
  const char* why = "";
  if (capability != 2) {
    allow = true;
  } else if (!dev_only) {
    if (level == 0) {
      why = "local-privileged";
    } else if (level == 1 && (vip || debug)) {
      allow = true;
      why = vip ? "pc-vip" : "pc-debug";
    } else if (level == 2 && debug) {
      allow = true;
      why = "debug-session";
    } else if (level == 3) {
      if (!vip) {
        if (!verify) {
          if (!debug) {
            why = "cloud-privileged";
          } else {
            why = "debug-session";
          }
          allow = debug;
        } else {
          allow = true;
          why = "cloud-token";
        }
      } else {
        allow = true;
        why = "cloud-vip";
      }
    } else if (level == 2) {
      why = "debug-session-required";
    } else {
      why = "privileged";
    }
  } else {
    if (level == 0) {
      why = "local-privileged";
    } else if (level == 3) {
      if (!developer) {
        if (!verify) {
          if (!debug) {
            why = "cloud-dev-privileged";
          } else {
            why = "debug-session";
          }
          allow = debug;
        } else {
          allow = true;
          why = "cloud-token";
        }
      } else {
        allow = true;
        why = "cloud-svip";
      }
    } else {
      if (!debug) {
        why = "dev-cloud-only";
      } else {
        why = "debug-session";
      }
      allow = debug;
    }
  }
  AuthResult r{allow, why};
  return r;
}


}  // namespace desk
