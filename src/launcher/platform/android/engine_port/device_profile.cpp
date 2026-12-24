// debug.vdesk device profiles, WebJS/WebSummary.
//
// Part of the engine runtime; module layout documented in engine_internal.h.
//
// Mirrors Sanbuff 1.6 libnative:
//   0x191784  profile scratch (allocator/context)
//   0x1918b4  lookup: p9 -> static table, otherwise devcfg/profiles.json pack
//             first (0x195bc4), then static p1..p9 (0x3480c8)
//   0x19150c  apply profile into the inline property state
//   0x19449c  window metrics (wnd_w, wnd_h, dpi)
//   0x1946b8  profile summary text
//   0x194e18  WebView fingerprint injection script
//   0x1949a4  WebView profile summary text

#include "engine_internal.h"
#include "common/json.h"
#include "common/log.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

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

void fill_from_static(const StaticProfile& s, TargetProfile* out) {
  auto copy = [](std::string& dst, const char* src) {
    dst = src ? src : "";
  };
  out->id = s.name;
  copy(out->model, s.model);
  copy(out->brand, s.brand);
  copy(out->manufacturer, s.manufacturer);
  copy(out->device, s.device);
  copy(out->product, s.product);
  copy(out->board, s.board);
  copy(out->fingerprint, s.fingerprint);
  copy(out->build_id, s.build_tag);
  copy(out->display_id, s.display);
  copy(out->version_release, s.release_version);
  copy(out->version_incremental, s.incremental);
  copy(out->security_patch, s.patch);
  out->scr_w = s.width;
  out->scr_h = s.height;
  out->dpi = s.density;
  out->wnd_w = s.window_width;
  out->wnd_h = s.window_height;
  copy(out->gpu_vendor, s.gpu_vendor);
  copy(out->gpu_renderer, s.gpu_renderer);
  out->cores = s.cores;
  out->mem_mb = s.memory_mb;
  out->audio_rate = s.audio_hz;
  out->audio_frames = s.audio_frames;
  copy(out->timezone, s.timezone);
  copy(out->locale, s.locale);
  out->storage_total_mb = s.storage_total_mb;
  out->storage_free_mb = s.storage_free_mb;
  copy(out->web_ua, s.user_agent);
  copy(out->web_platform, s.platform);
}

