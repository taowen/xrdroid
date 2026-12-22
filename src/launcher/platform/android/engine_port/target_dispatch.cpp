// Target executor binder dispatch (engine_target_dispatch).
//
// Part of the native platform JNI layer; module layout documented in
// platform_internal.h.

#include "platform_internal.h"

namespace desk {


// 0x1acd80: dispatch a command to the selected target executor over
// AIBinder.  The command line is split into an opcode (transaction code) and
// its argument text; clicks/types/back additionally send the target's dump
// arena size, js/lua/capture style commands send the argument string, and
// the lua variants include the caller capability level.  The reply is read
// back either as an inline string or, when a file descriptor is attached, as
// a 24-byte-headed shared-memory block.
char* engine_target_dispatch(const char* target, const char* command,
                             int level) {
  if (!command)
    return strdup("ERR no command");
  char target_name[160];
  memset(target_name, 0, sizeof(target_name));
  if (target)
    snprintf(target_name, sizeof(target_name), "%s", target);
  if (strlen(command) >= 0x8000u)
    return strdup("ERR command too long");

  char cmd_buf[32768];
  snprintf(cmd_buf, sizeof(cmd_buf), "%s", command);
  char* cursor = cmd_buf;
  while (*cursor == ' ')
    ++cursor;
  char* arg = strchr(cursor, ' ');
  if (arg) {
    *arg++ = '\0';
    while (*arg == ' ')
      ++arg;
  }

  int opcode = -1;
  int node_index = 0;
  const char* text = nullptr;
  char text_buf[192];

  if (strcmp(cursor, "ping") == 0) {
    opcode = 1;
  } else if (strcmp(cursor, "dump") == 0) {
    opcode = 2;
  } else if (strcmp(cursor, "fpdump") == 0) {
    opcode = 0x18;
  } else if (strcmp(cursor, "webspoof") == 0) {
    opcode = 0xa;
  } else if (strcmp(cursor, "focus") == 0) {
    opcode = 0xb;
  } else if (strcmp(cursor, "back") == 0) {
    opcode = 5;
  } else if (strcmp(cursor, "click") == 0) {
    opcode = 3;
    node_index = arg ? atoi(arg) : -1;
  } else if (strcmp(cursor, "swipe") == 0) {
    opcode = 7;
    text = arg ? arg : "";
  } else if (strcmp(cursor, "js") == 0) {
    opcode = 8;
    text = arg ? arg : "";
  } else if (strcmp(cursor, "shotpx") == 0) {
    opcode = 0xe;
    text = arg ? arg : "";
  } else if (strcmp(cursor, "shot") == 0) {
    opcode = 0xd;
    text = arg ? arg : "";
  } else if (strcmp(cursor, "suicide") == 0 ||
             strcmp(cursor, "exit") == 0) {
    opcode = 0x10;
  } else if (strcmp(cursor, "cap") == 0) {
    opcode = 0xf;
    text = arg ? arg : "scan";
  } else if (strcmp(cursor, "dumps") == 0) {
    opcode = 0x12;
    text = "list";
  } else if (strcmp(cursor, "dumpget") == 0) {
    opcode = 0x12;
    snprintf(text_buf, sizeof(text_buf), "get %s", arg ? arg : "");
    text = text_buf;
  } else if (strcmp(cursor, "dumpsclear") == 0) {
    opcode = 0x12;
    text = "clear";
  } else if (strcmp(cursor, "lua") == 0) {
    opcode = 0x11;
    text = arg ? arg : "";
  } else if (strcmp(cursor, "luaskill") == 0) {
    opcode = 0xc;
    text = arg ? arg : "";
  } else if (strcmp(cursor, "batch") == 0) {
    opcode = 6;
    text = arg ? arg : "";
  } else if (strcmp(cursor, "waitidle") == 0 ||
             strcmp(cursor, "wait_idle") == 0 ||
             strcmp(cursor, "waitstable") == 0) {
    opcode = 9;
    text = arg ? arg : "";
  } else if (strcmp(cursor, "counters") == 0 ||
             strcmp(cursor, "stat") == 0) {
    opcode = 0x16;
  } else if (strcmp(cursor, "crashcap") == 0) {
    opcode = 0x15;
    text = arg ? arg : "status";
  } else if (strcmp(cursor, "frida") == 0) {
    opcode = 0x17;
    text = arg ? arg : "";
  } else if (strcmp(cursor, "bindhook") == 0 ||
             strcmp(cursor, "bh") == 0) {
    opcode = 0x14;
    text = arg ? arg : "status";
  } else if (strcmp(cursor, "ready") == 0 ||
             strcmp(cursor, "stage") == 0) {
    opcode = 0x13;
  } else if (strcmp(cursor, "type") == 0 ||
             strcmp(cursor, "settext") == 0) {
    opcode = 4;
    if (!arg)
      return strdup("ERR 用法: type <node> <text>");
    node_index = atoi(arg);
    const char* rest = strchr(arg, ' ');
    while (rest && *rest == ' ')
      ++rest;
    text = rest ? rest : "";
  }

  if (opcode < 0)
    return strdup(
        "ERR 无此命令。可先用 apidoc 查看能力；打开应用用 vopen <包名>；抓包 cap …；内联脚本 lua <代码>");

  char dispatch_target[160];
  memset(dispatch_target, 0, sizeof(dispatch_target));
  AIBinder* executor = nullptr;
  int arena_size = 0;
  pthread_mutex_lock(&g_target_mutex);
  const char* lookup = target_name[0] ? target_name : g_last_target;
  if (lookup[0] != '\0') {
    TargetSlot* slot = find_target_locked(lookup);
    if (slot && slot->executor) {
      executor = slot->executor;
      AIBinder_incStrong(executor);
      arena_size = slot->arena_size;
      snprintf(dispatch_target, sizeof(dispatch_target), "%s", lookup);
      snprintf(g_last_target, sizeof(g_last_target), "%s", lookup);
    }
  }
  pthread_mutex_unlock(&g_target_mutex);
  if (!executor)
    return strdup("ERR 目标执行器未注册（先用 vopen <包名> 打开目标，或等它启动后重试）");

  AParcel* in = nullptr;
  binder_status_t status = AIBinder_prepareTransaction(executor, &in);
  if (status != STATUS_OK || !in) {
    AIBinder_decStrong(executor);
    return strdup("ERR prepareTransaction");
  }

  if (opcode == 3) {  // click
    AParcel_writeInt32(in, node_index);
    AParcel_writeInt32(in, arena_size);
  } else if (opcode == 4) {  // type / settext
    AParcel_writeInt32(in, node_index);
    AParcel_writeInt32(in, arena_size);
    const char* str = text ? text : "";
    AParcel_writeString(in, str, static_cast<int32_t>(strlen(str)));
  } else if (opcode == 5) {  // back
    AParcel_writeInt32(in, arena_size);
  } else if (opcode == 7 || opcode == 8 || opcode == 9 || opcode == 6 ||
             opcode == 0xc || opcode == 0xd || opcode == 0xe || opcode == 0xf ||
             opcode == 0x11 || opcode == 0x12 || opcode == 0x14 ||
             opcode == 0x15 || opcode == 0x17) {
    if (opcode == 0x11 || opcode == 0xc)
      AParcel_writeInt32(in, level);
    const char* str = text ? text : "";
    AParcel_writeString(in, str, static_cast<int32_t>(strlen(str)));
  }

  AParcel* out = nullptr;
  status = AIBinder_transact(executor, static_cast<transaction_code_t>(opcode),
                             &in, &out, static_cast<binder_flags_t>(0));
  if (status == STATUS_OK && out) {
    int32_t status_field = -1;
    int32_t version_field = 0;
    int32_t reply_arena = 0;
    AParcel_readInt32(out, &version_field);
    AParcel_readInt32(out, &status_field);
    AParcel_readInt32(out, &reply_arena);
    if (opcode == 2 && status_field == 0 && reply_arena > 0) {
      pthread_mutex_lock(&g_target_mutex);
      TargetSlot* slot = find_target_locked(dispatch_target);
      if (slot && slot->executor == executor)
        slot->arena_size = reply_arena;
      pthread_mutex_unlock(&g_target_mutex);
    }
    int32_t fd = -1;
    AParcel_readParcelFileDescriptor(out, &fd);
    char* reply_text = nullptr;
    if (fd < 0)
      AParcel_readString(out, &reply_text, binder_parcel_string_alloc);
    AParcel_delete(out);
    AIBinder_decStrong(executor);
    if (fd < 0) {
      if (!reply_text) {
        if (status_field == 0)
          return strdup("OK");
        char msg[64];
        snprintf(msg, sizeof(msg), "ERR status=%d", status_field);
        return strdup(msg);
      }
      return reply_text;
    }
    char* shared = read_shared_reply(fd, nullptr, nullptr);
    close(fd);
    if (!shared)
      return strdup("ERR shm read");
    return shared;
  }
  if (out)
    AParcel_delete(out);
  AIBinder_decStrong(executor);
  pthread_mutex_lock(&g_target_mutex);
  TargetSlot* slot = find_target_locked(dispatch_target);
  if (slot && slot->executor == executor)
    release_target_slot_locked(slot);
  pthread_mutex_unlock(&g_target_mutex);
  return strdup("ERR transact");
}

}  // namespace desk
