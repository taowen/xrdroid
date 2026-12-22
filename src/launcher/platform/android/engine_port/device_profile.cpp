// debug.vdesk device profiles, WebJS/WebSummary and service args.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include "common/log.h"

namespace desk {

namespace {
struct StaticProfile {
  const char* name;
  const char* model;
  const char* brand;
  const char* manufacturer;
  const char* device;
  const char* product;
  const char* board;
  const char* fingerprint;
  const char* build_tag;
  const char* display;
  const char* release_version;
  const char* incremental;
  const char* patch;
  int width;
  int height;
  int density;
  int window_width;
  int window_height;
  const char* gpu_vendor;
  const char* gpu_renderer;
  int cores;
  int memory_mb;
  int audio_hz;
  int audio_frames;
  const char* timezone;
  const char* locale;
  long storage_total_mb;
  long storage_free_mb;
  const char* user_agent;
  const char* platform;
};

const StaticProfile kStaticProfiles[] = {
    {"p1", "MAR-AL00", "HUAWEI", "HUAWEI", "HWMAR", "MAR-AL00", "MAR",
     "HUAWEI/MAR-AL00/HWMAR:10/HUAWEIMAR-AL00/10.0.0.161C00:user/release-keys",
     "HUAWEIMAR-AL00", "MAR-AL00 10.0.0.161(C00E64R1P9)", "10",
     "10.0.0.161C00", "2020-08-01", 1080, 2312, 480, 1080, 2312, "ARM",
     "Mali-G51", 8, 5600, 48000, 960, "Asia/Shanghai", "zh-CN", 111118, 61162,
     nullptr, nullptr},
    {"p2", "MAR-LX1A", "HUAWEI", "HUAWEI", "HWMAR", "MAR-LX1AEEA", "MAR",
     "HUAWEI/MAR-LX1AEEA/HWMAR:10/HUAWEIMAR-L21A/10.0.0.275C431:user/release-keys",
     "HUAWEIMAR-L21A", "MAR-LX1A 10.0.0.275(C431E12R2P1)", "10",
     "10.0.0.275C431", "2020-12-01", 1080, 2312, 480, 1080, 2312, "ARM",
     "Mali-G51", 8, 5600, 48000, 960, "Asia/Shanghai", "zh-CN", 111118, 61162,
     nullptr, nullptr},
    {"p3", "JSN-AL00a", "HONOR", "HUAWEI", "HWJSN-H", "JSN-AL00a", "JSN",
     "HONOR/JSN-AL00a/HWJSN-H:10/HONORJSN-AL00a/10.0.0.167C00:user/release-keys",
     "HONORJSN-AL00a", "JSN-AL00a 10.0.0.167(C00E70R3P4)", "10",
     "10.0.0.167C00", "2020-09-01", 1080, 2340, 480, 1080, 2340, "ARM",
     "Mali-G51", 8, 5600, 48000, 960, "Asia/Shanghai", "zh-CN", 111118, 61162,
     nullptr, nullptr},
    {"p4", "INE-AL00", "HUAWEI", "HUAWEI", "HWINE", "INE-AL00", "INE",
     "HUAWEI/INE-AL00/HWINE:10/HUAWEIINE-AL00/10.0.0.180C00:user/release-keys",
     "HUAWEIINE-AL00", "INE-AL00 10.0.0.180(C00E64R1P2)", "10",
     "10.0.0.180C00", "2020-06-01", 1080, 2340, 480, 1080, 2340, "ARM",
     "Mali-G51", 8, 5600, 48000, 960, "Asia/Shanghai", "zh-CN", 111118, 61162,
     nullptr, nullptr},
    {"p5", "POT-LX1", "HUAWEI", "HUAWEI", "HMPOT", "POT-LX1", "POT",
     "HUAWEI/POT-LX1/HMPOT:10/HUAWEIPOT-LX1/10.0.0.260C431:user/release-keys",
     "HUAWEIPOT-LX1", "POT-LX1 10.0.0.260(C431E8R4P1)", "10",
     "10.0.0.260C431", "2020-10-01", 1080, 2340, 480, 1080, 2340, "ARM",
     "Mali-G51", 8, 3800, 48000, 960, "Asia/Shanghai", "zh-CN", 58000, 26000,
     nullptr, nullptr},
    {"p6", "HRY-AL00a", "HONOR", "HUAWEI", "HWHRY-H", "HRY-AL00a", "HRY",
     "HONOR/HRY-AL00a/HWHRY-H:10/HONORHRY-AL00a/10.0.0.170C00:user/release-keys",
     "HONORHRY-AL00a", "HRY-AL00a 10.0.0.170(C00E123R1P2)", "10",
     "10.0.0.170C00", "2020-06-01", 1080, 2340, 480, 1080, 2340, "ARM",
     "Mali-G51", 8, 3800, 48000, 960, "Asia/Shanghai", "zh-CN", 58000, 26000,
     nullptr, nullptr},
    {"p7", "ASK-AL00x", "HONOR", "HUAWEI", "HWASK-H", "ASK-AL00x", "ASK",
     "HONOR/ASK-AL00x/HWASK-H:10/HONORASK-AL00x/102.0.0.275C00:user/release-keys",
     "HONORASK-AL00x", "ASK-AL00x 102.0.0.275(C00E230R3P5)", "10",
     "102.0.0.275C00", "2021-01-01", 720, 1560, 320, 720, 1560, "ARM",
     "Mali-G51", 8, 3800, 48000, 960, "Asia/Shanghai", "zh-CN", 58000, 26000,
     nullptr, nullptr},
    {"p8", "POT-AL00", "HUAWEI", "HUAWEI", "HMPOT", "POT-AL00", "POT",
     "HUAWEI/POT-AL00/HMPOT:10/HUAWEIPOT-AL00/10.0.0.175C00:user/release-keys",
     "HUAWEIPOT-AL00", "POT-AL00 10.0.0.175(C00E60R1P2)", "10",
     "10.0.0.175C00", "2020-09-01", 1080, 2340, 480, 1080, 2340, "ARM",
     "Mali-G51", 8, 3800, 48000, 960, "Asia/Shanghai", "zh-CN", 111118, 61162,
     nullptr, nullptr},
    {"p9", "Windows Desktop", "Microsoft", "Microsoft", "windows", "windows",
     "windows",
     "microsoft/windows/windows:10/WINDOWS10/1.0:user/release-keys",
     "WINDOWS10", "Windows 10 Pro", "10", "1.0", "2020-01-01", 1920, 1080,
     160, 1080, 608, "Google Inc. (Intel)",
     "ANGLE (Intel, Intel(R) UHD Graphics 630 Direct3D11 vs_5_0 ps_5_0, D3D11)",
     8, 16384, 48000, 960, "Asia/Shanghai", "zh-CN", 476940, 300000,
     "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/80.0.3987.99 Safari/537.36",
     "Win32"},
};

const StaticProfile* find_static_profile(const char* name) {
  if (!name || !*name)
    return nullptr;
  for (const StaticProfile& p : kStaticProfiles) {
    if (strcmp(p.name, name) == 0)
      return &p;
  }
  return nullptr;
}

bool is_native_profile(const char* name) {
  return name && (strcmp(name, "p0") == 0 || strcmp(name, "native") == 0);
}

void append_text(char* out, size_t size, size_t* length, const char* fmt, ...) {
  if (!out || !length || *length + 1 >= size)
    return;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(out + *length, size - *length, fmt, ap);
  va_end(ap);
  if (n > 0) {
    *length += static_cast<size_t>(n);
    if (*length >= size)
      *length = size - 1;
  }
}
}  // namespace

// 0x19449c: profile screen metrics (width, height, density).  The built-in
// native profiles ("p0"/"native") and unknown ids report failure and leave
// the output values untouched.
int engine_profile_metrics(const char* name, int* width, int* height,
                           int* density) {
  if (!name || !*name || !width || !height || !density)
    return -1;
  if (is_native_profile(name))
    return -1;
  const StaticProfile* p = find_static_profile(name);
  if (!p)
    return -1;
  *width = p->width;
  *height = p->height;
  *density = p->density;
  if (*width <= 0 || *height <= 0 || *density <= 0)
    return -1;
  return 0;
}

int engine_profile_summary(const char* name, char* out, size_t size) {
  if (!out || size < 2)
    return -1;
  out[0] = '\0';
  if (!name || !*name)
    return -1;
  if (is_native_profile(name)) {
    snprintf(out, size,
             "系统原生（不伪造）\n机型 / 构建 / 屏幕 / 硬件均使用本机真实值");
    return 0;
  }
  const StaticProfile* p = find_static_profile(name);
  if (!p)
    return -1;
  snprintf(
      out, size,
      "机型：%s\n品牌：%s / %s\n构建：%s（Android %s，安全补丁 %s）\n"
      "指纹：%s\n屏幕：%dx%d @%ddpi（窗口 %dx%d）\nGPU：%s %s\n"
      "CPU / 内存：%d 核 / %d MB\n音频：%d Hz / %d frames\n"
      "时区 / 语言：%s / %s\n存储：总 %ld MB / 剩 %ld MB",
      p->model, p->brand, p->manufacturer, p->incremental, p->release_version,
      p->patch, p->fingerprint, p->width, p->height, p->density,
      p->window_width, p->window_height, p->gpu_vendor, p->gpu_renderer,
      p->cores, p->memory_mb, p->audio_hz, p->audio_frames, p->timezone,
      p->locale, p->storage_total_mb, p->storage_free_mb);
  return 0;
}

// 0x195888 / 0x1958bc - WebView profile user agent and injection script.
// Static profiles do not carry a stored UA string, so the UA is assembled from
// the profile's model/build fields using the same WebView token layout as the
// stored Windows profile (Chrome/80.0.3987.99).
int engine_profile_user_agent(const char* name, char* out, size_t size) {
  if (!out || size < 0x40 || !name || !*name)
    return -1;
  out[0] = '\0';
  if (is_native_profile(name))
    return 0;
  const StaticProfile* p = find_static_profile(name);
  if (!p)
    return -1;
  if (p->user_agent && *p->user_agent) {
    snprintf(out, size, "%s", p->user_agent);
    return static_cast<int>(strlen(out));
  }
  const char* version = (p->release_version && *p->release_version)
                            ? p->release_version
                            : "10";
  snprintf(out, size,
           "Mozilla/5.0 (Linux; Android %s; %s Build/%s; wv) "
           "AppleWebKit/537.36 (KHTML, like Gecko) Version/4.0 "
           "Chrome/80.0.3987.99 Mobile Safari/537.36",
           version, p->model ? p->model : "", p->build_tag ? p->build_tag : "");
  return static_cast<int>(strlen(out));
}

// 0x194e18 - WebView fingerprint injection script, returns its byte length.
int engine_profile_webjs(const char* name, char* out, size_t size) {
  if (!out || size < 0x40 || !name || !*name)
    return -1;
  out[0] = '\0';
  if (is_native_profile(name))
    return -1;
  const StaticProfile* p = find_static_profile(name);
  if (!p)
    return -1;

  int density = p->density < 1 ? 160 : p->density;
  int css_width = static_cast<int>((static_cast<double>(p->width) * 160.0) /
                                       density +
                                   0.5);
  int css_height = static_cast<int>((static_cast<double>(p->height) * 160.0) /
                                        density +
                                    0.5);
  int max_touch = (p->platform && strcmp(p->platform, "Win32") == 0) ? 0 : 5;

  double mem_gb = static_cast<double>(p->memory_mb) / 1024.0;
  static const double kMemLevels[6] = {0.25, 0.5, 1.0, 2.0, 4.0, 8.0};
  double device_memory = 8.0;
  for (double level : kMemLevels) {
    if (level * 1.5 < mem_gb)
      continue;
    device_memory = level;
    break;
  }
  char memory_text[16];
  snprintf(memory_text, sizeof(memory_text), "%g", device_memory);

  long heap_bytes = (static_cast<long>(p->memory_mb) / 2) << 20;
  uint32_t seed = 0x811c9dc5u;
  for (const unsigned char* c =
           reinterpret_cast<const unsigned char*>(name);
       *c; ++c) {
    seed = (seed ^ *c) * 0x1000193u;
  }

  const char* js_platform =
      (p->platform && *p->platform) ? p->platform : "Linux armv8l";
  const char* locale = (p->locale && *p->locale) ? p->locale : "zh-CN";
  char primary_lang[16] = {};
  const char* dash = strchr(locale, '-');
  int lang_len = dash ? static_cast<int>(dash - locale)
                      : static_cast<int>(strlen(locale));
  if (lang_len > 0 && lang_len < 16) {
    memcpy(primary_lang, locale, static_cast<size_t>(lang_len));
    primary_lang[lang_len] = '\0';
  }
  const char* languages = primary_lang[0] ? primary_lang : locale;

  size_t len = 0;
  append_text(
      out, size, &len,
      R"JS((function(){try{if(window.__vd_wfp)return;window.__vd_wfp=1;var def=function(o,k,v){try{Object.defineProperty(o,k,{get:function(){return v;},configurable:true});}catch(e){}};var defw=function(o,k,v){try{Object.defineProperty(o,k,{value:v,configurable:true,writable:true});}catch(e){}};def(navigator,'platform',"%s");def(navigator,'vendor','Google Inc.');def(navigator,'product','Gecko');def(navigator,'productSub','20030107');def(navigator,'appName','Netscape');def(navigator,'hardwareConcurrency',%d);def(navigator,'deviceMemory',%s);def(navigator,'language',"%s");def(navigator,'languages',["%s","%s","en"]);def(navigator,'maxTouchPoints',%d);def(navigator,'webdriver',false);def(screen,'width',%d);def(screen,'height',%d);def(screen,'availWidth',%d);def(screen,'availHeight',%d);def(screen,'colorDepth',24);def(screen,'pixelDepth',24);defw(window,'devicePixelRatio',%.2f);)JS",
      js_platform, p->cores, memory_text, locale, locale, languages, max_touch,
      css_width, css_height, css_width, css_height,
      static_cast<double>(density) / 160.0);
  if (max_touch < 1)
    append_text(out, size, &len,
                "try{delete window.ontouchstart;}catch(e){}");
  else
    append_text(out, size, &len,
                "defw(window,'ontouchstart',null);");
  if (p->user_agent && *p->user_agent)
    append_text(
        out, size, &len,
        "def(navigator,'userAgent',\"%s\");def(navigator,'appVersion',\"%s\");",
        p->user_agent, p->user_agent);
  const char* timezone =
      (p->timezone && *p->timezone) ? p->timezone : "Asia/Shanghai";
  append_text(
      out, size, &len,
      "try{var ro=Intl.DateTimeFormat.prototype.resolvedOptions;Intl.DateTimeFormat.prototype.resolvedOptions=function(){var r=ro.call(this);try{r.timeZone=\"%s\";}catch(e){}return r;};}catch(e){}try{if(performance.memory){def(performance.memory,'jsHeapSizeLimit',%ld);def(performance.memory,'totalJSHeapSize',%ld);}}catch(e){}",
      timezone, heap_bytes, heap_bytes);
  if (p->gpu_vendor && *p->gpu_vendor && p->gpu_renderer &&
      *p->gpu_renderer) {
    append_text(
        out, size, &len,
        "try{var gp=WebGLRenderingContext.prototype.getParameter;WebGLRenderingContext.prototype.getParameter=function(q){if(q===37445)return \"%s\";if(q===37446)return \"%s\";if(q===7936)return \"%s\";if(q===7937)return \"%s\";return gp.apply(this,arguments);};}catch(e){}",
        p->gpu_vendor, p->gpu_renderer, p->gpu_vendor, p->gpu_renderer);
    append_text(
        out, size, &len,
        "try{if(window.WebGL2RenderingContext){var gp2=WebGL2RenderingContext.prototype.getParameter;WebGL2RenderingContext.prototype.getParameter=function(q){if(q===37445)return \"%s\";if(q===37446)return \"%s\";return gp2.apply(this,arguments);};}}catch(e){}",
        p->gpu_vendor, p->gpu_renderer);
  }
  append_text(
      out, size, &len,
      "(function(){var S=%u>>>0;function r(){S=(S*1664525+1013904223)>>>0;return S/4294967296;}var td=HTMLCanvasElement.prototype.toDataURL;HTMLCanvasElement.prototype.toDataURL=function(){try{var c=this,w=c.width,h=c.height;if(w&&h){var x=(r()*w)|0,y=(r()*h)|0,ctx=c.getContext('2d');if(ctx){var d=ctx.getImageData(x,y,1,1);d.data[0]=(d.data[0]+1)&255;ctx.putImageData(d,x,y);}}}catch(e){}return td.apply(this,arguments);;};})();",
      seed);
  append_text(
      out, size, &len,
      "try{var gd=AudioBuffer.prototype.getChannelData;AudioBuffer.prototype.getChannelData=function(){var a=gd.apply(this,arguments);var s=(%u^2654435769)>>>0;for(var i=0;i<a.length;i+=1009){s=(s*1664525+1013904223)>>>0;a[i]+=((s/4294967296)-0.5)*1e-7;}return a;};}catch(e){}",
      seed);
  append_text(out, size, &len, "}catch(e){}})();");
  return static_cast<int>(len);
}

// 0x1949a4 - human-readable WebView profile summary (returns 0 on success).
int engine_profile_websummary(const char* name, char* out, size_t size) {
  if (!out || size < 0x40 || !name || !*name)
    return -1;
  out[0] = '\0';
  if (is_native_profile(name)) {
    snprintf(out, size, "WebView：不注入（系统原生档案）");
    return 0;
  }
  const StaticProfile* p = find_static_profile(name);
  if (!p)
    return -1;
  int density = p->density < 1 ? 160 : p->density;
  int css_width = static_cast<int>((static_cast<double>(p->width) * 160.0) /
                                       density +
                                   0.5);
  int css_height = static_cast<int>((static_cast<double>(p->height) * 160.0) /
                                        density +
                                    0.5);
  bool has_gpu = p->gpu_vendor && *p->gpu_vendor && p->gpu_renderer &&
                 *p->gpu_renderer;
  const char* gpu_first = has_gpu ? p->gpu_vendor : "跟随本机";
  const char* gpu_sep = has_gpu ? " / " : "";
  const char* gpu_second = has_gpu ? p->gpu_renderer : "";
  const char* timezone =
      (p->timezone && *p->timezone) ? p->timezone : "Asia/Shanghai";
  snprintf(
      out, size,
      "navigator.*：覆盖主要 navigator 指纹\n"
      "screen：%dx%d @%.2fx（物理 %dx%d）\n"
      "Intl 时区：%s\nWebGL：%s%s%s\n"
      "AudioContext：%d Hz / %d frames（跟随设备音频层）\n"
      "canvas·音频噪声：按档案 id 派生（同设备稳定）",
      css_width, css_height, static_cast<double>(density) / 160.0, p->width,
      p->height, timezone, gpu_first, gpu_sep, gpu_second, p->audio_hz,
      p->audio_frames);
  return 0;
}

// 0x2981c8 - stub service argument capture and target Service dispatch.
//
// The stub Service (StubServiceSvcN) forwards onStartCommand through
// VApp.nativeExc(22, service, intent, startId).  The engine resolves the
// TARGET_SERVICE_CLASS extra, creates the target Service through the real
// ActivityThread (CreateServiceData / ServiceArgsData) so it is attached to
// the target package LoadedApk, and remembers its Binder token per class.
namespace {
jfieldID find_field(JNIEnv* env, jclass cls, const char* name, const char* sig);

struct ServiceSlot {
  bool used;
  char cls[256];
  jobject token;       // +0x100: token/global binder of the created service
  jobject service_ref; // XRDroid hosted Service instance (global ref)
  jobject completion;  // +0x108: latest completion binder reference
  int start_id;        // +0x110: latest onStartCommand startId
  int running;         // +0x114: running flag
  unsigned long long last_used;
  bool hosted;         // XRDroid: Service instance already created by Java
};
// Original registry appends to a dynamically growing container (capacity is
// doubled when full) instead of evicting older services at a fixed limit.
ServiceSlot* g_service_slots = nullptr;
int g_service_capacity = 0;
unsigned long long g_service_sequence = 0;
pthread_mutex_t g_service_mutex = PTHREAD_MUTEX_INITIALIZER;

// Pending service start records (0026c00c appends class + startId,
// 0026c61c consumes the front matching startId when the start completes).
struct PendingServiceStart {
  char cls[256];
  int start_id;
};
PendingServiceStart* g_pending_starts = nullptr;
int g_pending_count = 0;
int g_pending_capacity = 0;

// Per-class reference counts (0026e0e4 / 0026e258 / 0026dad0).
struct ServiceRefCount {
  char cls[256];
  int count;
};
ServiceRefCount* g_service_refs = nullptr;
int g_service_ref_count = 0;
int g_service_ref_capacity = 0;

jobject g_last_completion = nullptr;  // DAT_0145f9c0
int g_last_completion_start = 0;      // DAT_003552c8

// 0027b364 / 0027bae0: per-class created-service token map (8 slots).
// The token taken from here is the payload delivered to scheduleStopService.
struct ServiceTokenEntry {
  char cls[256];
  jobject binder;
};
ServiceTokenEntry g_service_tokens[8] = {};
pthread_mutex_t g_service_create_mutex = PTHREAD_MUTEX_INITIALIZER;

void service_token_save_locked(JNIEnv* env, const char* cls, jobject binder) {
  if (!env || !cls || !*cls || !binder)
    return;
  for (int i = 0; i < 8; ++i) {
    if (g_service_tokens[i].binder &&
        strcmp(g_service_tokens[i].cls, cls) == 0) {
      env->DeleteGlobalRef(g_service_tokens[i].binder);
      g_service_tokens[i].binder = nullptr;
    }
  }
  for (int i = 0; i < 8; ++i) {
    if (!g_service_tokens[i].binder) {
      jobject global = env->NewGlobalRef(binder);
      if (!global)
        return;
      snprintf(g_service_tokens[i].cls, sizeof(g_service_tokens[i].cls),
               "%s", cls);
      g_service_tokens[i].binder = global;
      return;
    }
  }
}

jobject service_token_peek_locked(const char* cls) {
  if (!cls || !*cls)
    return nullptr;
  for (int i = 0; i < 8; ++i) {
    if (g_service_tokens[i].binder &&
        strcmp(g_service_tokens[i].cls, cls) == 0)
      return g_service_tokens[i].binder;
  }
  return nullptr;
}

void service_token_clear_locked(JNIEnv* env, const char* cls) {
  if (!env || !cls || !*cls)
    return;
  for (int i = 0; i < 8; ++i) {
    if (g_service_tokens[i].binder &&
        strcmp(g_service_tokens[i].cls, cls) == 0) {
      env->DeleteGlobalRef(g_service_tokens[i].binder);
      g_service_tokens[i].binder = nullptr;
      g_service_tokens[i].cls[0] = 0;
      return;
    }
  }
}

bool service_slot_reserve_locked(int needed) {
  if (needed <= g_service_capacity)
    return true;
  if (needed < 0)
    return false;
  int capacity = g_service_capacity > 0 ? g_service_capacity : 1;
  while (capacity < needed) {
    if (capacity > 0x3fffffff) {
      capacity = needed;
      break;
    }
    capacity *= 2;
  }
  size_t bytes = sizeof(ServiceSlot) * static_cast<size_t>(capacity);
  ServiceSlot* grown = static_cast<ServiceSlot*>(realloc(g_service_slots, bytes));
  if (!grown)
    return false;
  memset(grown + g_service_capacity, 0,
         sizeof(ServiceSlot) *
             static_cast<size_t>(capacity - g_service_capacity));
  g_service_slots = grown;
  g_service_capacity = capacity;
  return true;
}

int service_slot_find_locked(const char* cls) {
  if (!cls)
    return -1;
  for (int i = 0; i < g_service_capacity; i++) {
    if (g_service_slots[i].used && strcmp(g_service_slots[i].cls, cls) == 0)
      return i;
  }
  return -1;
}

jobject service_slot_peek_locked(int index) {
  if (index < 0 || index >= g_service_capacity || !g_service_slots ||
      !g_service_slots[index].used || !g_service_slots[index].token)
    return nullptr;
  return g_service_slots[index].token;
}

void service_slot_touch_locked(int index) {
  if (index < 0 || index >= g_service_capacity || !g_service_slots ||
      !g_service_slots[index].used)
    return;
  g_service_slots[index].last_used = ++g_service_sequence;
}

int service_slot_alloc_locked() {
  for (int i = 0; i < g_service_capacity; i++) {
    if (!g_service_slots[i].used) {
      memset(&g_service_slots[i], 0, sizeof(g_service_slots[i]));
      return i;
    }
  }
  int index = g_service_capacity;
  if (!service_slot_reserve_locked(index + 1))
    return -1;
  memset(&g_service_slots[index], 0, sizeof(g_service_slots[index]));
  return index;
}

void service_slot_store_locked(JNIEnv* env, int index, const char* cls,
                               jobject token_global, int start_id) {
  if (index < 0 || index >= g_service_capacity || !g_service_slots)
    return;
  ServiceSlot& slot = g_service_slots[index];
  if (slot.used) {
    if (slot.token && slot.token != token_global)
      env->DeleteGlobalRef(slot.token);
    if (slot.service_ref)
      env->DeleteGlobalRef(slot.service_ref);
    if (slot.completion)
      env->DeleteGlobalRef(slot.completion);
  }
  memset(&slot, 0, sizeof(slot));
  slot.used = true;
  snprintf(slot.cls, sizeof(slot.cls), "%s", cls ? cls : "");
  slot.token = token_global;
  slot.start_id = start_id;
  slot.running = 1;
  slot.last_used = ++g_service_sequence;
}

void service_slot_release_locked(JNIEnv* env, int index) {
  if (index < 0 || index >= g_service_capacity || !g_service_slots)
    return;
  ServiceSlot& slot = g_service_slots[index];
  if (!slot.used)
    return;
  if (env && slot.token)
    env->DeleteGlobalRef(slot.token);
  if (env && slot.service_ref)
    env->DeleteGlobalRef(slot.service_ref);
  if (env && slot.completion)
    env->DeleteGlobalRef(slot.completion);
  memset(&slot, 0, sizeof(slot));
}

// 0026c4fc / 0026c57c: append a pending start record {class, startId}.
void service_pending_append_locked(const char* cls, int start_id) {
  if (!cls || !*cls)
    return;
  if (g_pending_count >= g_pending_capacity) {
    int capacity = g_pending_capacity > 0 ? g_pending_capacity : 4;
    while (capacity <= g_pending_count)
      capacity *= 2;
    PendingServiceStart* grown = static_cast<PendingServiceStart*>(
        realloc(g_pending_starts,
                sizeof(PendingServiceStart) * static_cast<size_t>(capacity)));
    if (!grown)
      return;
    g_pending_starts = grown;
    g_pending_capacity = capacity;
  }
  PendingServiceStart& entry = g_pending_starts[g_pending_count++];
  memset(&entry, 0, sizeof(entry));
  snprintf(entry.cls, sizeof(entry.cls), "%s", cls);
  entry.start_id = start_id;
}

// 0026c61c: consume a pending start by startId (front first, then scan),
// update the service record's completion reference and latest completed id.
// The pending start is consumed once the record is found (matching the
// original order before the slot lookup), preventing duplicate completion;
// NewGlobalRef failure is non-fatal and stores a null completion reference
// just like the original unchecked allocation.
bool service_pending_complete_locked(JNIEnv* env, jobject token,
                                     jobject completion_obj, int start_id,
                                     char* out_cls, size_t out_size) {
  if (out_cls && out_size)
    out_cls[0] = 0;
  if (!env)
    return false;
  // Match a pending start only when its service slot still exists.  Orphan
  // records (no slot) are discarded instead of shadowing a valid record that
  // shares the same startId.
  int found_slot = -1;
  char matched[256] = {};
  int w = 0;
  for (int i = 0; i < g_pending_count; i++) {
    PendingServiceStart& entry = g_pending_starts[i];
    int slot_idx = service_slot_find_locked(entry.cls);
    if (slot_idx < 0)
      continue;
    if (found_slot < 0 && entry.start_id == start_id) {
      snprintf(matched, sizeof(matched), "%s", entry.cls);
      found_slot = slot_idx;
      continue;
    }
    if (w != i)
      g_pending_starts[w] = entry;
    w++;
  }
  g_pending_count = w;
  if (found_slot < 0)
    return false;
  if (out_cls && out_size)
    snprintf(out_cls, out_size, "%s", matched);
  jobject completion = completion_obj ? completion_obj : token;
  ServiceSlot& slot = g_service_slots[found_slot];
  jobject slot_global = completion ? env->NewGlobalRef(completion) : nullptr;
  jobject last_global = completion ? env->NewGlobalRef(completion) : nullptr;
  if (slot.completion)
    env->DeleteGlobalRef(slot.completion);
  slot.completion = slot_global;
  if (g_last_completion)
    env->DeleteGlobalRef(g_last_completion);
  g_last_completion = last_global;
  g_last_completion_start = start_id;
  return true;
}

void service_pending_remove_class_locked(const char* cls) {
  if (!cls)
    return;
  int w = 0;
  for (int i = 0; i < g_pending_count; i++) {
    if (strcmp(g_pending_starts[i].cls, cls) == 0)
      continue;
    if (w != i)
      g_pending_starts[w] = g_pending_starts[i];
    w++;
  }
  g_pending_count = w;
}

// Remove the pending record for one exact start (used when the completion
// acknowledgement could not be scheduled and can never arrive).
void service_pending_remove_start_locked(const char* cls, int start_id) {
  if (!cls)
    return;
  int w = 0;
  for (int i = 0; i < g_pending_count; i++) {
    if (strcmp(g_pending_starts[i].cls, cls) == 0 &&
        g_pending_starts[i].start_id == start_id)
      continue;
    if (w != i)
      g_pending_starts[w] = g_pending_starts[i];
    w++;
  }
  g_pending_count = w;
}

int service_ref_find_locked(const char* cls) {
  if (!cls)
    return -1;
  for (int i = 0; i < g_service_ref_count; i++) {
    if (strcmp(g_service_refs[i].cls, cls) == 0)
      return i;
  }
  return -1;
}

int service_ref_get(const char* cls) {
  if (!cls || !*cls)
    return 0;
  pthread_mutex_lock(&g_service_mutex);
  int idx = service_ref_find_locked(cls);
  int count = idx >= 0 ? g_service_refs[idx].count : 0;
  pthread_mutex_unlock(&g_service_mutex);
  return count;
}

// 0026e0e4: increment per-class reference count.
int service_ref_inc(const char* cls) {
  if (!cls || !*cls)
    return 0;
  pthread_mutex_lock(&g_service_mutex);
  int idx = service_ref_find_locked(cls);
  if (idx < 0) {
    if (g_service_ref_count >= g_service_ref_capacity) {
      int capacity = g_service_ref_capacity > 0 ? g_service_ref_capacity : 4;
      while (capacity <= g_service_ref_count)
        capacity *= 2;
      ServiceRefCount* grown = static_cast<ServiceRefCount*>(
          realloc(g_service_refs,
                  sizeof(ServiceRefCount) * static_cast<size_t>(capacity)));
      if (!grown) {
        pthread_mutex_unlock(&g_service_mutex);
        return 0;
      }
      g_service_refs = grown;
      g_service_ref_capacity = capacity;
    }
    idx = g_service_ref_count++;
    memset(&g_service_refs[idx], 0, sizeof(g_service_refs[idx]));
    snprintf(g_service_refs[idx].cls, sizeof(g_service_refs[idx].cls), "%s",
             cls);
    g_service_refs[idx].count = 0;
  }
  int value = ++g_service_refs[idx].count;
  pthread_mutex_unlock(&g_service_mutex);
  return value;
}

// 0026e258: decrement per-class reference count, dropping zero entries.
int service_ref_dec(const char* cls) {
  if (!cls || !*cls)
    return 0;
  pthread_mutex_lock(&g_service_mutex);
  int idx = service_ref_find_locked(cls);
  if (idx < 0) {
    pthread_mutex_unlock(&g_service_mutex);
    return 0;
  }
  if (g_service_refs[idx].count > 0)
    g_service_refs[idx].count--;
  int value = g_service_refs[idx].count;
  if (value == 0) {
    for (int j = idx; j + 1 < g_service_ref_count; j++)
      g_service_refs[j] = g_service_refs[j + 1];
    g_service_ref_count--;
  }
  pthread_mutex_unlock(&g_service_mutex);
  return value;
}

jfieldID activity_thread_services_field(JNIEnv* env, jclass at_cls) {
  jfieldID fid = framework_get_field(env, "android/app/ActivityThread",
                                     "mServices", "Landroid/util/ArrayMap;",
                                     false);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (!fid)
    fid = env->GetFieldID(at_cls, "mServices", "Landroid/util/ArrayMap;");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    fid = nullptr;
  }
  return fid;
}

jobject activity_thread_service_lookup(JNIEnv* env, jobject at, jclass at_cls,
                                       jobject token) {
  if (!env || !at || !at_cls || !token)
    return nullptr;
  jfieldID services_fid = activity_thread_services_field(env, at_cls);
  if (!services_fid)
    return nullptr;
  jobject services = env->GetObjectField(at, services_fid);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  jobject service = nullptr;
  if (services) {
    jclass map_cls = env->GetObjectClass(services);
    jmethodID get_mid =
        map_cls ? env->GetMethodID(map_cls, "get",
                                   "(Ljava/lang/Object;)Ljava/lang/Object;")
                : nullptr;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      get_mid = nullptr;
    }
    if (get_mid) {
      service = env->CallObjectMethod(services, get_mid, token);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        service = nullptr;
      }
    }
    if (map_cls)
      env->DeleteLocalRef(map_cls);
    env->DeleteLocalRef(services);
  }
  return service;
}

