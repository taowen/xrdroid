// debug.vdesk device profiles, WebJS/WebSummary.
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

}  // namespace desk
