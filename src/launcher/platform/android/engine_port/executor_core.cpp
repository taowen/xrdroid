// Local IExecutor binder: request dispatch, cap/binderhook/crashcap/stats.
//
// Part of the native platform JNI layer; module layout documented in
// platform_internal.h.

#include "platform_internal.h"
#include "engine_internal.h"

namespace desk {

// ---------------------------------------------------------------------------
// Local IExecutor binder (0x19b178) handed to the virtual agent hub so the
// target process can call back into this process.
// ---------------------------------------------------------------------------
// 0x19c2c0 - executor reply layout: version, status, code, fd, optional text.
void executor_write_reply(AParcel* out, int32_t status, int32_t code,
                          int32_t fd, const char* text) {
  AParcel_writeInt32(out, 0);
  AParcel_writeInt32(out, status);
  AParcel_writeInt32(out, code);
  AParcel_writeParcelFileDescriptor(out, fd < 0 ? -1 : fd);
  if (fd < 0) {
    if (!text)
      AParcel_writeString(out, nullptr, -1);
    else
      AParcel_writeString(out, text, static_cast<int32_t>(strlen(text)));
  }
}

// 0x19b288 - host-side executor transaction handler.
//
// Opcode layout matches the original IExecutor service (transaction code 1..):
//   ping (0) answers locally; dump/click/type/back/batch/swipe/js/waitidle,
//   webspoof/focus/luaskill/shot/shotpx/lua/ready/fpdump create an AgentMain
//   request (8-slot mailbox, state 1 -> 2 -> 3), post it to the main looper
//   through AgentMain.post and wait up to 3 s for the result.  WebView JS and
//   PixelCopy screenshots complete asynchronously via nativeJsResult /
//   nativeShotResult.  cap/dumps/bindhook/crashcap/stats/frida/suicide are
//   handled inside this process.

int dump_cache_command(const char* command, char* out, size_t size);

ExecutorState g_executor_state = {PTHREAD_MUTEX_INITIALIZER, 0, 0, 0, {},
                                  0, 0, {}, 0};

char* skip_spaces(char* p) {
  while (p && *p == ' ')
    ++p;
  return p;
}

// 0x19c8e4/0x19c4fc/0x19d000 - create a request slot, post it to AgentMain,
// and wait for completion (3000 ms).  The result is written as the executor
// reply parcel (status, code, fd, text).
void executor_call_agent(int code, int arg_a, int arg_b, int arg_c,
                         const char* text, AParcel* out) {
  bool attached = false;
  JNIEnv* env = attach_current_env(&attached);
  if (!env) {
    executor_write_reply(out, -1, 0, -1, "no JNIEnv");
    return;
  }
  long id = -1;
  pthread_mutex_lock(&g_request_mutex);
  id = request_create_locked(code, arg_a, arg_b, arg_c, text);
  pthread_mutex_unlock(&g_request_mutex);
  if (id < 0) {
    detach_current_env(attached);
    executor_write_reply(out, static_cast<int32_t>(id), 0, -1, "busy");
    return;
  }
  bool posted = false;
  jclass cls = g_agent_main_class;
  jmethodID post = g_agent_main_post;
  if ((!cls || !post) && !env->ExceptionCheck()) {
    jclass local = env->FindClass("com/sanbuff/virtual/AgentMain");
    if (local) {
      cls = local;
      post = env->GetStaticMethodID(local, "post", "(J)V");
    }
  }
  if (cls && post) {
    env->CallStaticVoidMethod(cls, post, static_cast<jlong>(id));
    posted = !env->ExceptionCheck();
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }
  if (env->ExceptionCheck())
    env->ExceptionClear();
  detach_current_env(attached);
  if (!posted) {
    pthread_mutex_lock(&g_request_mutex);
    RequestSlot* slot = find_request_locked(id);
    if (slot)
      clear_request_slot_locked(slot);
    pthread_mutex_unlock(&g_request_mutex);
    executor_write_reply(out, -1, 0, -1, "post 主线程失败");
    return;
  }
  int status = -1, rcode = 0, fd = -1;
  char* rtext = nullptr;
  request_wait(id, 3000, &status, &rcode, &fd, &rtext);
  executor_write_reply(out, status, rcode, fd, rtext);
  if (fd >= 0)
    close(fd);
  free(rtext);
}

// --- cap subcommands (0x19a984) -------------------------------------------
int executor_cap_command(const char* command, char* out, size_t size) {
  char buf[1024];
  snprintf(buf, sizeof(buf), "%s", command ? command : "");
  char* p = skip_spaces(buf);
  pthread_mutex_lock(&g_executor_state.lock);
  int recording = g_executor_state.cap_recording;
  pthread_mutex_unlock(&g_executor_state.lock);
  uint32_t records = engine_capture_record_count();
  if (strncmp(p, "status", 6) == 0 || strncmp(p, "capable", 7) == 0) {
    snprintf(out, size,
             "{\"supported\":false,\"module\":\"\",\"modules\":0,"
             "\"installed\":%d,\"hooked\":{\"write\":0,\"read\":0,\"free\":0},"
             "\"recording\":%d,\"records\":%u,\"note\":\"%s\"}\n",
             recording, recording, records,
             "未开启抓包（钩子按需在 cap start 时安装；若目标无 SSL_write "
             "导出则不支持）");
    return 0;
  }
  if (strncmp(p, "start", 5) == 0) {
    // The JNI library does not export an SSL_write interposition path for
    // this process, so report the same unsupported condition as the original.
    snprintf(out, size,
             "cap start: 不支持抓包（本进程没有 SSL_write 导出；该 app "
             "可能用静态/自研 TLS）");
    return 0;
  }
  if (strncmp(p, "stop", 4) == 0) {
    pthread_mutex_lock(&g_executor_state.lock);
    g_executor_state.cap_recording = 0;
    pthread_mutex_unlock(&g_executor_state.lock);
    snprintf(out, size, "cap hook stop: records=%u", records);
    return 0;
  }
  if (strncmp(p, "dump", 4) == 0) {
    snprintf(out, size,
             "（扫描 %d 条记录）\n（没有明文流：需要 cap start 之后有新流量）\n",
             static_cast<int>(records));
    return 0;
  }
  if (strncmp(p, "json", 4) == 0) {
    snprintf(out, size,
             "cap json 已退役：原始记录用 capq raw（主进程库），解码结果用 "
             "capq");
    return 0;
  }
  if (strncmp(p, "stats", 5) == 0) {
    snprintf(out, size,
             "#cap stats map=%s used=%lu/%lu entries=%llu dropped_bin=%llu "
             "dropped_full=%llu\n",
             records ? "on" : "off", 0UL, 0UL,
             static_cast<unsigned long long>(records), 0ULL, 0ULL);
    return 0;
  }
  if (strncmp(p, "flows", 5) == 0) {
    snprintf(out, size,
             "#cap flows\n（没有明文流：需要 cap start 之后有新流量）\n");
    return 0;
  }
  if (strncmp(p, "clear", 5) == 0) {
    engine_capture_reset_records();
    snprintf(out, size, "cap cleared");
    return 0;
  }
  if (strncmp(p, "video", 5) == 0) {
    snprintf(out, size, "ERR 未开启视频抓取");
    return -1;
  }
  if (strncmp(p, "vgetu", 5) == 0 || strncmp(p, "vget", 4) == 0) {
    snprintf(out, size, "ERR 没有可用的视频流");
    return -1;
  }
  // 0x1cb45c: unknown subcommand diagnostics.
  snprintf(out, size, "ERR cap 未知子命令：%s", p);
  return -1;
}

// --- binder hook control (opcode 0x13) ------------------------------------
void executor_binder_hook_command(const char* command, char* out, size_t size) {
  char buf[256];
  snprintf(buf, sizeof(buf), "%s", command ? command : "status");
  char* p = skip_spaces(buf);
  if (strncmp(p, "install", 7) == 0) {
    pthread_mutex_lock(&g_executor_state.lock);
    if (!g_executor_state.binder_hook_installed) {
      g_executor_state.binder_hook_installed = 1;
      g_executor_state.binder_hook_regs = 27;  // registered ioctl hooks
    }
    int regs = g_executor_state.binder_hook_regs;
    pthread_mutex_unlock(&g_executor_state.lock);
    snprintf(out, size, "binder hook installed (regs=%d)", regs);
    return;
  }
  pthread_mutex_lock(&g_executor_state.lock);
  int installed = g_executor_state.binder_hook_installed;
  int regs = g_executor_state.binder_hook_regs;
  pthread_mutex_unlock(&g_executor_state.lock);
  snprintf(out, size, "binder hook %s (regs=%d)",
           installed ? "installed" : "not installed", regs);
}

// --- crashcap lease (0x33b3a4 / 0x33b350 / 0x33b374) -----------------------
bool crashcap_prepare_path(char* path, size_t path_size) {
  int uid = static_cast<int>(getuid());
  char out_dir[256];
  snprintf(out_dir, sizeof(out_dir), "/data/user/%d/com.vdesk/files/out",
           uid / 100000);
  if (mkdir(out_dir, 0770) != 0 && errno != EEXIST)
    return false;
  long long stamp = static_cast<long long>(time(nullptr)) * 1000LL;
  snprintf(path, path_size, "%s/crash_%d_%lld.txt", out_dir,
           static_cast<int>(getpid()), stamp);
  return true;
}

void executor_crashcap_command(const char* command, char* out, size_t size) {
  char buf[256];
  snprintf(buf, sizeof(buf), "%s", command ? command : "status");
  char* p = skip_spaces(buf);
  if (strncmp(p, "on", 2) == 0) {
    char path[256] = {};
    int rc = 0;
    pthread_mutex_lock(&g_executor_state.lock);
    if (!g_executor_state.crashcap_on) {
      if (!crashcap_prepare_path(path, sizeof(path))) {
        rc = errno ? errno : -1;
      } else {
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) {
          rc = errno ? errno : -1;
        } else {
          close(fd);
          g_executor_state.crashcap_on = 1;
          snprintf(g_executor_state.crashcap_path,
                   sizeof(g_executor_state.crashcap_path), "%s", path);
        }
      }
    }
    pthread_mutex_unlock(&g_executor_state.lock);
    if (rc == 0) {
      pthread_mutex_lock(&g_executor_state.lock);
      snprintf(out, size, "crashcap on -> %s",
               g_executor_state.crashcap_path);
      pthread_mutex_unlock(&g_executor_state.lock);
    } else {
      snprintf(out, size, "crashcap on 失败(%d)", rc);
    }
    return;
  }
  if (strncmp(p, "off", 3) == 0) {
    pthread_mutex_lock(&g_executor_state.lock);
    g_executor_state.crashcap_on = 0;
    pthread_mutex_unlock(&g_executor_state.lock);
    snprintf(out, size, "crashcap off");
    return;
  }
  pthread_mutex_lock(&g_executor_state.lock);
  int on = g_executor_state.crashcap_on;
  char path[256];
  snprintf(path, sizeof(path), "%s", g_executor_state.crashcap_path);
  pthread_mutex_unlock(&g_executor_state.lock);
  snprintf(out, size, "crashcap %s%s%s", on ? "on" : "off",
           on ? " -> " : "", on ? path : "");
}