void set_object_field_fw(JNIEnv* env, jclass cls, jobject obj,
                         const char* cls_name, const char* name,
                         const char* sig, jobject value) {
  if (!env || !obj || !value)
    return;
  jfieldID fid = framework_get_field(env, cls_name, name, sig, false);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (!fid)
    fid = find_field(env, cls, name, sig);
  if (fid) {
    env->SetObjectField(obj, fid, value);
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }
}

jfieldID find_field(JNIEnv* env, jclass cls, const char* name, const char* sig) {
  if (!env || !cls || !name)
    return nullptr;
  jclass cur = static_cast<jclass>(env->NewLocalRef(cls));
  while (cur) {
    jfieldID fid = env->GetFieldID(cur, name, sig);
    if (fid) {
      env->DeleteLocalRef(cur);
      return fid;
    }
    if (env->ExceptionCheck())
      env->ExceptionClear();
    jclass super = env->GetSuperclass(cur);
    env->DeleteLocalRef(cur);
    cur = super;
  }
  return nullptr;
}

void set_string_field(JNIEnv* env, jclass cls, jobject obj, const char* name,
                      const char* value) {
  if (!env || !obj || !value || !*value)
    return;
  jfieldID fid = find_field(env, cls, name, "Ljava/lang/String;");
  if (!fid)
    return;
  jstring jvalue = env->NewStringUTF(value);
  if (jvalue) {
    env->SetObjectField(obj, fid, jvalue);
    env->DeleteLocalRef(jvalue);
  }
}

