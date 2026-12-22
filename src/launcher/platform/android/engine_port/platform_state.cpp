// Command catalog tables, target registry, session store and JSON builders.
//
// Part of the native platform JNI layer; module layout documented in
// platform_internal.h.

#include "platform_internal.h"

namespace desk {

// ===========================================================================
// Embedded command tables (original .data.rel.ro, decoded from RELA entries)
// ===========================================================================

struct CatalogEntry {
  const char* name;
  const char* group;
  const char* scope;
  const char* args;
  const char* desc;
  const char* route;
};

// 0x348ab8: 109-entry command catalog (name, group, scope, args, desc, route).
const CatalogEntry kCatalog[] = {
    {"ping", "observe", "target", "", "执行器探活", "target"},
    {"dump", "observe", "target", "", "UI 节点树（共享内存回传）", "target"},
    {"fpdump", "observe", "target", "", "轻量指纹节点树（仅语义节点 + Compose 语义）", "target"},
    {"focus", "observe", "target", "", "最上层窗口是否有焦点", "target"},
    {"ready", "observe", "target", "", "首屏就绪状态", "target"},
    {"click", "act", "target", "<节点号>", "点击 UI 节点", "target"},
    {"type", "act", "target", "<节点号> <文本>", "输入文本", "target"},
    {"swipe", "act", "target", "x1 y1 x2 y2 [ms]", "滑动", "target"},
    {"back", "act", "target", "", "返回", "target"},
    {"js", "act", "target", "<代码>", "目标 WebView 内求值", "target"},
    {"batch", "act", "target", "<cmd>; <cmd>", "批量动作", "target"},
    {"waitidle", "observe", "target", "[maxMs] [quietMs]", "等 UI 稳定", "target"},
    {"lua", "act", "target", "<代码>", "目标进程 Lua（uc.*/cs.*/read_mem，SVIP 开发者+云端双门控）", "target"},
    {"luaskill", "act", "target", "<path> [args]", "目标进程 Lua 技能", "target"},
    {"shot", "observe", "target", "<png> [x y w h]", "目标进程截屏", "target"},
    {"shotpx", "observe", "target", "<png>", "PixelCopy 截屏", "target"},
    {"cap", "observe", "target", "[scan|start|stats]", "目标 TLS 抓包", "target"},
    {"dumps", "observe", "target", "[n]", "dump 缓存摘要", "target"},
    {"dumpget", "observe", "target", "<i> [off] [len]", "dump 缓存切片", "target"},
    {"dumpsclear", "admin", "target", "", "清 dump 缓存", "target"},
    {"webspoof", "act", "target", "", "WebView 指纹改写", "target"},
    {"frida", "admin", "target", "[listen|script|js|out|status]", "加载 Frida Gadget（SVIP 开发者；script 模式可热注入 JS）", "target"},
    {"suicide", "admin", "target", "", "目标自行退出（回收池槽）", "target"},
    {"targets", "observe", "host", "", "已注册虚拟目标", "android"},
    {"vopen", "act", "host", "<包名> [设备id]", "打开虚拟应用", "android"},
    {"realmaps", "admin", "host", "[过滤词]", "真实 /proc/<pid>/maps（SVIP 开发者+云端）", "host"},
    {"dex", "admin", "host", "list|methods|class|method|search|strings|insns", "DEX 插件分析/smali（SVIP 开发者+云端）", "android"},
    {"routes", "observe", "host", "", "路由规则", "business"},
    {"routeset", "admin", "host", "<json>", "覆盖路由规则", "business"},
    {"routeadd", "admin", "host", "<词> => <目标id>", "新增路由规则", "business"},
    {"routedel", "admin", "host", "<index>", "删除路由规则", "business"},
    {"kb", "observe", "host", "", "知识库索引", "business"},
    {"kbsearch", "observe", "host", "<关键词>", "知识库检索", "business"},
    {"memsearch", "observe", "memory", "<关键词> [layer::][limit]", "记忆检索", "business"},
    {"sites", "observe", "host", "", "站点导航列表", "business"},
    {"roles", "observe", "host", "", "角色定义列表", "business"},
    {"site", "observe", "host", "<名>", "站点导航详情", "business"},
    {"role", "observe", "host", "<名>", "角色定义详情", "business"},
    {"skills", "observe", "host", "[kind]", "技能注册表", "business"},
    {"skillsearch", "observe", "host", "<关键词> [n]", "按名字/site/goal/别名检索技能", "business"},
    {"skillref", "observe", "host", "<引用>", "引用→规范 id（确定性解析）", "business"},
    {"instrbuild", "admin", "host", "<tasks-json>", "组装 script/tasks 指令", "business"},
    {"skill", "act", "host", "<js表达式>", "主进程技能表达式", "business"},
    {"skillget", "observe", "host", "<名>", "技能详情", "business"},
    {"skillrun", "act", "host", "<名>", "运行技能", "business"},
    {"skillsave", "admin", "host", "<名> <js>", "保存技能", "business"},
    {"skillmeta", "admin", "host", "<名> <json>", "更新技能元数据", "business"},
    {"skilldel", "admin", "host", "<名>", "删除技能", "business"},
    {"apidoc", "observe", "host", "[关键字]", "能力文档", "business"},
    {"sysprompt", "observe", "host", "", "实际系统提示词", "business"},
    {"probe", "observe", "host", "", "页面探测（转发目标 js）", "android"},
    {"crawl", "act", "host", "[maxPages] <目标>", "技能驱动爬取", "business"},
    {"task", "act", "host", "<目标>", "LLM 任务闭环", "business"},
    {"loop", "act", "host", "[maxSteps] <js>", "JS 策略闭环", "business"},
    {"capq", "observe", "host", "[过滤]", "抓包库查询", "android"},
    {"capget", "observe", "host", "<id> [off] [len]", "抓包正文", "android"},
    {"http", "admin", "host", "start|stop|status|push", "产物文件服务 / 上传云端", "android"},
    {"dbstat", "observe", "host", "", "任务库统计", "business"},
    {"vacuum", "admin", "host", "", "任务库压缩", "business"},
    {"prune", "admin", "host", "", "清理旧 run", "business"},
    {"obs", "observe", "host", "[get <i> …]", "观测记录", "business"},
    {"caps", "observe", "host", "[前缀]", "能力清单（本表）", "host"},
    {"session", "observe", "host", "", "会话与步骤摘要", "host"},
    {"user", "admin", "host", "[id]", "查看/切换技能用户", "business"},
    {"artifact", "admin", "host", "<名> <内容>", "写端侧产物（files/out）", "android"},
    {"instr", "admin", "host", "<json>", "下发 script/tasks 指令", "business"},
    {"instrplan", "act", "host", "<目标>", "LLM 规划 → tasks 指令（不下发）", "business"},
    {"instrtask", "act", "host", "<目标>", "LLM 规划 → 下发并回收结果", "business"},
    {"audit", "observe", "host", "[n]", "最近指令审计", "business"},
    {"mem", "observe", "host", "", "核心记忆（常驻块）", "business"},
    {"memset", "admin", "host", "<名> <内容>", "写核心记忆块", "business"},
    {"memdel", "admin", "host", "<名>", "删核心记忆块", "business"},
    {"memsave", "admin", "host", "<json>", "写 recall/archival 记忆", "business"},
    {"memsearch", "observe", "host", "[layer::]<词> [n]", "检索记忆", "business"},
    {"memget", "observe", "host", "<layer> <key>", "取一条记忆", "business"},
    {"memforget", "admin", "host", "<layer> <key>", "删除一条记忆", "business"},
    {"memcompact", "admin", "host", "[keep]", "压缩 recall 为摘要", "business"},
    {"meminfo", "observe", "host", "", "记忆后端信息/语义开关", "business"},
    {"memprune", "admin", "host", "[days]", "按天数清理 recall/archival", "business"},
    {"sessionclear", "admin", "host", "", "重置会话", "host"},
    {"observe", "observe", "host", "[virtual|browser] [shot]", "统一观测（元素/屏幕，可截图）", "android"},
    {"image", "observe", "host", "[virtual|browser] [maxpx]", "截图回传（缩放 JPEG base64）", "android"},
    {"view", "observe", "host", "<json>", "规范化 view 并返回渲染文本", "neutral"},
    {"shell", "act", "host", "<白名单命令...>", "受限 shell（SVIP 开发者+云端）", "host"},
    {"capsr", "observe", "host", "", "端侧能力清单", "business"},
    {"tools", "observe", "host", "", "工具 JSON Schema（本地+MCP）", "business"},
    {"mcp", "observe", "host", "", "MCP server 状态", "business"},
    {"mcpcall", "act", "host", "[--async] mcp__<s>__<t> <json>", "调用 MCP 工具", "business"},
    {"mcpjob", "observe", "host", "[jobId|cancel <id>]", "MCP 异步任务（含取消）", "business"},
    {"instrlog", "observe", "host", "[n]", "最近指令记录", "business"},
    {"trace", "observe", "host", "<id>", "指令记录 + 审计", "business"},
    {"metrics", "observe", "host", "", "指令指标（session+persisted）", "business"},
    {"progress", "observe", "host", "[id]", "指令进度", "business"},
    {"cancel", "admin", "host", "", "取消当前指令", "business"},
    {"agentrun", "act", "host", "[--max N] [--platform] <目标>", "多步闭环", "business"},
    {"goto", "act", "browser", "<url>", "导航", "business"},
    {"clicktext", "act", "browser", "<文本>", "按文本点击", "business"},
    {"scroll", "act", "browser", "[px]", "滚动", "business"},
    {"scrollinto", "act", "browser", "<css>", "滚动到元素", "business"},
    {"waitfor", "observe", "browser", "<css|文本> [ms]", "等待元素/文本", "business"},
    {"text", "observe", "browser", "<css>", "取元素文本", "business"},
    {"fp", "observe", "browser", "", "页面指纹", "business"},
    {"netlog", "observe", "browser", "[n] [api|media|doc]", "页面请求摘要", "business"},
    {"netreq", "observe", "browser", "[n]", "fetch/XHR 请求", "business"},
    {"netjson", "observe", "browser", "[n]", "统一 JSONL", "business"},
    {"fetchurl", "act", "browser", "<url> [out]", "重放 GET", "business"},
    {"posturl", "act", "browser", "<url> <body>", "重放 POST", "business"},
    {"plan", "admin", "browser", "list|get|run|save|del", "计划管理", "business"},
    {"template", "admin", "browser", "list|get|del", "模板管理", "business"},
};

// 0x349f58: 24 capture/privileged helper commands and their route.
const char* const kCaptureRoutes[][2] = {
    {"capture", "android"},
    {"capstart", "android"},
    {"capstop", "android"},
    {"logcat", "host"},
    {"diag", "android"},
    {"prop", "host"},
    {"perf", "android"},
    {"hprof", "android"},
    {"dumpsys", "host"},
    {"engine", "android"},
    {"hook", "android"},
    {"inject", "android"},
    {"so", "android"},
    {"counters", "target"},
    {"stat", "target"},
    {"crashcap", "target"},
    {"bindhook", "target"},
    {"bh", "target"},
    {"ready", "target"},
    {"stage", "target"},
    {"settext", "target"},
    {"exit", "target"},
    {"wait_idle", "target"},
    {"waitstable", "target"},
};

// 0x254c30: engine-class commands that never leave the native side.
const char* const kEngineOnly[] = {
    "engine", "hook", "inject", "so", "frida", "shell", "realmaps", "dex",
};

// 0x254c70: capture/maintenance commands blocked at capability level 0.
const char* const kPrivilegedCommands[] = {
    "cap", "capq", "capget", "capture", "capstart", "capstop", "logcat",
    "diag", "prop", "perf", "hprof", "dumpsys", "webspoof", "instr",
    "instrplan", "instrtask", "user", "skillsave", "skillmeta", "skilldel",
    "suicide", "http",
};

// 0x254b40: commands skipped by the memory layer.
const char* const kMemorySkipped[] = {
    "caps", "session", "sessionclear", "user", "audit", "mem", "memset",
    "memdel", "memsave", "memsearch", "memget", "memforget", "memcompact",
    "meminfo", "memprune", "observe", "capsr", "tools", "image", "shell",
    "view", "agentrun", "instrlog", "metrics", "trace", "mcp", "mcpcall",
    "mcpjob", "progress", "cancel",
};

// 0x2ff43: system prompt returned for the "loop" agent skill.
const char kAgentLoopPrompt[] =
    "你是端侧 agent。每一步根据观察决定下一步动作，只能使用给定技能 id。\n"
    "输出 JSON：{\"done\":bool,\"summary\":\"简述\",\"tasks\":[{\"skills\":[{\"id\":\"<id>\",\"args\":\"\"}],\"action\":\"<动作>\",\"verify\":\"changed|same|contains:文本|url:子串\"}]}。\n"
    "done=true **仅当观察已满足目标且无需再动作**；只要还需要动作，必须输出 tasks 且 done=false。\n"
    "出错会看到上一步错误，请据此调整或放弃。\n"
    "skills 是 {id,args}；action 只能是原生命令（click <节点号>/type <节点号> <文本>/swipe/back），不要把自然语言或技能名放进 action。\n"
    "每次动作后先核对观察：目标已达成立即 done=true，禁止重复同一动作。\n"
    "一个 task 最多一个动作：要么用 action，要么用一个 role=action 的技能；不要两者都用。\n"
    "需要外部工具时输出 {\"tool\":\"mcp__<server>__<tool>\",\"args\":{...}}，结果会回给你后再继续。";

// 0x1b21bc: skip bytes <= 0x20, copy the first token into `out`.
void extract_command(const char* input, char* out, size_t size) {
  if (!out || size == 0)
    return;
  out[0] = '\0';
  if (!input)
    return;
  const unsigned char* p = reinterpret_cast<const unsigned char*>(input);
  while (*p != 0 && *p < 0x21)
    ++p;
  size_t n = 0;
  while (p[n] != 0 && p[n] > 0x20 && n + 1 < size) {
    out[n] = static_cast<char>(p[n]);
    ++n;
  }
  out[n] = '\0';
}

// 0x1b2aa4: membership test for a string table.
bool in_list(const char* const* list, size_t count, const char* value) {
  for (size_t i = 0; i < count; ++i) {
    if (strcmp(list[i], value) == 0)
      return true;
  }
  return false;
}

// 0x1b2334: group lookup for a command; unknown commands map to "other".
const char* group_of(const char* command) {
  if (!command)
    return "other";
  for (const CatalogEntry& entry : kCatalog) {
    if (strcmp(entry.name, command) == 0)
      return entry.group;
  }
  return "other";
}

// Helper: Java string -> UTF-8 copy. Returns false for null strings.
bool jstring_to_buf(JNIEnv* env, jstring value, char* out, size_t size) {
  if (!out || size == 0)
    return false;
  out[0] = '\0';
  if (!value)
    return false;
  const char* utf = env->GetStringUTFChars(value, nullptr);
  if (!utf) {
    env->ExceptionClear();
    return false;
  }
  snprintf(out, size, "%s", utf);
  env->ReleaseStringUTFChars(value, utf);
  return true;
}

jstring new_string(JNIEnv* env, const char* value) {
  return env->NewStringUTF(value ? value : "");
}

// ---------------------------------------------------------------------------
// NativeTransport target registry (8 slots, original 0x5d4470 stride 0xb0)
// Field offsets match the original record: name[160] @0x00,
// AIBinder* executor @0xa0, int arena_size @0xa8 (dump shared-memory size
// reported by the target), int pid @0xac.
// ---------------------------------------------------------------------------
pthread_mutex_t g_target_mutex = PTHREAD_MUTEX_INITIALIZER;
TargetSlot g_targets[8] = {};
char g_last_target[160] = {};

TargetSlot* find_target_locked(const char* name) {
  if (!name || !*name)
    return nullptr;
  for (TargetSlot& slot : g_targets) {
    if (slot.name[0] != '\0' && strcmp(slot.name, name) == 0)
      return &slot;
  }
  return nullptr;
}

TargetSlot* alloc_target_locked(const char* name) {
  TargetSlot* found = find_target_locked(name);
  if (found)
    return found;
  for (TargetSlot& slot : g_targets) {
    if (slot.name[0] == '\0') {
      memset(&slot, 0, sizeof(slot));
      snprintf(slot.name, sizeof(slot.name), "%s", name);
      return &slot;
    }
  }
  return nullptr;
}

// 0x1ae1dc - drop the registered executor and clear the slot.
void release_target_slot_locked(TargetSlot* slot) {
  if (!slot)
    return;
  if (slot->executor)
    AIBinder_decStrong(slot->executor);
  memset(slot, 0, sizeof(*slot));
}

// ---------------------------------------------------------------------------
// NativeTransport session store (original 0x5d4c44, 16-entry table with
// 0x4038-byte records, LRU by last-used counter at 0x4030, and a per-session
// 256-entry ring at 0x28)
// ---------------------------------------------------------------------------
pthread_mutex_t g_session_mutex = PTHREAD_MUTEX_INITIALIZER;
SessionState g_sessions[16] = {};
unsigned long long g_session_clock = 0;

SessionState* find_session_locked(const char* key) {
  const char* k = key ? key : "";
  for (SessionState& state : g_sessions) {
    if (state.used && state.key == k) {
      state.last_used = ++g_session_clock;
      return &state;
    }
  }
  return nullptr;
}

SessionState* get_or_create_session_locked(const char* key) {
  const char* k = key ? key : "";
  SessionState* found = find_session_locked(k);
  if (found)
    return found;
  SessionState* victim = nullptr;
  for (SessionState& state : g_sessions) {
    if (!state.used) {
      victim = &state;
      break;
    }
    if (!victim || state.last_used < victim->last_used)
      victim = &state;
  }
  if (!victim)
    return nullptr;
  // Equivalent to FUN_001bf084 / FUN_001beeac: release the previous record
  // contents (each ring entry owns strdup'd strings) and allocate a fresh
  // zeroed session with an empty key string.
  for (int i = 0; i < 256; ++i)
    victim->ring[i] = SessionRecord{};
  victim->id.clear();
  victim->key = k;
  victim->last_target.clear();
  victim->seq = 0;
  victim->created_ms = 0;
  victim->head = 0;
  victim->count = 0;
  victim->used = true;
  victim->last_used = ++g_session_clock;
  return victim;
}

void clear_session_locked(SessionState* state) {
  if (!state)
    return;
  for (int i = 0; i < 256; ++i)
    state->ring[i] = SessionRecord{};
  state->seq = 0;
  state->head = 0;
  state->count = 0;
  state->created_ms = 0;
  state->id.clear();
  state->last_target.clear();
}

// 0x1bf12c: lowercase base-36 id derived from the session start timestamp.
std::string session_base36(unsigned long long value) {
  static const char kDigits[] = "0123456789abcdefghijklmnopqrstuv";
  if (value == 0)
    return "0";
  char buf[24];
  int n = 0;
  while (value != 0 && n < 0x18) {
    buf[n++] = kDigits[value % 0x24];
    value /= 0x24;
  }
  std::string out;
  out.reserve(static_cast<size_t>(n));
  while (n > 0)
    out.push_back(buf[--n]);
  return out;
}

// 0x1ba32c: on first use record the start timestamp and formatted id.
void session_touch_id_locked(SessionState* state) {
  if (!state || state->created_ms != 0)
    return;
  state->created_ms = wall_clock_ms();
  state->id = session_base36(static_cast<unsigned long long>(state->created_ms));
}

// ---------------------------------------------------------------------------
// Catalog / JSON helpers ported from the NativeTransport engine side
// (0x1b2334, 0x1b240c, 0x1b25d8, 0x1b2c68, 0x1b56fc, 0x1b8ac8, 0x1ba434)
// ---------------------------------------------------------------------------
const CatalogEntry* find_catalog_entry(const char* command) {
  if (!command || !*command)
    return nullptr;
  for (const CatalogEntry& entry : kCatalog) {
    if (strcmp(entry.name, command) == 0)
      return &entry;
  }
  return nullptr;
}

// 0x1b240c: command token -> route ("target"/"host"/"android"/"business"/
// "neutral"/"unknown"), using the catalog first and the 24 capture helper
// commands afterwards.
const char* route_of_token(const char* token) {
  if (!token || !*token)
    return "unknown";
  const CatalogEntry* entry = find_catalog_entry(token);
  if (entry)
    return entry->route;
  for (const auto& row : kCaptureRoutes) {
    if (strcmp(row[0], token) == 0)
      return row[1];
  }
  return "unknown";
}

// 0x1b558c: case-insensitive substring test used by the catalog scope filter.
bool ci_contains(const char* haystack, const char* needle) {
  if (!needle || !*needle)
    return true;
  if (!haystack)
    return false;
  size_t n = strlen(needle);
  for (const char* p = haystack; *p; ++p) {
    if (strncasecmp(p, needle, n) == 0)
      return true;
  }
  return false;
}

void json_escape(std::string& out, const char* text) {
  out += '"';
  if (text) {
    for (const unsigned char* p =
             reinterpret_cast<const unsigned char*>(text);
         *p; ++p) {
      switch (*p) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
          if (*p < 0x20) {
            // FUN_001a4444: only tab/newline/CR have short escapes; the
            // remaining control bytes (including backspace and form feed)
            // are emitted as \u00XX.
            char esc[8];
            snprintf(esc, sizeof(esc), "\\u%04x", *p);
            out += esc;
          } else {
            out += static_cast<char>(*p);
          }
          break;
      }
    }
  }
  out += '"';
}

