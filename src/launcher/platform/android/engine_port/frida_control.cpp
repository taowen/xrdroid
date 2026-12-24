// Frida Gadget control commands for the local executor.
//
// Part of the native platform JNI layer; module layout documented in
// platform_internal.h.

#include "platform_internal.h"
#include "engine_internal.h"

#include <string>

namespace desk {

// --- Frida Gadget control (0x1c4ccc / 0x1c52c4 / 0x1c55f8 / 0x1c57cc) ----
// Paths follow the configured host app data directory instead of the
// original com.vdesk package.
std::string host_files_dir() {
  char path[600] = {};
  if (host_files_root(path, sizeof(path)))
    return path;
  return "/data/user/" + std::to_string(real_uid() / 100000) + "/files";
}
std::string frida_dir_path() { return host_files_dir() + "/frida"; }
std::string frida_file_path(const char* leaf) {
  return leaf && *leaf ? frida_dir_path() + "/" + leaf : frida_dir_path();
}
std::string frida_lib_path() { return frida_file_path("libfrida-gadget.so"); }
std::string frida_config_path() {
  return frida_file_path("libfrida-gadget.config.so");
}
std::string frida_bootstrap_path() { return frida_file_path("bootstrap.js"); }
std::string frida_agent_path() { return frida_file_path("agent.js"); }
std::string frida_out_log_path() { return frida_file_path("out.log"); }

std::string bootstrap_js() {
  const std::string base = frida_dir_path();
  return "(function(){\n"
         "  var BASE=\"" + base + "\";\n" +
         "  var last=null;\n"
         "  var origLog=console.log;\n"
         "  function out(msg){\n"
         "    try{\n"
         "      var f=new File(BASE+\"/out.log\",\"a\");\n"
         "      f.write(JSON.stringify({t:Date.now(),msg:String(msg)})+\"\\n\");\n"
         "      f.flush();f.close();\n"
         "    }catch(e){}\n"
         "  }\n"
         "  try{\n"
         "    console.log=function(){\n"
         "      var a=[];for(var i=0;i<arguments.length;i++)a.push(String(arguments[i]));\n"
         "      try{origLog.apply(console,a);}catch(e){}\n"
         "      out(a.join(\" \"));\n"
         "    };\n"
         "  }catch(e){}\n"
         "  globalThis.vd_out=out;\n"
         "  globalThis.vd_reset=function(){try{Interceptor.detachAll();}catch(e){};last=null;out(\"reset\");};\n"
         "  function tick(){\n"
         "    try{\n"
         "      var f=new File(BASE+\"/agent.js\",\"r\");\n"
         "      var s=f.readText(4*1024*1024);f.close();\n"
         "      if(s!==last){\n"
         "        last=s;\n"
         "        if(s.length){out(\"load \"+s.length);try{(0,eval)(s);}catch(e){out(\"ERR \"+e);}}\n"
         "      }\n"
         "    }catch(e){}\n"
         "  }\n"
         "  setInterval(tick,300);\n"
         "  tick();\n"
         "})();\n";
}

// 0x1c54a8 - write a file atomically (temp + rename, mode 0600).
int frida_write_atomic(const char* path, const void* data, size_t len) {
  char tmp[512];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0)
    return -1;
  const char* p = static_cast<const char*>(data);
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(fd, p + off, len - off);
    if (n < 1) {
      close(fd);
      unlink(tmp);
      return -1;
    }
    off += static_cast<size_t>(n);
  }
  close(fd);
  if (rename(tmp, path) != 0) {
    unlink(tmp);
    return -1;
  }
  return 0;
}