void set_object_field(JNIEnv* env, jclass cls, jobject obj, const char* name,
                      const char* sig, jobject value) {
  if (!env || !obj || !value)
    return;
  jfieldID fid = find_field(env, cls, name, sig);
  if (fid)
    env->SetObjectField(obj, fid, value);
}

void set_int_field(JNIEnv* env, jclass cls, jobject obj, const char* name,
                   jint value) {
  if (!env || !obj)
    return;
  jfieldID fid = find_field(env, cls, name, "I");
  if (fid)
    env->SetIntField(obj, fid, value);
}

void clear_jni_exception(JNIEnv* env, const char* where) {
  if (!env || !env->ExceptionCheck())
    return;
  env->ExceptionClear();
}

jobject make_target_application_info(JNIEnv* env, jobject host_app) {
  jobject app_info = nullptr;
  jclass ai_cls = env->FindClass("android/content/pm/ApplicationInfo");
  if (!ai_cls) {
    clear_jni_exception(env, "find ApplicationInfo");
    return nullptr;
  }
  if (host_app && g_target_package[0]) {
    jobject pm = jni_call_object(env, host_app, "getPackageManager",
                                 "()Landroid/content/pm/PackageManager;");
    if (pm) {
      jclass pm_cls = env->GetObjectClass(pm);
      // Runtime PackageManager lookup (original 0025b688 -> 0025b8b0).
      jmethodID runtime = pm_cls ? env->GetMethodID(
          pm_cls, "getApplicationInfo",
          "(Ljava/lang/String;I)Landroid/content/pm/ApplicationInfo;") : nullptr;
      if (runtime) {
        jstring jpkg = env->NewStringUTF(g_target_package);
        app_info = env->CallObjectMethod(pm, runtime, jpkg, jint(0));
        if (jpkg)
          env->DeleteLocalRef(jpkg);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          app_info = nullptr;
        }
      } else if (env->ExceptionCheck()) {
        env->ExceptionClear();
      }
      // Archive fallback when the target package is not installed in the host.
      if (!app_info && g_target_apk[0]) {
        jmethodID archive = pm_cls ? env->GetMethodID(
            pm_cls, "getPackageArchiveInfo",
            "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;") : nullptr;
        if (archive) {
          jstring jpath = env->NewStringUTF(g_target_apk);
          jobject pkg = env->CallObjectMethod(pm, archive, jpath, jint(0));
          if (jpath)
            env->DeleteLocalRef(jpath);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            pkg = nullptr;
          }
          if (pkg) {
            jclass pkg_cls = env->GetObjectClass(pkg);
            jfieldID ai_fid = pkg_cls ? env->GetFieldID(
                pkg_cls, "applicationInfo",
                "Landroid/content/pm/ApplicationInfo;") : nullptr;
            if (env->ExceptionCheck()) {
              env->ExceptionClear();
              ai_fid = nullptr;
            }
            if (ai_fid)
              app_info = env->GetObjectField(pkg, ai_fid);
            if (pkg_cls)
              env->DeleteLocalRef(pkg_cls);
            env->DeleteLocalRef(pkg);
          }
        } else if (env->ExceptionCheck()) {
          env->ExceptionClear();
        }
      }
      if (pm_cls)
        env->DeleteLocalRef(pm_cls);
      env->DeleteLocalRef(pm);
    }
  }
  if (!app_info) {
    jmethodID ctor = env->GetMethodID(ai_cls, "<init>", "()V");
    if (ctor)
      app_info = env->NewObject(ai_cls, ctor);
    else
      clear_jni_exception(env, "ApplicationInfo.<init>");
  }
  if (app_info) {
    set_string_field(env, ai_cls, app_info, "packageName", g_target_package);
    set_string_field(env, ai_cls, app_info, "sourceDir", g_target_apk);
    set_string_field(env, ai_cls, app_info, "publicSourceDir", g_target_apk);
    if (g_data_dir[0]) {
      set_string_field(env, ai_cls, app_info, "dataDir", g_data_dir);
      set_string_field(env, ai_cls, app_info, "deviceProtectedDataDir",
                       g_data_dir);
      set_string_field(env, ai_cls, app_info, "credentialProtectedDataDir",
                       g_data_dir);
    }
    if (g_target_lib[0])
      set_string_field(env, ai_cls, app_info, "nativeLibraryDir", g_target_lib);
    if (g_app_class[0])
      set_string_field(env, ai_cls, app_info, "className", g_app_class);
    if (g_target_package[0])
      set_string_field(env, ai_cls, app_info, "processName", g_target_package);
    set_int_field(env, ai_cls, app_info, "uid", static_cast<jint>(getuid()));
    jfieldID enabled = find_field(env, ai_cls, "enabled", "Z");
    if (enabled)
      env->SetBooleanField(app_info, enabled, JNI_TRUE);
  }
  env->DeleteLocalRef(ai_cls);
  return app_info;
}
jobject activity_thread_mh(JNIEnv* env, jobject at, jclass at_cls) {
  if (!env || !at || !at_cls)
    return nullptr;
  jfieldID fid = framework_get_field(env, "android/app/ActivityThread", "mH",
                                     "Landroid/app/ActivityThread$H;", false);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    fid = nullptr;
  }
  if (!fid)
    fid = find_field(env, at_cls, "mH", "Landroid/app/ActivityThread$H;");
  if (!fid)
    return nullptr;
  jobject mh = env->GetObjectField(at, fid);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    mh = nullptr;
  }
  return mh;
}