void json_pair(std::string& out, bool& first, const char* key,
               const char* value) {
  if (!first)
    out += ',';
  first = false;
  json_escape(out, key);
  out += ':';
  json_escape(out, value);
}

void json_pair_int(std::string& out, bool& first, const char* key, long long v) {
  if (!first)
    out += ',';
  first = false;
  json_escape(out, key);
  out += ':';
  char buf[32];
  snprintf(buf, sizeof(buf), "%lld", v);
  out += buf;
}

void json_pair_bool(std::string& out, bool& first, const char* key, bool v) {
  if (!first)
    out += ',';
  first = false;
  json_escape(out, key);
  out += ':';
  out += v ? "true" : "false";
}

// 0x1b2c68: {"version":"1","commands":[{name,group,scope,args,desc}...],"count":N}
std::string build_catalog_json(const char* scope) {
  char filter[128];
  filter[0] = '\0';
  if (scope) {
    const unsigned char* p = reinterpret_cast<const unsigned char*>(scope);
    while (*p != 0 && *p < 0x21)
      ++p;
    size_t n = 0;
    while (p[n] != 0 && p[n] > 0x20 && n + 1 < sizeof(filter)) {
      filter[n] = static_cast<char>(p[n]);
      ++n;
    }
    filter[n] = '\0';
  }
  std::string entries;
  int count = 0;
  for (const CatalogEntry& e : kCatalog) {
    if (filter[0] && !ci_contains(e.scope, filter))
      continue;
    if (count++ > 0)
      entries += ',';
    entries += '{';
    bool first = true;
    json_pair(entries, first, "name", e.name);
    json_pair(entries, first, "group", e.group);
    json_pair(entries, first, "scope", e.scope);
    json_pair(entries, first, "args", e.args);
    json_pair(entries, first, "desc", e.desc);
    entries += '}';
  }
  char num[24];
  snprintf(num, sizeof(num), "%d", count);
  std::string out = "{\"version\":\"1\",\"count\":";
  out += num;
  out += ",\"commands\":[";
  out += entries;
  out += "]}";
  return out;
}