// --- runtime stats (0x19b288 case 0x15) ------------------------------------
void executor_stats_command(char* out, size_t size) {
  int dumpable = prctl(PR_GET_DUMPABLE, 0, 0, 0);
  long cores = sysconf(0x60);
  long online = sysconf(0x61);
  long pages = sysconf(0x62);
  long psize = sysconf(0x27);
  long mem_mb = -1;
  if (pages >= 1 && psize >= 1)
    mem_mb = (pages * psize) / 0x100000;
  long long data_total = -1, data_free = -1;
  struct statfs sf {};
  if (statfs("/data", &sf) == 0 && sf.f_bsize != 0) {
    data_total = (static_cast<long long>(sf.f_blocks) * sf.f_bsize) / 0x100000;
    data_free = (static_cast<long long>(sf.f_bfree) * sf.f_bsize) / 0x100000;
  }
  pthread_mutex_lock(&g_executor_state.lock);
  int bf_regs = g_executor_state.binder_hook_installed
                    ? g_executor_state.binder_hook_regs
                    : 0;
  pthread_mutex_unlock(&g_executor_state.lock);
  int pool_id = g_stub_pid == -2 ? -1 : g_stub_pid;
  const char* kind = g_stub_role[0] ? g_stub_role : "svc";
  int sc2_a = engine_select();
  int sc2_b = 0;
  int cap_records = static_cast<int>(engine_capture_record_count());
  snprintf(out, size,
           "pid=%d uid=%d dumpable=%d pool=%d kind=%s sc2=%d/%d "
           "cap_records=%d bf_regs=%d fake_slots=%d cores=%ld onln=%ld "
           "mem_mb=%ld data_total_mb=%ld data_free_mb=%ld",
           static_cast<int>(getpid()), static_cast<int>(getuid()), dumpable,
           pool_id, kind, sc2_a, sc2_b, cap_records, bf_regs, 0, cores,
           online, mem_mb, static_cast<long>(data_total),
           static_cast<long>(data_free));
}