// 002979c4: resolve ActivityThread$H message constants by field name.
int h_message_what(JNIEnv* env, jobject mh, const char* name, int fallback) {
  if (!env || !mh || !name)
    return fallback;
  jclass h_cls = env->GetObjectClass(mh);
  if (!h_cls) {
    env->ExceptionClear();
    return fallback;
  }
  int value = fallback;
  jfieldID static_fid = env->GetStaticFieldID(h_cls, name, "I");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    static_fid = nullptr;
  }
  if (static_fid) {
    jint read = env->GetStaticIntField(h_cls, static_fid);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      read = fallback;
    }
    value = read;
  } else {
    jfieldID fid = env->GetFieldID(h_cls, name, "I");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      fid = nullptr;
    }
    if (fid) {
      jint read = env->GetIntField(mh, fid);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        read = fallback;
      }
      value = read;
    }
  }
  env->DeleteLocalRef(h_cls);
  return value;
}

// 0027ace4: obtainMessage(what, obj) followed by Message.sendToTarget().
bool send_activity_thread_message(JNIEnv* env, jobject at, jclass at_cls,
                                  const char* what_name, int fallback_what,
                                  jobject payload) {
  if (!env || !at || !at_cls || !payload)
    return false;
  jobject mh = activity_thread_mh(env, at, at_cls);
  if (!mh)
    return false;
  int what = h_message_what(env, mh, what_name, fallback_what);
  jclass h_cls = env->GetObjectClass(mh);
  jmethodID obtain = h_cls
                         ? env->GetMethodID(
                               h_cls, "obtainMessage",
                               "(ILjava/lang/Object;)Landroid/os/Message;")
                         : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    obtain = nullptr;
  }
  jobject msg = obtain ? env->CallObjectMethod(mh, obtain, jint(what), payload)
                       : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    msg = nullptr;
  }
  bool sent = false;
  if (msg) {
    jclass msg_cls = env->GetObjectClass(msg);
    jmethodID send =
        msg_cls ? env->GetMethodID(msg_cls, "sendToTarget", "()V") : nullptr;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      send = nullptr;
    }
    if (send) {
      env->CallVoidMethod(msg, send);
      if (env->ExceptionCheck())
        env->ExceptionClear();
      else
        sent = true;
    }
    if (msg_cls)
      env->DeleteLocalRef(msg_cls);
    env->DeleteLocalRef(msg);
  }
  if (h_cls)
    env->DeleteLocalRef(h_cls);
  env->DeleteLocalRef(mh);
  return sent;
}