// 0x195bc4: profile pack lookup.  The pack ships as devcfg/profiles.json in
// the host files directory (Sanbuff hardcodes /data/user/0/com.vdesk).
bool read_profile_pack(const char* name, TargetProfile* out) {
  if (!name || !*name || !out)
    return false;
  char path[760] = {};
  if (!build_private_path("devcfg/profiles.json", path, sizeof(path)))
    return false;
  FILE* fp = fopen(path, "rb");
  if (!fp)
    return false;
  fseek(fp, 0, SEEK_END);
  long size = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  if (size < 1 || size > 0x400000) {
    fclose(fp);
    return false;
  }
  std::string text(static_cast<size_t>(size), '\0');
  size_t got = fread(&text[0], 1, static_cast<size_t>(size), fp);
  fclose(fp);
  if (got != static_cast<size_t>(size))
    return false;
  try {
    auto json = venture::parse_json(text);
    const auto& profiles = venture::field(json, "profiles");
    if (!profiles.is_array())
      return false;
    auto string_field = [](const venture::Json& o, const char* key) -> std::string {
      const auto& v = venture::field(o, key);
      return v.is_string() ? v.get<std::string>() : std::string();
    };
    auto int_field = [](const venture::Json& o, const char* key) -> int {
      const auto& v = venture::field(o, key);
      if (v.is_number_integer())
        return static_cast<int>(v.get<long long>());
      if (v.is_number_unsigned())
        return static_cast<int>(v.get<unsigned long long>());
      if (v.is_number_float())
        return static_cast<int>(v.get<double>());
      if (v.is_string()) {
        const auto s = v.get<std::string>();
        return static_cast<int>(strtol(s.c_str(), nullptr, 10));
      }
      return 0;
    };
    auto long_field = [](const venture::Json& o, const char* key) -> long {
      const auto& v = venture::field(o, key);
      if (v.is_number_integer())
        return static_cast<long>(v.get<long long>());
      if (v.is_number_unsigned())
        return static_cast<long>(v.get<unsigned long long>());
      if (v.is_number_float())
        return static_cast<long>(v.get<double>());
      if (v.is_string()) {
        const auto s = v.get<std::string>();
        return strtol(s.c_str(), nullptr, 10);
      }
      return 0;
    };
    for (const auto& entry : profiles) {
      if (!entry.is_object())
        continue;
      if (string_field(entry, "id") != name)
        continue;
      TargetProfile p;
      p.id = name;
      p.model = string_field(entry, "model");
      p.brand = string_field(entry, "brand");
      p.manufacturer = string_field(entry, "manufacturer");
      p.device = string_field(entry, "device");
      p.product = string_field(entry, "product");
      p.board = string_field(entry, "board");
      p.fingerprint = string_field(entry, "fingerprint");
      p.build_id = string_field(entry, "build_id");
      p.display_id = string_field(entry, "display_id");
      p.version_release = string_field(entry, "version_release");
      p.version_incremental = string_field(entry, "version_incremental");
      p.security_patch = string_field(entry, "security_patch");
      p.gpu_vendor = string_field(entry, "gpu_vendor");
      p.gpu_renderer = string_field(entry, "gpu_renderer");
      p.timezone = string_field(entry, "timezone");
      p.locale = string_field(entry, "locale");
      p.web_ua = string_field(entry, "web_ua");
      p.web_platform = string_field(entry, "web_platform");
      p.scr_w = int_field(entry, "scr_w");
      p.scr_h = int_field(entry, "scr_h");
      p.dpi = int_field(entry, "dpi");
      p.wnd_w = int_field(entry, "wnd_w");
      p.wnd_h = int_field(entry, "wnd_h");
      p.cores = int_field(entry, "cores");
      p.mem_mb = int_field(entry, "mem_mb");
      p.audio_rate = int_field(entry, "audio_rate");
      p.audio_frames = int_field(entry, "audio_frames");
      p.storage_total_mb = long_field(entry, "storage_total_mb");
      p.storage_free_mb = long_field(entry, "storage_free_mb");
      *out = std::move(p);
      return true;
    }
  } catch (const std::exception&) {
    return false;
  }
  return false;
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

bool profile_is_native(const char* name) {
  return name && (strcmp(name, "p0") == 0 || strcmp(name, "native") == 0);
}

// 0x1918b4.  p9 skips the pack and always resolves from the static table;
// every other id consults devcfg/profiles.json first and falls back to the
// static p1..p9 table.
bool resolve_target_profile(const char* name, TargetProfile* out) {
  if (!out)
    return false;
  if (!name || !*name)
    return false;
  if (strcmp(name, "p9") != 0) {
    if (read_profile_pack(name, out))
      return true;
  }
  const StaticProfile* p = find_static_profile(name);
  if (!p)
    return false;
  fill_from_static(*p, out);
  return true;
}

// 0x19449c: remote display metrics.  The output triple is (wnd_w, wnd_h,
// dpi); the packed profile stores scr_w at +0x68, scr_h at +0x6c, dpi at
// +0x70, wnd_w at +0x74 and wnd_h at +0x78.  Native/unknown profiles fail
// and leave the output values untouched.
int engine_profile_metrics(const char* name, int* width, int* height,
                           int* density) {
  if (!name || !*name || !width || !height || !density)
    return -1;
  if (profile_is_native(name))
    return -1;
  TargetProfile p;
  if (!resolve_target_profile(name, &p))
    return -1;
  *width = p.wnd_w;
  *height = p.wnd_h;
  *density = p.dpi;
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
  if (profile_is_native(name)) {
    snprintf(out, size,
             "系统原生（不伪造）\n机型 / 构建 / 屏幕 / 硬件均使用本机真实值");
    return 0;
  }
  TargetProfile p;
  if (!resolve_target_profile(name, &p))
    return -1;
  snprintf(
      out, size,
      "机型：%s\n品牌：%s / %s\n构建：%s（Android %s，安全补丁 %s）\n"
      "指纹：%s\n屏幕：%dx%d @%ddpi（窗口 %dx%d）\nGPU：%s %s\n"
      "CPU / 内存：%d 核 / %d MB\n音频：%d Hz / %d frames\n"
      "时区 / 语言：%s / %s\n存储：总 %ld MB / 剩 %ld MB",
      p.model.c_str(), p.brand.c_str(), p.manufacturer.c_str(),
      p.version_incremental.c_str(), p.version_release.c_str(),
      p.security_patch.c_str(), p.fingerprint.c_str(), p.scr_w, p.scr_h,
      p.dpi, p.wnd_w, p.wnd_h, p.gpu_vendor.c_str(), p.gpu_renderer.c_str(),
      p.cores, p.mem_mb, p.audio_rate, p.audio_frames, p.timezone.c_str(),
      p.locale.c_str(), p.storage_total_mb, p.storage_free_mb);
  return 0;
}

// 0x195888 / 0x1958bc - WebView profile user agent.
int engine_profile_user_agent(const char* name, char* out, size_t size) {
  if (!out || size < 0x40 || !name || !*name)
    return -1;
  out[0] = '\0';
  if (profile_is_native(name))
    return 0;
  TargetProfile p;
  if (!resolve_target_profile(name, &p))
    return -1;
  if (!p.web_ua.empty()) {
    snprintf(out, size, "%s", p.web_ua.c_str());
    return static_cast<int>(strlen(out));
  }
  const char* version =
      p.version_release.empty() ? "10" : p.version_release.c_str();
  snprintf(out, size,
           "Mozilla/5.0 (Linux; Android %s; %s Build/%s; wv) "
           "AppleWebKit/537.36 (KHTML, like Gecko) Version/4.0 "
           "Chrome/80.0.3987.99 Mobile Safari/537.36",
           version, p.model.c_str(), p.build_id.c_str());
  return static_cast<int>(strlen(out));
}

// 0x194e18 - WebView fingerprint injection script, returns its byte length.
int engine_profile_webjs(const char* name, char* out, size_t size) {
  if (!out || size < 0x40 || !name || !*name)
    return -1;
  out[0] = '\0';
  if (profile_is_native(name))
    return -1;
  TargetProfile p;
  if (!resolve_target_profile(name, &p))
    return -1;

  int density = p.dpi < 1 ? 160 : p.dpi;
  int css_width = static_cast<int>((static_cast<double>(p.scr_w) * 160.0) /
                                       density +
                                   0.5);
  int css_height = static_cast<int>((static_cast<double>(p.scr_h) * 160.0) /
                                        density +
                                    0.5);
  int max_touch = (p.web_platform == "Win32") ? 0 : 5;

  double mem_gb = static_cast<double>(p.mem_mb) / 1024.0;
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

  long heap_bytes = (static_cast<long>(p.mem_mb) / 2) << 20;
  uint32_t seed = 0x811c9dc5u;
  for (const unsigned char* c =
           reinterpret_cast<const unsigned char*>(name);
       *c; ++c) {
    seed = (seed ^ *c) * 0x1000193u;
  }

  const char* js_platform =
      p.web_platform.empty() ? "Linux armv8l" : p.web_platform.c_str();
  const char* locale = p.locale.empty() ? "zh-CN" : p.locale.c_str();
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
      js_platform, p.cores, memory_text, locale, locale, languages, max_touch,
      css_width, css_height, css_width, css_height,
      static_cast<double>(density) / 160.0);
  if (max_touch < 1)
    append_text(out, size, &len,
                "try{delete window.ontouchstart;}catch(e){}");
  else
    append_text(out, size, &len,
                "defw(window,'ontouchstart',null);");
  if (!p.web_ua.empty())
    append_text(
        out, size, &len,
        "def(navigator,'userAgent',\"%s\");def(navigator,'appVersion',\"%s\");",
        p.web_ua.c_str(), p.web_ua.c_str());
  const char* timezone =
      p.timezone.empty() ? "Asia/Shanghai" : p.timezone.c_str();
  append_text(
      out, size, &len,
      "try{var ro=Intl.DateTimeFormat.prototype.resolvedOptions;Intl.DateTimeFormat.prototype.resolvedOptions=function(){var r=ro.call(this);try{r.timeZone=\"%s\";}catch(e){}return r;};}catch(e){}try{if(performance.memory){def(performance.memory,'jsHeapSizeLimit',%ld);def(performance.memory,'totalJSHeapSize',%ld);}}catch(e){}",
      timezone, heap_bytes, heap_bytes);
  if (!p.gpu_vendor.empty() && !p.gpu_renderer.empty()) {
    append_text(
        out, size, &len,
        "try{var gp=WebGLRenderingContext.prototype.getParameter;WebGLRenderingContext.prototype.getParameter=function(q){if(q===37445)return \"%s\";if(q===37446)return \"%s\";if(q===7936)return \"%s\";if(q===7937)return \"%s\";return gp.apply(this,arguments);};}catch(e){}",
        p.gpu_vendor.c_str(), p.gpu_renderer.c_str(), p.gpu_vendor.c_str(),
        p.gpu_renderer.c_str());
    append_text(
        out, size, &len,
        "try{if(window.WebGL2RenderingContext){var gp2=WebGL2RenderingContext.prototype.getParameter;WebGL2RenderingContext.prototype.getParameter=function(q){if(q===37445)return \"%s\";if(q===37446)return \"%s\";return gp2.apply(this,arguments);};}}catch(e){}",
        p.gpu_vendor.c_str(), p.gpu_renderer.c_str());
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
  if (profile_is_native(name)) {
    snprintf(out, size, "WebView：不注入（系统原生档案）");
    return 0;
  }
  TargetProfile p;
  if (!resolve_target_profile(name, &p))
    return -1;
  int density = p.dpi < 1 ? 160 : p.dpi;
  int css_width =
      static_cast<int>((static_cast<double>(p.scr_w) * 160.0) / density + 0.5);
  int css_height =
      static_cast<int>((static_cast<double>(p.scr_h) * 160.0) / density + 0.5);
  bool has_gpu = !p.gpu_vendor.empty() && !p.gpu_renderer.empty();
  const char* gpu_first = has_gpu ? p.gpu_vendor.c_str() : "跟随本机";
  const char* gpu_sep = has_gpu ? " / " : "";
  const char* gpu_second = has_gpu ? p.gpu_renderer.c_str() : "";
  const char* timezone =
      p.timezone.empty() ? "Asia/Shanghai" : p.timezone.c_str();
  snprintf(
      out, size,
      "navigator.*：覆盖主要 navigator 指纹\n"
      "screen：%dx%d @%.2fx（物理 %dx%d）\n"
      "Intl 时区：%s\nWebGL：%s%s%s\n"
      "AudioContext：%d Hz / %d frames（跟随设备音频层）\n"
      "canvas·音频噪声：按档案 id 派生（同设备稳定）",
      css_width, css_height, static_cast<double>(density) / 160.0, p.scr_w,
      p.scr_h, timezone, gpu_first, gpu_sep, gpu_second, p.audio_rate,
      p.audio_frames);
  return 0;
}

}  // namespace desk