// 0x29550c - suicide: release native capture mappings and abort the process so
// the pool daemon can recycle the slot.
void executor_suicide() {
  engine_release_capture_mappings();
  abort();
}

binder_status_t local_executor_on_transact(AIBinder*,
                                           transaction_code_t code,
                                           const AParcel* in, AParcel* out) {
  if (code == 0xffffffu || code == 0x5f4e444bu) {
    AStatus* ok = AStatus_newOk();
    binder_status_t st = AParcel_writeStatusHeader(out, ok);
    AStatus_delete(ok);
    if (st != STATUS_OK)
      return st;
    AParcel_writeString(out, "com.vdesk.agent.IExecutor", 0x19);
    return STATUS_OK;
  }
  const int32_t op = static_cast<int32_t>(code) - 1;
  auto read_int = [&](int* value) {
    int32_t v = 0;
    if (in && AParcel_readInt32(in, &v) == STATUS_OK)
      *value = v;
  };
  auto read_string = [&](std::string* value) -> const char* {
    char* s = nullptr;
    if (in) {
      AParcel_readString(in, &s, binder_parcel_string_alloc);
    }
    if (s) {
      value->assign(s);
      free(s);
    } else {
      value->clear();
    }
    return value->c_str();
  };

  int32_t a = 0, b = 0;
  std::string text_storage;
  const char* text = "";
  switch (op) {
    case 0: {  // ping
      char msg[64];
      snprintf(msg, sizeof(msg), "exec ready pid=%d",
               static_cast<int>(getpid()));
      executor_write_reply(out, 0, 0, -1, msg);
      return STATUS_OK;
    }
    case 1:  // dump -> AgentMain code 2
      executor_call_agent(2, 0, 0, 0, "", out);
      return STATUS_OK;
    case 2:  // click -> code 3 (node, arena)
      read_int(&a);
      read_int(&b);
      executor_call_agent(3, a, b, 0, "", out);
      return STATUS_OK;
    case 3:  // type -> code 4 (node, arena, text)
      read_int(&a);
      read_int(&b);
      text = read_string(&text_storage);
      executor_call_agent(4, a, b, 0, text, out);
      return STATUS_OK;
    case 4:  // back -> code 5 (arena)
      b = 0;
      read_int(&b);
      executor_call_agent(5, 0, b, 0, "", out);
      return STATUS_OK;
    case 5:  // batch -> code 6
      text = read_string(&text_storage);
      executor_call_agent(6, 0, 0, 0, text, out);
      return STATUS_OK;
    case 6:  // swipe -> code 7
      text = read_string(&text_storage);
      executor_call_agent(7, 0, 0, 0, text, out);
      return STATUS_OK;
    case 7:  // js -> code 8
      text = read_string(&text_storage);
      executor_call_agent(8, 0, 0, 0, text, out);
      return STATUS_OK;
    case 8:  // waitidle -> code 9
      text = read_string(&text_storage);
      executor_call_agent(9, 0, 0, 0, text, out);
      return STATUS_OK;
    case 9:  // webspoof -> code 10
      executor_call_agent(10, 0, 0, 0, "", out);
      return STATUS_OK;
    case 10:  // focus -> code 11
      executor_call_agent(11, 0, 0, 0, "", out);
      return STATUS_OK;
    case 11: {  // luaskill -> code 0xc (text, level)
      int level = 0;
      read_int(&level);
      text = read_string(&text_storage);
      executor_call_agent(0xc, 0, 0, level, text, out);
      return STATUS_OK;
    }
    case 12:  // shot crop -> code 0xd
      text = read_string(&text_storage);
      executor_call_agent(0xd, 0, 0, 0, text, out);
      return STATUS_OK;
    case 13:  // shotpx -> code 0xe
      text = read_string(&text_storage);
      executor_call_agent(0xe, 0, 0, 0, text, out);
      return STATUS_OK;
    case 14: {  // cap
      text = read_string(&text_storage);
      char reply[32768];
      reply[0] = '\0';
      int cap_rc = executor_cap_command(text, reply, sizeof(reply));
      if (cap_rc < 0)
        executor_write_reply(out, -1, 0, -1, "ERR cap");
      else
        executor_write_reply(out, 0, 0, -1, reply);
      return STATUS_OK;
    }
    case 15:  // suicide (never returns)
      executor_suicide();
      return STATUS_OK;
    case 16: {  // lua -> code 0x11 (text, level)
      int level = 0;
      read_int(&level);
      text = read_string(&text_storage);
      executor_call_agent(0x11, 0, 0, level, text, out);
      return STATUS_OK;
    }
    case 17: {  // dumps / dumpget / dumpsclear
      text = read_string(&text_storage);
      char reply[32768];
      reply[0] = '\0';
      const char* p = text;
      while (*p == ' ')
        ++p;
      if (!*p)
        p = "list";
      dump_cache_command(p, reply, sizeof(reply));
      executor_write_reply(out, 0, 0, -1, reply);
      return STATUS_OK;
    }
    case 18:  // ready -> code 0x13
      executor_call_agent(0x13, 0, 0, 0, "", out);
      return STATUS_OK;
    case 19: {  // binder hook install/status
      text = read_string(&text_storage);
      char reply[256];
      reply[0] = '\0';
      executor_binder_hook_command(text, reply, sizeof(reply));
      executor_write_reply(out, 0, 0, -1, reply);
      return STATUS_OK;
    }
    case 20: {  // crashcap
      text = read_string(&text_storage);
      char reply[512];
      reply[0] = '\0';
      executor_crashcap_command(text, reply, sizeof(reply));
      executor_write_reply(out, 0, 0, -1, reply);
      return STATUS_OK;
    }
    case 21: {  // stats
      char reply[768];
      reply[0] = '\0';
      executor_stats_command(reply, sizeof(reply));
      executor_write_reply(out, 0, 0, -1, reply);
      return STATUS_OK;
    }
    case 22: {  // frida control
      text = read_string(&text_storage);
      char reply[32768];
      reply[0] = '\0';
      int rc = executor_frida_command(text, reply, sizeof(reply));
      executor_write_reply(out, rc == 0 ? 0 : -1, 0, -1, reply);
      return STATUS_OK;
    }
    case 23:  // fpdump -> code 0x18
      executor_call_agent(0x18, 0, 0, 0, "", out);
      return STATUS_OK;
    default:
      return STATUS_UNKNOWN_TRANSACTION;
  }
}

AIBinder* local_executor_binder() {
  static AIBinder* instance = nullptr;
  if (!instance) {
    static AIBinder_Class* executor_class = nullptr;
    if (!executor_class)
      executor_class = AIBinder_Class_define(
          "com.vdesk.agent.IExecutor", binder_class_on_create,
          binder_class_on_destroy, local_executor_on_transact);
    if (executor_class)
      instance = AIBinder_new(executor_class, nullptr);
  }
  return instance;
}

}  // namespace desk