void set_object_field_compat(JNIEnv* env, jclass cls, jobject obj,
                             const char* cls_name, const char* name,
                             const char* sig, jobject value) {
  if (!env || !obj || !value)
    return;
  jfieldID fid = framework_get_field(env, cls_name, name, sig, false);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    fid = nullptr;
  }
  if (!fid)
    fid = find_field(env, cls, name, sig);
  if (fid) {
    env->SetObjectField(obj, fid, value);
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }
}

// 0027b564: build ServiceArgsData(token, args, startId, flags) and post it
// through ActivityThread$H using the SERVICE_ARGS message.
jobject make_service_args_data(JNIEnv* env, jobject token, jobject intent,
                               int start_id) {
  jclass cls = env->FindClass("android/app/ActivityThread$ServiceArgsData");
  if (!cls) {
    env->ExceptionClear();
    return nullptr;
  }
  jmethodID ctor = env->GetMethodID(cls, "<init>", "()V");
  jobject data = ctor ? env->NewObject(cls, ctor) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    data = nullptr;
  }
  if (data) {
    set_object_field_compat(env, cls, data,
                            "android/app/ActivityThread$ServiceArgsData",
                            "token", "Landroid/os/IBinder;", token);
    if (intent) {
      set_object_field_compat(env, cls, data,
                              "android/app/ActivityThread$ServiceArgsData",
                              "args", "Landroid/content/Intent;", intent);
      set_object_field_compat(env, cls, data,
                              "android/app/ActivityThread$ServiceArgsData",
                              "intent", "Landroid/content/Intent;", intent);
    }
    jfieldID sid = find_field(env, cls, "startId", "I");
    if (sid)
      env->SetIntField(data, sid, start_id);
    jfieldID flags = find_field(env, cls, "flags", "I");
    if (flags)
      env->SetIntField(data, flags, 0);
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }
  env->DeleteLocalRef(cls);
  return data;
}

bool enqueue_service_args(JNIEnv* env, jobject at, jclass at_cls,
                          jobject token, jobject intent, int start_id) {
  jobject data = make_service_args_data(env, token, intent, start_id);
  if (!data)
    return false;
  bool sent = send_activity_thread_message(env, at, at_cls, "SERVICE_ARGS",
                                           0x73, data);
  env->DeleteLocalRef(data);
  return sent;
}