// 0x1b56fc: tools JSON Schema array for every catalog entry.
std::string build_tools_json() {
  std::string out = "[";
  bool first_tool = true;
  for (const CatalogEntry& e : kCatalog) {
    if (!first_tool)
      out += ',';
    first_tool = false;
    char desc[1024];
    snprintf(desc, sizeof(desc), "%s（scope=%s；args: %s）", e.desc, e.scope,
             e.args);
    const char* arg_desc = (e.args && *e.args) ? e.args : "命令（无参数）";
    out += '{';
    bool first = true;
    json_pair(out, first, "name", e.name);
    json_pair(out, first, "description", desc);
    out += ",\"input_schema\":{\"type\":\"object\",\"properties\":{";
    json_escape(out, "command");
    out += ":{\"type\":\"string\",\"description\":";
    json_escape(out, arg_desc);
    out += "}},\"required\":[\"command\"]}}";
  }
  out += ']';
  return out;
}

long long wall_clock_ms() {
  struct timespec ts;
  if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
    return 0;
  return static_cast<long long>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

// 0x1ba434: session summary JSON.  Field order matches the original:
//   {"scope":...,"id":...,"startTs":...,"uptimeMs":...,"target":...,
//    "steps":<total>,"recent":[{n,ts,head,group,target,ok,ms,bytes,depth}...]}
// `recent` is the last min(limit, count) records in chronological order.
std::string build_session_json(const char* key, int limit) {
  if (limit < 1)
    limit = 10;
  if (limit > 50)
    limit = 50;
  std::string out = "{";
  bool first = true;
  pthread_mutex_lock(&g_session_mutex);
  SessionState* state = get_or_create_session_locked(key ? key : "");
  if (!state) {
    pthread_mutex_unlock(&g_session_mutex);
    return "";
  }
  session_touch_id_locked(state);
  long long now = wall_clock_ms();
  const char* scope = state->key.c_str();
  json_pair(out, first, "scope", scope);
  json_pair(out, first, "id", state->id.c_str());
  json_pair_int(out, first, "startTs", state->created_ms);
  json_pair_int(out, first, "uptimeMs",
                now > state->created_ms ? now - state->created_ms : 0);
  json_pair(out, first, "target", state->last_target.c_str());
  json_pair_int(out, first, "steps", state->count);
  int total = state->count;
  int start_index = total > limit ? total - limit : 0;
  int recent = total - start_index;
  if (!first)
    out += ',';
  first = false;
  out += "\"recent\":[";
  for (int i = start_index; i < total; ++i) {
    int idx = (state->head + i) % 256;
    const SessionRecord& rec = state->ring[idx];
    if (i > start_index)
      out += ',';
    out += '{';
    bool rf = true;
    json_pair_int(out, rf, "n", rec.seq);
    json_pair_int(out, rf, "ts", rec.ts);
    json_pair(out, rf, "head", rec.kind.c_str());
    json_pair(out, rf, "group", rec.group.c_str());
    json_pair(out, rf, "target", rec.target.c_str());
    json_pair_bool(out, rf, "ok", rec.ok != 0);
    json_pair_int(out, rf, "ms", rec.ms);
    json_pair_int(out, rf, "bytes", rec.bytes);
    json_pair_int(out, rf, "depth", rec.depth);
    out += '}';
  }
  out += ']';
  (void)recent;
  out += '}';
  pthread_mutex_unlock(&g_session_mutex);
  return out;
}

}  // namespace desk