// 0x1c4f64 - prepare the frida directory and Gadget configuration files.
// Returns 0 on success; on failure `err` receives the underlying reason.
int frida_prepare_files(int mode, char* err, size_t err_size) {
  const std::string files = host_files_dir();
  const std::string dir = frida_dir_path();
  if ((mkdir(files.c_str(), 0770) != 0 && errno != EEXIST) ||
      (mkdir(dir.c_str(), 0770) != 0 && errno != EEXIST)) {
    snprintf(err, err_size, "建目录失败 %s", dir.c_str());
    return -1;
  }
  const std::string config =
      mode == 2
          ? "{\"interaction\":{\"type\":\"script\",\"path\":\"" +
                frida_bootstrap_path() + "\"}}"
          : "{\"interaction\":{\"type\":\"listen\","
            "\"address\":\"127.0.0.1\",\"port\":27042,"
            "\"on_load\":\"resume\"}}";
  const std::string config_path = frida_config_path();
  if (frida_write_atomic(config_path.c_str(), config.data(), config.size()) != 0) {
    snprintf(err, err_size, "写 Gadget 配置失败");
    return -1;
  }
  if (mode == 2) {
    const std::string bootstrap = bootstrap_js();
    const std::string bootstrap_path = frida_bootstrap_path();
    if (frida_write_atomic(bootstrap_path.c_str(), bootstrap.data(),
                           bootstrap.size()) != 0) {
      snprintf(err, err_size, "写 bootstrap 失败");
      return -1;
    }
    const std::string agent_path = frida_agent_path();
    if (access(agent_path.c_str(), F_OK) != 0 &&
        frida_write_atomic(agent_path.c_str(), "", 0) != 0) {
      snprintf(err, err_size, "建 agent.js 失败");
      return -1;
    }
  }
  return 0;
}

int frida_load(int mode, char* out, size_t size) {
  pthread_mutex_lock(&g_executor_state.lock);
  if (g_executor_state.frida_loaded) {
    if (g_executor_state.frida_mode == mode) {
      snprintf(out, size, "ok frida gadget 已在进程内（%s 模式，%s）",
               mode == 2 ? "script" : "listen",
               g_executor_state.frida_lib);
      pthread_mutex_unlock(&g_executor_state.lock);
      return 0;
    }
    snprintf(out, size, "ERR 已按 %s 模式加载，切换模式需重启目标进程",
             g_executor_state.frida_mode == 2 ? "script" : "listen");
    pthread_mutex_unlock(&g_executor_state.lock);
    return -1;
  }
  char err[200] = {};
  if (frida_prepare_files(mode, err, sizeof(err)) != 0) {
    snprintf(out, size, "ERR frida: %s", err);
    pthread_mutex_unlock(&g_executor_state.lock);
    return -1;
  }
  const std::string lib = frida_lib_path();
  void* handle = dlopen(lib.c_str(), RTLD_NOW | RTLD_GLOBAL);
  if (!handle) {
    const char* e = dlerror();
    snprintf(out, size, "ERR frida gadget: %s", e ? e : "dlopen failed");
    pthread_mutex_unlock(&g_executor_state.lock);
    return -1;
  }
  g_executor_state.frida_loaded = 1;
  g_executor_state.frida_mode = mode;
  snprintf(g_executor_state.frida_lib, sizeof(g_executor_state.frida_lib),
           "%s", lib.c_str());
  snprintf(out, size,
           mode == 2
               ? "ok frida gadget loaded（script 模式；写 agent.js 热更新，"
                 "输出 frida out）"
               : "ok frida gadget loaded（listen 模式：127.0.0.1:27042，"
                 "不等待连接）");
  pthread_mutex_unlock(&g_executor_state.lock);
  return 0;
}

int frida_write_agent(const void* data, size_t len, char* out, size_t size) {
  pthread_mutex_lock(&g_executor_state.lock);
  if (!g_executor_state.frida_loaded || g_executor_state.frida_mode != 2) {
    snprintf(out, size, "ERR 需要先以 script 模式加载（frida script）");
    pthread_mutex_unlock(&g_executor_state.lock);
    return -1;
  }
  const std::string agent_path = frida_agent_path();
  if (frida_write_atomic(agent_path.c_str(), data, len) != 0) {
    snprintf(out, size, "ERR 写 agent.js 失败");
    pthread_mutex_unlock(&g_executor_state.lock);
    return -1;
  }
  snprintf(out, size,
           "ok 已写入 agent.js（%zu 字节），bootstrap 将热加载；输出用 frida "
           "out 查看",
           len);
  pthread_mutex_unlock(&g_executor_state.lock);
  return 0;
}