bool enqueue_stop_service(JNIEnv* env, jobject at, jclass at_cls,
                          jobject binder) {
  if (!env || !at || !at_cls || !binder)
    return false;
  // 0027b9e8 / 0027ace4: Handler.obtainMessage(STOP_SERVICE, binder) ->
  // sendToTarget().  The message payload is the created service token, not a
  // ServiceArgsData object.
  return send_activity_thread_message(env, at, at_cls, "STOP_SERVICE", 0x74,
                                      binder);
}

jobject make_create_service_data(JNIEnv* env, jobject token,
                                 jobject service_info, jobject compat,
                                 jobject intent) {
  jclass cls = env->FindClass("android/app/ActivityThread$CreateServiceData");
  if (!cls) {
    env->ExceptionClear();
    return nullptr;
  }
  jmethodID ctor = env->GetMethodID(cls, "<init>", "()V");
  jobject data = ctor ? env->NewObject(cls, ctor) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    data = nullptr;
  }
  if (data) {
    set_object_field_compat(env, cls, data,
                            "android/app/ActivityThread$CreateServiceData",
                            "token", "Landroid/os/IBinder;", token);
    set_object_field_compat(env, cls, data,
                            "android/app/ActivityThread$CreateServiceData",
                            "info", "Landroid/content/pm/ServiceInfo;",
                            service_info);
    if (compat)
      set_object_field_compat(env, cls, data,
                              "android/app/ActivityThread$CreateServiceData",
                              "compatInfo",
                              "Landroid/content/res/CompatibilityInfo;",
                              compat);
    if (intent)
      set_object_field_compat(env, cls, data,
                              "android/app/ActivityThread$CreateServiceData",
                              "intent", "Landroid/content/Intent;", intent);
  }
  env->DeleteLocalRef(cls);
  return data;
}

// 0027afe4 / 00293f80: scheduleCreateService through ApplicationThread when
// available; otherwise post a CREATE_SERVICE message through ActivityThread$H.
bool schedule_create_service(JNIEnv* env, jobject at, jclass at_cls,
                             jobject token, jobject service_info,
                             jobject compat, jobject intent) {
  if (!env || !at || !at_cls || !token || !service_info)
    return false;
  jmethodID get_thread = env->GetMethodID(
      at_cls, "getApplicationThread",
      "()Landroid/app/ActivityThread$ApplicationThread;");
  if (env->ExceptionCheck() || !get_thread) {
    env->ExceptionClear();
    get_thread = env->GetMethodID(at_cls, "getApplicationThread",
                                  "()Landroid/app/IApplicationThread;");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      get_thread = nullptr;
    }
  }
  if (!get_thread) {
    char get_thread_desc[256] = {};
    get_thread = framework_get_dynamic_method(
        env, "android/app/ActivityThread", "getApplicationThread", nullptr,
        get_thread_desc, sizeof(get_thread_desc));
  }
  jobject app_thread = get_thread ? env->CallObjectMethod(at, get_thread)
                                  : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    app_thread = nullptr;
  }
  bool scheduled = false;
  if (app_thread) {
    jclass thread_cls = env->GetObjectClass(app_thread);
    jmethodID mid = thread_cls
                        ? env->GetMethodID(
                              thread_cls, "scheduleCreateService",
                              "(Landroid/os/IBinder;Landroid/content/pm/"
                              "ServiceInfo;Landroid/content/res/"
                              "CompatibilityInfo;I)V")
                        : nullptr;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      mid = nullptr;
    }
    if (mid) {
      env->CallVoidMethod(app_thread, mid, token, service_info,
                          compat ? compat : nullptr, jint(0));
      if (env->ExceptionCheck())
        env->ExceptionClear();
      else
        scheduled = true;
    } else if (thread_cls) {
      mid = env->GetMethodID(
          thread_cls, "scheduleCreateService",
          "(Landroid/os/IBinder;Landroid/content/pm/ServiceInfo;"
          "Landroid/content/res/CompatibilityInfo;)V");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        mid = nullptr;
      }
      if (mid) {
        env->CallVoidMethod(app_thread, mid, token, service_info,
                            compat ? compat : nullptr);
        if (env->ExceptionCheck())
          env->ExceptionClear();
        else
          scheduled = true;
      }
    }
    if (!scheduled) {
      bool dynamic_static = false;
      char dynamic_desc[256] = {};
      jmethodID dynamic_mid = framework_get_dynamic_method(
          env, "android/app/ActivityThread$ApplicationThread",
          "scheduleCreateService", &dynamic_static, dynamic_desc,
          sizeof(dynamic_desc));
      const char* close = strchr(dynamic_desc, ')');
      if (dynamic_mid && !dynamic_static && close && close[1] == 'V') {
        env->CallVoidMethod(app_thread, dynamic_mid, token, service_info,
                            compat ? compat : nullptr, jint(0));
        if (env->ExceptionCheck())
          env->ExceptionClear();
        else
          scheduled = true;
      }
    }
    if (thread_cls)
      env->DeleteLocalRef(thread_cls);
    env->DeleteLocalRef(app_thread);
  }
  if (!scheduled) {
    jobject data =
        make_create_service_data(env, token, service_info, compat, intent);
    if (data) {
      scheduled = send_activity_thread_message(env, at, at_cls, "CREATE_SERVICE",
                                               0x72, data);
      env->DeleteLocalRef(data);
    }
  }
  return scheduled;
}

}  // namespace

namespace {

bool schedule_service_start_ack(JNIEnv* env, int start_id) {
  jobject host_app = zygote_current_application(env);
  if (!host_app)
    return false;
  jclass ack_cls =
      target_load_helper_class(env, host_app, "com.sanbuff.stub.ServiceStartAck");
  env->DeleteLocalRef(host_app);
  if (!ack_cls)
    return false;
  jmethodID ctor = env->GetMethodID(ack_cls, "<init>", "(I)V");
  if (env->ExceptionCheck())
    env->ExceptionClear();
  jobject ack = ctor ? env->NewObject(ack_cls, ctor, jint(start_id)) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    ack = nullptr;
  }
  bool posted = false;
  if (ack) {
    jclass looper_cls = env->FindClass("android/os/Looper");
    jclass handler_cls = env->FindClass("android/os/Handler");
    if (looper_cls && handler_cls) {
      jmethodID get_main = env->GetStaticMethodID(
          looper_cls, "getMainLooper", "()Landroid/os/Looper;");
      jmethodID h_ctor =
          env->GetMethodID(handler_cls, "<init>", "(Landroid/os/Looper;)V");
      jmethodID post = env->GetMethodID(
          handler_cls, "post", "(Ljava/lang/Runnable;)Z");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        get_main = h_ctor = post = nullptr;
      }
      jobject looper = get_main
                           ? env->CallStaticObjectMethod(looper_cls, get_main)
                           : nullptr;
      jobject handler = (looper && h_ctor)
                            ? env->NewObject(handler_cls, h_ctor, looper)
                            : nullptr;
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        handler = nullptr;
      }
      if (handler && post) {
        jboolean ok = env->CallBooleanMethod(handler, post, ack);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          ok = JNI_FALSE;
        }
        posted = ok != JNI_FALSE;
      }
      if (handler)
        env->DeleteLocalRef(handler);
      if (looper)
        env->DeleteLocalRef(looper);
    }
    if (env->ExceptionCheck())
      env->ExceptionClear();
    if (looper_cls)
      env->DeleteLocalRef(looper_cls);
    if (handler_cls)
      env->DeleteLocalRef(handler_cls);
    env->DeleteLocalRef(ack);
  }
  env->DeleteLocalRef(ack_cls);
  return posted;
}

bool get_current_activity_thread(JNIEnv* env, jobject* out_at, jclass* out_cls) {
  if (!env || !out_at || !out_cls)
    return false;
  jclass at_cls = env->FindClass("android/app/ActivityThread");
  if (!at_cls) {
    env->ExceptionClear();
    return false;
  }
  jmethodID current = framework_get_method(
      env, "android/app/ActivityThread", "currentActivityThread",
      "()Landroid/app/ActivityThread;", true);
  if (!current)
    current = env->GetStaticMethodID(at_cls, "currentActivityThread",
                                     "()Landroid/app/ActivityThread;");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    current = nullptr;
  }
  jobject at = current ? env->CallStaticObjectMethod(at_cls, current) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    at = nullptr;
  }
  if (!at) {
    env->DeleteLocalRef(at_cls);
    return false;
  }
  *out_at = at;
  *out_cls = at_cls;
  return true;
}

// 00298548 -> 0026c61c: a started service reported completion.  Consume the
// pending start record for `start_id`, update the service completion
// reference and global latest completion, release the pending reference and
// finish a deferred stop if one was requested while the start was pending.
bool service_complete_internal(JNIEnv* env, int start_id,
                               jobject completion_obj = nullptr) {
  char cls[256] = {};
  bool completed = false;
  int remaining_refs = 0;
  bool deferred_stop = false;
  pthread_mutex_lock(&g_service_mutex);
  completed = service_pending_complete_locked(
      env, nullptr, completion_obj, start_id, cls, sizeof(cls));
  // A failed confirmation (for example NewGlobalRef failure) leaves the
  // pending start and its reference intact; the acknowledgement cannot be
  // treated as a completed start in that case.
  if (completed) {
    int slot_idx = service_slot_find_locked(cls);
    if (slot_idx >= 0) {
      ServiceSlot& slot = g_service_slots[slot_idx];
      deferred_stop = (slot.running == 0);
      int ref_idx = service_ref_find_locked(cls);
      remaining_refs = ref_idx >= 0 ? g_service_refs[ref_idx].count : 0;
    }
  }
  pthread_mutex_unlock(&g_service_mutex);
  if (!completed)
    return false;
  if (cls[0])
    service_ref_dec(cls);
  if (cls[0] && deferred_stop && remaining_refs <= 1) {
    jobject at = nullptr;
    jclass at_cls = nullptr;
    if (get_current_activity_thread(env, &at, &at_cls)) {
      engine_stub_stop_service(env, at, at_cls, cls, -1);
      env->DeleteLocalRef(at);
      env->DeleteLocalRef(at_cls);
    }
  }
  return true;
}
}  // namespace

void engine_stub_service_complete(JNIEnv* env, int start_id,
                                  jobject completion_obj) {
  if (!env)
    return;
  service_complete_internal(env, start_id, completion_obj);
}

void engine_stub_svc_args(JNIEnv* env, jobject args, int code,
                          jobject service_obj) {
  // 0x2981c8: check engine initialization and process role ("svc") before
  // processing the request fields.  Original 0x2981c8 also rejects a null
  // Intent payload, so a missing-Intent restart dispatches nothing and
  // StubService reports START_NOT_STICKY (2); Android will not sticky-restart
  // a service that returned 2.
  if (!env || !args)
    return;
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (!g_property_bridge_connected)
    return;
  if (strcmp(stub_role_from_cmdline(), "svc") != 0)
    return;

  char cls[256] = {};
  if (!intent_get_string_extra(env, args, "TARGET_SERVICE_CLASS", cls,
                               sizeof(cls)) ||
      !cls[0]) {
    env->ExceptionClear();
    return;
  }
  if (cls[0] == '.' && g_target_package[0]) {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", g_target_package, cls);
    snprintf(cls, sizeof(cls), "%s", expanded);
  }
  g_svc_start_id = code;
  snprintf(g_svc_service_class, sizeof(g_svc_service_class), "%s", cls);
  if (env->ExceptionCheck())
    env->ExceptionClear();

  char start_pkg[256] = {};
  char start_apk[1024] = {};
  if (intent_get_string_extra(env, args, "TARGET_PACKAGE", start_pkg,
                              sizeof(start_pkg)) &&
      intent_get_string_extra(env, args, "TARGET_APK", start_apk,
                              sizeof(start_apk)) &&
      start_pkg[0] && start_apk[0] &&
      (strcmp(start_pkg, g_target_package) != 0 ||
       strcmp(start_apk, g_target_apk) != 0)) {
    engine_configure_from_intent(env, args);
  }
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (!g_target_package[0] || !g_target_apk[0]) {
    jobject launch = nullptr;
    if (current_launch_intent(env, &launch)) {
      engine_configure_from_intent(env, launch);
      env->DeleteLocalRef(launch);
    }
  }
  if (!g_target_package[0] || !g_target_apk[0] ||
      access(g_target_apk, R_OK) != 0) {
    return;
  }

  engine_exempt_hidden_api(env);

  // 0x26c32c: VDSK_ORIG_INTENT is required; without it the service start is
  // not dispatched.
  jobject service_intent = nullptr;
  jclass intent_cls = env->FindClass("android/content/Intent");
  if (intent_cls) {
    jmethodID get_parcelable = env->GetMethodID(
        intent_cls, "getParcelableExtra",
        "(Ljava/lang/String;)Landroid/os/Parcelable;");
    if (get_parcelable) {
      jstring key = env->NewStringUTF("VDSK_ORIG_INTENT");
      jobject orig = env->CallObjectMethod(args, get_parcelable, key);
      if (key)
        env->DeleteLocalRef(key);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        orig = nullptr;
      }
      service_intent = orig;
    } else {
      env->ExceptionClear();
    }
    env->DeleteLocalRef(intent_cls);
  } else {
    env->ExceptionClear();
  }
  if (!service_intent)
    return;

  // XRDroid hosted service path: the generated guest Service subclass already
  // exists and forwards its start through nativeExc(22) with this marker.
  // Record the start in the original service/pending/reference tables and
  // post ServiceStartAck, without asking ActivityThread to instantiate a
  // second Service instance.
  bool hosted_service = false;
  {
    jclass intent_cls2 = env->FindClass("android/content/Intent");
    if (intent_cls2) {
      jmethodID get_boolean = env->GetMethodID(
          intent_cls2, "getBooleanExtra", "(Ljava/lang/String;Z)Z");
      if (get_boolean) {
        jstring key = env->NewStringUTF("XRDROID_HOSTED_SERVICE");
        hosted_service =
            env->CallBooleanMethod(args, get_boolean, key, JNI_FALSE) == JNI_TRUE;
        if (key)
          env->DeleteLocalRef(key);
      }
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        hosted_service = false;
      }
      env->DeleteLocalRef(intent_cls2);
    } else if (env->ExceptionCheck()) {
      env->ExceptionClear();
    }
  }
  if (hosted_service) {
    pthread_mutex_lock(&g_service_mutex);
    int slot_idx = service_slot_find_locked(cls);
    if (slot_idx < 0) {
      slot_idx = service_slot_alloc_locked();
      if (slot_idx >= 0)
        service_slot_store_locked(env, slot_idx, cls, nullptr, code);
    }
    jobject new_service_ref =
        service_obj ? env->NewGlobalRef(service_obj) : nullptr;
    if (slot_idx >= 0) {
      ServiceSlot& slot = g_service_slots[slot_idx];
      slot.hosted = true;
      slot.running = 1;
      slot.start_id = code;
      if (new_service_ref) {
        if (slot.service_ref) {
          jboolean same = service_obj
                              ? env->IsSameObject(slot.service_ref, service_obj)
                              : JNI_FALSE;
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            same = JNI_FALSE;
          }
          if (same == JNI_TRUE) {
            env->DeleteGlobalRef(new_service_ref);
            new_service_ref = nullptr;
          } else {
            env->DeleteGlobalRef(slot.service_ref);
            slot.service_ref = new_service_ref;
            new_service_ref = nullptr;
          }
        } else {
          slot.service_ref = new_service_ref;
          new_service_ref = nullptr;
        }
      }
      service_slot_touch_locked(slot_idx);
      // Only valid slots get a pending start; otherwise an orphan pending
      // record could shadow another service's acknowledgement.
      service_pending_append_locked(cls, code);
    }
    pthread_mutex_unlock(&g_service_mutex);
    if (new_service_ref)
      env->DeleteGlobalRef(new_service_ref);
    if (slot_idx >= 0) {
      service_ref_inc(cls);
      if (!schedule_service_start_ack(env, code)) {
        pthread_mutex_lock(&g_service_mutex);
        service_pending_remove_start_locked(cls, code);
        pthread_mutex_unlock(&g_service_mutex);
        service_ref_dec(cls);
      }
      venture::log::info("xrdroid", "Hosted service start class={} startId={}", cls,
                         code);
    }
    env->DeleteLocalRef(service_intent);
    return;
  }

  jobject at = nullptr;
  jclass at_cls = nullptr;
  if (!get_current_activity_thread(env, &at, &at_cls)) {
    env->DeleteLocalRef(service_intent);
    return;
  }

  // 0x26c00c: find an existing service record by class, otherwise create it.
  jobject token_local = nullptr;
  int existing_idx = -1;
  pthread_mutex_lock(&g_service_mutex);
  existing_idx = service_slot_find_locked(cls);
  if (existing_idx >= 0) {
    service_slot_touch_locked(existing_idx);
    ServiceSlot& slot = g_service_slots[existing_idx];
    slot.start_id = code;
    if (!slot.running)
      slot.running = 1;
    if (slot.token)
      token_local = env->NewLocalRef(slot.token);
  }
  pthread_mutex_unlock(&g_service_mutex);

  if (!token_local) {
    // Serialize first-time creation of the same service: find/create/register
    // stays atomic with respect to other concurrent first requests.
    pthread_mutex_lock(&g_service_create_mutex);
    pthread_mutex_lock(&g_service_mutex);
    existing_idx = service_slot_find_locked(cls);
    if (existing_idx >= 0) {
      service_slot_touch_locked(existing_idx);
      ServiceSlot& slot = g_service_slots[existing_idx];
      slot.start_id = code;
      if (!slot.running)
        slot.running = 1;
      if (slot.token)
        token_local = env->NewLocalRef(slot.token);
    }
    pthread_mutex_unlock(&g_service_mutex);

    if (!token_local) {
      jobject host_app = zygote_current_application(env);
      jobject app_info = make_target_application_info(env, host_app);
      if (host_app)
        env->DeleteLocalRef(host_app);
      jclass si_cls = env->FindClass("android/content/pm/ServiceInfo");
      jobject service_info = nullptr;
      if (si_cls) {
        jmethodID ctor = env->GetMethodID(si_cls, "<init>", "()V");
        if (ctor)
          service_info = env->NewObject(si_cls, ctor);
        if (service_info) {
          set_string_field(env, si_cls, service_info, "name", cls);
          set_string_field(env, si_cls, service_info, "packageName",
                           g_target_package);
          set_string_field(env, si_cls, service_info, "processName",
                           g_target_package);
          set_object_field(env, si_cls, service_info, "applicationInfo",
                           "Landroid/content/pm/ApplicationInfo;", app_info);
          jfieldID enabled = find_field(env, si_cls, "enabled", "Z");
          if (enabled)
            env->SetBooleanField(service_info, enabled, JNI_TRUE);
        } else if (env->ExceptionCheck()) {
          env->ExceptionClear();
        }
        env->DeleteLocalRef(si_cls);
      } else {
        env->ExceptionClear();
      }
      if (app_info)
        env->DeleteLocalRef(app_info);

      jclass binder_cls = env->FindClass("android/os/Binder");
      jobject binder = nullptr;
      if (binder_cls) {
        jmethodID ctor = env->GetMethodID(binder_cls, "<init>", "()V");
        if (ctor)
          binder = env->NewObject(binder_cls, ctor);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          binder = nullptr;
        }
        env->DeleteLocalRef(binder_cls);
      } else {
        env->ExceptionClear();
      }

      jobject compat = nullptr;
      jclass compat_cls = env->FindClass("android/content/res/CompatibilityInfo");
      if (compat_cls) {
        jfieldID def = env->GetStaticFieldID(
            compat_cls, "DEFAULT_COMPATIBILITY_INFO",
            "Landroid/content/res/CompatibilityInfo;");
        if (def)
          compat = env->GetStaticObjectField(compat_cls, def);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          compat = nullptr;
        }
        env->DeleteLocalRef(compat_cls);
      } else {
        env->ExceptionClear();
      }

      if (binder && service_info) {
        jobject token_global = env->NewGlobalRef(binder);
        bool scheduled = token_global &&
                         schedule_create_service(env, at, at_cls, binder,
                                                 service_info, compat,
                                                 service_intent);
        if (scheduled) {
          pthread_mutex_lock(&g_service_mutex);
          int idx = service_slot_find_locked(cls);
          if (idx < 0) {
            idx = service_slot_alloc_locked();
            if (idx >= 0)
              service_slot_store_locked(env, idx, cls, token_global, code);
            else
              env->DeleteGlobalRef(token_global);
          } else {
            ServiceSlot& slot = g_service_slots[idx];
            if (slot.token != token_global) {
              if (slot.token)
                env->DeleteGlobalRef(slot.token);
              slot.token = token_global;
            } else {
              env->DeleteGlobalRef(token_global);
            }
            slot.start_id = code;
            slot.running = 1;
            service_slot_touch_locked(idx);
          }
          if (idx >= 0 && g_service_slots[idx].token) {
            token_local = env->NewLocalRef(g_service_slots[idx].token);
            service_token_save_locked(env, cls, g_service_slots[idx].token);
          }
          pthread_mutex_unlock(&g_service_mutex);
        } else if (token_global) {
          env->DeleteGlobalRef(token_global);
        }
      }
      if (binder)
        env->DeleteLocalRef(binder);
      if (service_info)
        env->DeleteLocalRef(service_info);
      if (compat)
        env->DeleteLocalRef(compat);
    }
    pthread_mutex_unlock(&g_service_create_mutex);
  }

  if (token_local) {
    // 0x27bdb8 -> 0x27b564: post ServiceArgsData through ActivityThread$H
    // (SERVICE_ARGS), then record the pending start and observe completion.
    if (enqueue_service_args(env, at, at_cls, token_local, service_intent,
                             code)) {
      pthread_mutex_lock(&g_service_mutex);
      service_pending_append_locked(cls, code);
      pthread_mutex_unlock(&g_service_mutex);
      service_ref_inc(cls);
      // A completion is only recorded when the main-looper acknowledgement
      // actually runs.  If the acknowledgement cannot be posted it can never
      // arrive, so release the pending record and its reference instead of
      // leaving them behind forever.
      if (!schedule_service_start_ack(env, code)) {
        pthread_mutex_lock(&g_service_mutex);
        service_pending_remove_start_locked(cls, code);
        pthread_mutex_unlock(&g_service_mutex);
        service_ref_dec(cls);
      }
    }
    env->DeleteLocalRef(token_local);
  }

  env->DeleteLocalRef(service_intent);
  env->DeleteLocalRef(at);
  if (at_cls)
    env->DeleteLocalRef(at_cls);
  if (env->ExceptionCheck())
    env->ExceptionClear();
}