// 0x1c57cc - tail the last `lines` lines (1..2000) of frida/out.log.
int frida_tail_out(int lines, char* out, size_t size) {
  if (lines < 1)
    lines = 100;
  if (lines > 2000)
    lines = 2000;
  const std::string out_log = frida_out_log_path();
  int fd = open(out_log.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    snprintf(out, size, "（暂无输出：%s 不存在）", out_log.c_str());
    return 0;
  }
  off_t total = lseek(fd, 0, SEEK_END);
  if (total < 0) {
    close(fd);
    snprintf(out, size, "（暂无输出：%s 不存在）", out_log.c_str());
    return 0;
  }
  off_t start = total > 0x40000 ? total - 0x40000 : 0;
  size_t want = static_cast<size_t>(total - start);
  char* buf = static_cast<char*>(malloc(want + 1));
  if (!buf) {
    close(fd);
    snprintf(out, size, "ERR oom");
    return -1;
  }
  lseek(fd, start, SEEK_SET);
  size_t got = 0;
  while (got < want) {
    ssize_t n = read(fd, buf + got, want - got);
    if (n < 1)
      break;
    got += static_cast<size_t>(n);
  }
  close(fd);
  buf[got] = '\0';
  // Locate the tail containing the last `lines` newline-terminated lines.
  size_t pos = got;
  int seen = 0;
  size_t begin = 0;
  while (pos > 0) {
    --pos;
    if (buf[pos] == '\n') {
      if (seen >= lines) {
        begin = pos + 1;
        break;
      }
      ++seen;
    }
  }
  snprintf(out, size, "%s", buf + begin);
  free(buf);
  return static_cast<int>(strlen(out));
}

int executor_frida_command(const char* command, char* out, size_t size) {
  char buf[32768];
  snprintf(buf, sizeof(buf), "%s", command ? command : "");
  char* p = skip_spaces(buf);
  int rc = 0;
  if (strncmp(p, "jsfile ", 7) == 0) {
    const char* path = p + 7;
    if (!*path) {
      snprintf(out, size, "ERR 缺少脚本路径");
      return -1;
    }
    FILE* f = fopen(path, "rb");
    if (!f) {
      snprintf(out, size, "ERR 打不开脚本 %s", path);
      return -1;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 1 || sz > 0x400000) {
      fclose(f);
      snprintf(out, size, "ERR 脚本大小非法");
      return -1;
    }
    void* data = malloc(static_cast<size_t>(sz));
    if (!data) {
      fclose(f);
      snprintf(out, size, "ERR oom");
      return -1;
    }
    size_t n = fread(data, 1, static_cast<size_t>(sz), f);
    fclose(f);
    rc = frida_write_agent(data, n, out, size);
    free(data);
    return rc;
  }
  if (strncmp(p, "js ", 3) == 0) {
    const char* code = p + 3;
    return frida_write_agent(code, strlen(code), out, size);
  }
  if (strcmp(p, "script") == 0)
    return frida_load(2, out, size);
  if (strcmp(p, "status") == 0) {
    pthread_mutex_lock(&g_executor_state.lock);
    int loaded = g_executor_state.frida_loaded;
    int mode = g_executor_state.frida_mode;
    pthread_mutex_unlock(&g_executor_state.lock);
    const char* mode_name = mode == 2 ? "script" : (mode == 1 ? "listen" : "none");
    snprintf(out, size, "loaded=%d mode=%s", loaded, mode_name);
    return 0;
  }
  if (strncmp(p, "out", 3) == 0) {
    int n = atoi(p + 3);
    frida_tail_out(n, out, size);
    return 0;
  }
  return frida_load(1, out, size);
}

}  // namespace desk