// 0x26dbc8: stop a service only when it is running and (for a non-negative
// startId) the requested startId matches the latest one.  While bind-class
// references remain the record stays alive and no stop message is sent.
// With zero references the saved service token is handed to
// scheduleStopService; failure keeps the record and reports failure.
bool engine_stub_stop_service(JNIEnv* env, jobject at, jclass at_cls,
                              const char* cls, int start_id) {
  if (!env || !at || !at_cls || !cls || !*cls)
    return false;
  pthread_mutex_lock(&g_service_mutex);
  int idx = service_slot_find_locked(cls);
  if (idx < 0 || (start_id >= 0 && start_id != g_service_slots[idx].start_id)) {
    pthread_mutex_unlock(&g_service_mutex);
    return true;
  }
  int saved_start = g_service_slots[idx].start_id;
  bool was_running = g_service_slots[idx].running != 0;
  int refs = 0;
  int ref_idx = service_ref_find_locked(cls);
  if (ref_idx >= 0)
    refs = g_service_refs[ref_idx].count;
  if (!was_running && refs > 0) {
    // A stop was already requested while references are still held.
    pthread_mutex_unlock(&g_service_mutex);
    return true;
  }
  if (g_service_slots[idx].hosted) {
    // Java owns the hosted Service instance; clear the original record
    // without sending ActivityThread STOP_SERVICE for an unregistered token.
    if (was_running)
      g_service_slots[idx].running = 0;
    if (refs <= 0) {
      service_pending_remove_class_locked(cls);
      service_slot_release_locked(env, idx);
    }
    pthread_mutex_unlock(&g_service_mutex);
    return true;
  }
  if (was_running)
    g_service_slots[idx].running = 0;
  jobject binder_local = nullptr;
  if (refs <= 0) {
    jobject saved = service_token_peek_locked(cls);
    if (!saved)
      saved = g_service_slots[idx].token;
    if (saved)
      binder_local = env->NewLocalRef(saved);
  }
  pthread_mutex_unlock(&g_service_mutex);

  if (refs > 0)
    return true;

  bool sent = binder_local
                  ? enqueue_stop_service(env, at, at_cls, binder_local)
                  : false;
  if (!sent) {
    if (binder_local)
      env->DeleteLocalRef(binder_local);
    pthread_mutex_lock(&g_service_mutex);
    int again = service_slot_find_locked(cls);
    if (again >= 0 && g_service_slots[again].start_id == saved_start &&
        was_running)
      g_service_slots[again].running = 1;
    pthread_mutex_unlock(&g_service_mutex);
    return false;
  }

  pthread_mutex_lock(&g_service_mutex);
  service_token_clear_locked(env, cls);
  service_pending_remove_class_locked(cls);
  int again = service_slot_find_locked(cls);
  if (again >= 0)
    service_slot_release_locked(env, again);
  pthread_mutex_unlock(&g_service_mutex);
  if (binder_local)
    env->DeleteLocalRef(binder_local);
  return true;
}

int engine_stub_service_ref_count(const char* cls) {
  return service_ref_get(cls);
}

// Entry for a stop requested through VApp.nativeExc(25, service, null, null).
// Resolves the hosted Service instance back to its class-owned record, so the
// Java bridge does not need to mirror the service table.
bool engine_stub_stop_service_instance(JNIEnv* env, jobject service) {
  if (!env || !service)
    return false;
  char cls[256] = {};
  bool found = false;
  pthread_mutex_lock(&g_service_mutex);
  for (int i = 0; i < g_service_capacity; i++) {
    ServiceSlot& slot = g_service_slots[i];
    if (!slot.used || !slot.service_ref)
      continue;
    jboolean same = env->IsSameObject(slot.service_ref, service);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      same = JNI_FALSE;
    }
    if (same != JNI_TRUE)
      continue;
    found = true;
    snprintf(cls, sizeof(cls), "%s", slot.cls);
    bool hosted = slot.hosted;
    int refs = 0;
    int ref_idx = service_ref_find_locked(cls);
    if (ref_idx >= 0)
      refs = g_service_refs[ref_idx].count;
    if (hosted) {
      slot.running = 0;
      if (refs <= 0) {
        service_pending_remove_class_locked(cls);
        service_slot_release_locked(env, i);
      }
    }
    break;
  }
  pthread_mutex_unlock(&g_service_mutex);
  return found;
}

// Entry for a stop requested through VApp.nativeExc(25, cls, startId).
bool engine_stub_stop_service_by_name(JNIEnv* env, const char* cls,
                                      int start_id) {
  if (!env || !cls || !*cls)
    return false;
  jobject at = nullptr;
  jclass at_cls = nullptr;
  if (!get_current_activity_thread(env, &at, &at_cls))
    return false;
  bool ok = engine_stub_stop_service(env, at, at_cls, cls, start_id);
  env->DeleteLocalRef(at);
  env->DeleteLocalRef(at_cls);
  return ok;
}

}  // namespace desk
