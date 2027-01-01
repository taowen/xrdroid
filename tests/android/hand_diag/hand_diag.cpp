// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone PICO Space Pro OpenXR hand-tracking diagnostic app.
// Talks directly to libopenxr_loader.so (no Venture compatibility layer) and
// displays + logs raw XR_FB_hand_tracking_aim, XR_FB_hand_tracking_scale,
// XR_EXT_hand_interaction, and XR_EXT_hand_tracking joint distances.
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

constexpr const char* kTag = "XRdroidHandDiag";
constexpr int kHudW = 1024;
constexpr int kHudH = 576;
constexpr int kProjSize = 64;

std::atomic<bool> g_stop{false};
FILE* g_log_file = nullptr;
std::chrono::steady_clock::time_point g_t0;

int64_t elapsed_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - g_t0)
      .count();
}

void open_log(const std::string& dir) {
  if (g_log_file) {
    std::fclose(g_log_file);
    g_log_file = nullptr;
  }
  if (!dir.empty()) {
    const std::string path = dir + "/hand_diag.log";
    g_log_file = std::fopen(path.c_str(), "w");
    __android_log_print(ANDROID_LOG_INFO, kTag, "log path: %s (opened=%d)", path.c_str(),
                        g_log_file != nullptr ? 1 : 0);
  }
}

void close_log() {
  if (g_log_file) {
    std::fflush(g_log_file);
    std::fclose(g_log_file);
    g_log_file = nullptr;
  }
}

void logf(const char* fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  __android_log_print(ANDROID_LOG_INFO, kTag, "%s", buf);
  if (g_log_file) {
    std::fprintf(g_log_file, "%s\n", buf);
    std::fflush(g_log_file);
  }
}

template <typename F>
F load_fn(PFN_xrGetInstanceProcAddr gipa, XrInstance instance, const char* name) {
  PFN_xrVoidFunction fn = nullptr;
  if (!gipa || XR_FAILED(gipa(instance, name, &fn))) return nullptr;
  return reinterpret_cast<F>(fn);
}

// Compact 5x7 ASCII font (columns left-to-right, 7 bits high, bit 0 = top row).
const uint8_t* glyph5x7(char c) {
  static constexpr uint8_t kEmpty[5] = {0, 0, 0, 0, 0};
  if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  switch (c) {
    case ' ': { static constexpr uint8_t g[5] = {0x00, 0x00, 0x00, 0x00, 0x00}; return g; }
    case '!': { static constexpr uint8_t g[5] = {0x00, 0x00, 0x5F, 0x00, 0x00}; return g; }
    case '"': { static constexpr uint8_t g[5] = {0x00, 0x07, 0x00, 0x07, 0x00}; return g; }
    case '#': { static constexpr uint8_t g[5] = {0x14, 0x7F, 0x14, 0x7F, 0x14}; return g; }
    case '%': { static constexpr uint8_t g[5] = {0x23, 0x13, 0x08, 0x64, 0x62}; return g; }
    case '(': { static constexpr uint8_t g[5] = {0x00, 0x1C, 0x22, 0x41, 0x00}; return g; }
    case ')': { static constexpr uint8_t g[5] = {0x00, 0x41, 0x22, 0x1C, 0x00}; return g; }
    case '*': { static constexpr uint8_t g[5] = {0x14, 0x08, 0x3E, 0x08, 0x14}; return g; }
    case '+': { static constexpr uint8_t g[5] = {0x08, 0x08, 0x3E, 0x08, 0x08}; return g; }
    case ',': { static constexpr uint8_t g[5] = {0x00, 0x50, 0x30, 0x00, 0x00}; return g; }
    case '-': { static constexpr uint8_t g[5] = {0x08, 0x08, 0x08, 0x08, 0x08}; return g; }
    case '.': { static constexpr uint8_t g[5] = {0x00, 0x60, 0x60, 0x00, 0x00}; return g; }
    case '/': { static constexpr uint8_t g[5] = {0x20, 0x10, 0x08, 0x04, 0x02}; return g; }
    case ':': { static constexpr uint8_t g[5] = {0x00, 0x36, 0x36, 0x00, 0x00}; return g; }
    case ';': { static constexpr uint8_t g[5] = {0x00, 0x56, 0x36, 0x00, 0x00}; return g; }
    case '<': { static constexpr uint8_t g[5] = {0x08, 0x14, 0x22, 0x41, 0x00}; return g; }
    case '=': { static constexpr uint8_t g[5] = {0x14, 0x14, 0x14, 0x14, 0x14}; return g; }
    case '>': { static constexpr uint8_t g[5] = {0x00, 0x41, 0x22, 0x14, 0x08}; return g; }
    case '?': { static constexpr uint8_t g[5] = {0x02, 0x01, 0x51, 0x09, 0x06}; return g; }
    case '[': { static constexpr uint8_t g[5] = {0x00, 0x7F, 0x41, 0x41, 0x00}; return g; }
    case ']': { static constexpr uint8_t g[5] = {0x00, 0x41, 0x41, 0x7F, 0x00}; return g; }
    case '_': { static constexpr uint8_t g[5] = {0x40, 0x40, 0x40, 0x40, 0x40}; return g; }
    case '|': { static constexpr uint8_t g[5] = {0x00, 0x00, 0x7F, 0x00, 0x00}; return g; }
    case '0': { static constexpr uint8_t g[5] = {0x3E, 0x51, 0x49, 0x45, 0x3E}; return g; }
    case '1': { static constexpr uint8_t g[5] = {0x00, 0x42, 0x7F, 0x40, 0x00}; return g; }
    case '2': { static constexpr uint8_t g[5] = {0x42, 0x61, 0x51, 0x49, 0x46}; return g; }
    case '3': { static constexpr uint8_t g[5] = {0x21, 0x41, 0x45, 0x4B, 0x31}; return g; }
    case '4': { static constexpr uint8_t g[5] = {0x18, 0x14, 0x12, 0x7F, 0x10}; return g; }
    case '5': { static constexpr uint8_t g[5] = {0x27, 0x45, 0x45, 0x45, 0x39}; return g; }
    case '6': { static constexpr uint8_t g[5] = {0x3C, 0x4A, 0x49, 0x49, 0x30}; return g; }
    case '7': { static constexpr uint8_t g[5] = {0x01, 0x71, 0x09, 0x05, 0x03}; return g; }
    case '8': { static constexpr uint8_t g[5] = {0x36, 0x49, 0x49, 0x49, 0x36}; return g; }
    case '9': { static constexpr uint8_t g[5] = {0x06, 0x49, 0x49, 0x29, 0x1E}; return g; }
    case 'A': { static constexpr uint8_t g[5] = {0x7E, 0x11, 0x11, 0x11, 0x7E}; return g; }
    case 'B': { static constexpr uint8_t g[5] = {0x7F, 0x49, 0x49, 0x49, 0x36}; return g; }
    case 'C': { static constexpr uint8_t g[5] = {0x3E, 0x41, 0x41, 0x41, 0x22}; return g; }
    case 'D': { static constexpr uint8_t g[5] = {0x7F, 0x41, 0x41, 0x22, 0x1C}; return g; }
    case 'E': { static constexpr uint8_t g[5] = {0x7F, 0x49, 0x49, 0x49, 0x41}; return g; }
    case 'F': { static constexpr uint8_t g[5] = {0x7F, 0x09, 0x09, 0x09, 0x01}; return g; }
    case 'G': { static constexpr uint8_t g[5] = {0x3E, 0x41, 0x49, 0x49, 0x7A}; return g; }
    case 'H': { static constexpr uint8_t g[5] = {0x7F, 0x08, 0x08, 0x08, 0x7F}; return g; }
    case 'I': { static constexpr uint8_t g[5] = {0x00, 0x41, 0x7F, 0x41, 0x00}; return g; }
    case 'J': { static constexpr uint8_t g[5] = {0x20, 0x40, 0x41, 0x3F, 0x01}; return g; }
    case 'K': { static constexpr uint8_t g[5] = {0x7F, 0x08, 0x14, 0x22, 0x41}; return g; }
    case 'L': { static constexpr uint8_t g[5] = {0x7F, 0x40, 0x40, 0x40, 0x40}; return g; }
    case 'M': { static constexpr uint8_t g[5] = {0x7F, 0x02, 0x0C, 0x02, 0x7F}; return g; }
    case 'N': { static constexpr uint8_t g[5] = {0x7F, 0x04, 0x08, 0x10, 0x7F}; return g; }
    case 'O': { static constexpr uint8_t g[5] = {0x3E, 0x41, 0x41, 0x41, 0x3E}; return g; }
    case 'P': { static constexpr uint8_t g[5] = {0x7F, 0x09, 0x09, 0x09, 0x06}; return g; }
    case 'Q': { static constexpr uint8_t g[5] = {0x3E, 0x41, 0x51, 0x21, 0x5E}; return g; }
    case 'R': { static constexpr uint8_t g[5] = {0x7F, 0x09, 0x19, 0x29, 0x46}; return g; }
    case 'S': { static constexpr uint8_t g[5] = {0x46, 0x49, 0x49, 0x49, 0x31}; return g; }
    case 'T': { static constexpr uint8_t g[5] = {0x01, 0x01, 0x7F, 0x01, 0x01}; return g; }
    case 'U': { static constexpr uint8_t g[5] = {0x3F, 0x40, 0x40, 0x40, 0x3F}; return g; }
    case 'V': { static constexpr uint8_t g[5] = {0x1F, 0x20, 0x40, 0x20, 0x1F}; return g; }
    case 'W': { static constexpr uint8_t g[5] = {0x3F, 0x40, 0x38, 0x40, 0x3F}; return g; }
    case 'X': { static constexpr uint8_t g[5] = {0x63, 0x14, 0x08, 0x14, 0x63}; return g; }
    case 'Y': { static constexpr uint8_t g[5] = {0x07, 0x08, 0x70, 0x08, 0x07}; return g; }
    case 'Z': { static constexpr uint8_t g[5] = {0x61, 0x51, 0x49, 0x45, 0x43}; return g; }
    default: return kEmpty;
  }
}

constexpr uint32_t rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
  return uint32_t(r) | (uint32_t(g) << 8) | (uint32_t(b) << 16) | (uint32_t(a) << 24);
}

// Writes into an RGBA8 buffer flipped vertically so GL_TEXTURE_2D (bottom-left
// origin) displays upright on XrCompositionLayerQuad.
struct Canvas {
  std::vector<uint32_t> px;
  int w = kHudW;
  int h = kHudH;

  Canvas() : px(kHudW * kHudH, 0) {}

  void clear(uint32_t col) { std::fill(px.begin(), px.end(), col); }

  void put(int x, int y, uint32_t col) {
    if (x < 0 || x >= w || y < 0 || y >= h) return;
    px[(h - 1 - y) * w + x] = col;
  }

  void fill_rect(int x, int y, int rw, int rh, uint32_t col) {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(w, x + rw);
    const int y1 = std::min(h, y + rh);
    for (int py = y0; py < y1; ++py) {
      uint32_t* row = px.data() + (h - 1 - py) * w;
      for (int pxx = x0; pxx < x1; ++pxx) row[pxx] = col;
    }
  }

  void stroke_rect(int x, int y, int rw, int rh, uint32_t col) {
    fill_rect(x, y, rw, 2, col);
    fill_rect(x, y + rh - 2, rw, 2, col);
    fill_rect(x, y, 2, rh, col);
    fill_rect(x + rw - 2, y, 2, rh, col);
  }

  void draw_text(int x, int y, const char* text, uint32_t col, int scale = 2) {
    int cx = x;
    for (const char* p = text; *p; ++p) {
      if (*p == '\n') {
        cx = x;
        y += 9 * scale;
        continue;
      }
      const uint8_t* g = glyph5x7(*p);
      for (int col_i = 0; col_i < 5; ++col_i) {
        const uint8_t bits = g[col_i];
        for (int row_i = 0; row_i < 7; ++row_i) {
          if (bits & (1u << row_i)) {
            fill_rect(cx + col_i * scale, y + row_i * scale, scale, scale, col);
          }
        }
      }
      cx += 6 * scale;
    }
  }

  void draw_bar(int x, int y, int bw, int bh, float v, uint32_t fg, uint32_t bg) {
    fill_rect(x, y, bw, bh, bg);
    const float c = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
    const int fw = int(std::lround(c * float(bw)));
    if (fw > 0) fill_rect(x, y, fw, bh, fg);
    stroke_rect(x, y, bw, bh, rgba(90, 105, 125));
  }
};

struct HandSample {
  XrResult loc_rc = XR_SUCCESS;
  XrResult stage_rc = XR_SUCCESS;
  bool used_aim = false;
  bool used_scale = false;
  bool active = false;
  bool stage_active = false;
  XrHandTrackingAimFlagsFB aim_status = 0;
  XrHandTrackingAimFlagsFB stage_aim_status = 0;
  float aim_str[4]{};
  float stage_aim_str[4]{};
  float scale_sensor = 0.0f;
  float scale_current = 0.0f;
  float tip_mm[4]{};
  float gap_mm[4]{};
  bool tip_valid[4]{};
  std::string profile = "none";
  float ext_pinch_val = 0.0f;
  bool ext_pinch_val_act = false;
  bool ext_pinch_rdy = false;
  bool ext_pinch_rdy_act = false;
  float ext_aim_val = 0.0f;
  bool ext_aim_val_act = false;
  bool ext_aim_rdy = false;
  bool ext_aim_rdy_act = false;
  float ext_grasp_val = 0.0f;
  bool ext_grasp_val_act = false;
  bool ext_grasp_rdy = false;
  bool ext_grasp_rdy_act = false;
};

struct LastLogged {
  bool initialized = false;
  bool active = false;
  XrHandTrackingAimFlagsFB aim_status = 0;
  bool ext_pinch_rdy = false;
  bool ext_aim_rdy = false;
  bool ext_grasp_rdy = false;
  float aim_str_idx = 0.0f;
  float ext_pinch_val = 0.0f;
  float ext_aim_val = 0.0f;
  int64_t last_ms = -1000;
};

float dist3(const XrVector3f& a, const XrVector3f& b) {
  const float dx = a.x - b.x;
  const float dy = a.y - b.y;
  const float dz = a.z - b.z;
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}

std::string short_profile_name(std::string_view full) {
  if (full.empty()) return "none";
  const auto slash = full.rfind('/');
  return slash == std::string_view::npos ? std::string(full) : std::string(full.substr(slash + 1));
}

void draw_chip(Canvas& cv, int x, int y, int cw, int ch, const char* label, bool on) {
  const uint32_t bg = on ? rgba(36, 170, 82) : rgba(48, 56, 68);
  const uint32_t fg = on ? rgba(255, 255, 255) : rgba(165, 175, 190);
  cv.fill_rect(x, y, cw, ch, bg);
  cv.stroke_rect(x, y, cw, ch, on ? rgba(130, 255, 170) : rgba(80, 92, 108));
  cv.draw_text(x + 8, y + (ch - 14) / 2, label, fg, 2);
}

void draw_hand_panel(Canvas& cv, int px, int py, int pw, int ph, const char* title, const HandSample& s) {
  cv.fill_rect(px, py, pw, ph, rgba(16, 22, 32, 232));
  cv.stroke_rect(px, py, pw, ph, s.active ? rgba(70, 190, 255) : rgba(90, 100, 115));

  const uint32_t white = rgba(240, 246, 255);
  const uint32_t dim = rgba(160, 176, 198);
  const uint32_t cyan = rgba(90, 215, 255);
  const uint32_t green = rgba(80, 235, 125);
  const uint32_t amber = rgba(255, 200, 75);
  const uint32_t red = rgba(255, 105, 105);

  int y = py + 12;
  const int x = px + 14;
  char line[160];

  cv.draw_text(x, y, title, s.active ? cyan : amber, 2);
  std::snprintf(line, sizeof(line), "ACT=%d", s.active ? 1 : 0);
  cv.draw_text(px + pw - 96, y, line, s.active ? green : red, 2);
  y += 26;

  std::snprintf(line, sizeof(line), "PROF: %s", s.profile.c_str());
  cv.draw_text(x, y, line, dim, 2);
  y += 22;

  std::snprintf(line, sizeof(line), "LOC:%d STG:%d A=%d S=%d",
                int(s.loc_rc), int(s.stage_rc), s.used_aim ? 1 : 0, s.used_scale ? 1 : 0);
  cv.draw_text(x, y, line, (XR_SUCCEEDED(s.loc_rc) && s.used_aim) ? white : amber, 2);
  y += 24;

  // AIM status + decoded bit tags
  std::snprintf(line, sizeof(line), "AIM.ST: 0x%llX (S:0x%llX)",
                static_cast<unsigned long long>(s.aim_status),
                static_cast<unsigned long long>(s.stage_aim_status));
  cv.draw_text(x, y, line, white, 2);
  y += 20;

  std::string bits;
  if (s.aim_status & XR_HAND_TRACKING_AIM_COMPUTED_BIT_FB) bits += "COMP ";
  if (s.aim_status & XR_HAND_TRACKING_AIM_VALID_BIT_FB) bits += "VAL ";
  if (s.aim_status & XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB) bits += "IDX ";
  if (s.aim_status & XR_HAND_TRACKING_AIM_MIDDLE_PINCHING_BIT_FB) bits += "MID ";
  if (s.aim_status & XR_HAND_TRACKING_AIM_RING_PINCHING_BIT_FB) bits += "RNG ";
  if (s.aim_status & XR_HAND_TRACKING_AIM_LITTLE_PINCHING_BIT_FB) bits += "LIT ";
  if (s.aim_status & XR_HAND_TRACKING_AIM_SYSTEM_GESTURE_BIT_FB) bits += "SYS ";
  if (s.aim_status & (1ULL << 9)) bits += "B9 ";
  if (s.aim_status & (1ULL << 10)) bits += "B10 ";
  if (bits.empty()) bits = "NONE";
  cv.draw_text(x, y, bits.c_str(), cyan, 2);
  y += 24;

  // AIM pinch strengths
  std::snprintf(line, sizeof(line), "STR: I=%.2f M=%.2f R=%.2f L=%.2f",
                s.aim_str[0], s.aim_str[1], s.aim_str[2], s.aim_str[3]);
  cv.draw_text(x, y, line, white, 2);
  y += 19;
  cv.draw_bar(x, y, pw - 28, 16, s.aim_str[0], rgba(65, 195, 255), rgba(35, 45, 58));
  y += 24;

  std::snprintf(line, sizeof(line), "SCALE: S=%.3f C=%.3f", s.scale_sensor, s.scale_current);
  cv.draw_text(x, y, line, dim, 2);
  y += 28;

  // EXT_hand_interaction pinch
  std::snprintf(line, sizeof(line), "E.PINCH: %.2f(A%d) RDY=%d(A%d)",
                s.ext_pinch_val, s.ext_pinch_val_act ? 1 : 0,
                s.ext_pinch_rdy ? 1 : 0, s.ext_pinch_rdy_act ? 1 : 0);
  cv.draw_text(x, y, line, s.ext_pinch_rdy ? green : white, 2);
  y += 19;
  cv.draw_bar(x, y, pw - 28, 16, s.ext_pinch_val, green, rgba(35, 45, 58));
  y += 24;

  // EXT_hand_interaction aim
  std::snprintf(line, sizeof(line), "E.AIM:   %.2f(A%d) RDY=%d(A%d)",
                s.ext_aim_val, s.ext_aim_val_act ? 1 : 0,
                s.ext_aim_rdy ? 1 : 0, s.ext_aim_rdy_act ? 1 : 0);
  cv.draw_text(x, y, line, s.ext_aim_rdy ? amber : white, 2);
  y += 19;
  cv.draw_bar(x, y, pw - 28, 16, s.ext_aim_val, amber, rgba(35, 45, 58));
  y += 24;

  // EXT_hand_interaction grasp
  std::snprintf(line, sizeof(line), "E.GRASP: %.2f(A%d) RDY=%d(A%d)",
                s.ext_grasp_val, s.ext_grasp_val_act ? 1 : 0,
                s.ext_grasp_rdy ? 1 : 0, s.ext_grasp_rdy_act ? 1 : 0);
  cv.draw_text(x, y, line, white, 2);
  y += 19;
  cv.draw_bar(x, y, pw - 28, 16, s.ext_grasp_val, rgba(210, 145, 255), rgba(35, 45, 58));
  y += 26;

  // Tip distances
  std::snprintf(line, sizeof(line), "TIP MM: I=%.0f M=%.0f R=%.0f L=%.0f",
                s.tip_mm[0], s.tip_mm[1], s.tip_mm[2], s.tip_mm[3]);
  cv.draw_text(x, y, line, dim, 2);
  y += 20;
  std::snprintf(line, sizeof(line), "GAP MM: I=%.0f M=%.0f R=%.0f L=%.0f",
                s.gap_mm[0], s.gap_mm[1], s.gap_mm[2], s.gap_mm[3]);
  cv.draw_text(x, y, line, dim, 2);
  y += 30;

  // Indicator chips (2 rows)
  const int cw = (pw - 28 - 10) / 2;
  draw_chip(cv, x, y, cw, 30, "AIM IDX 0X04",
            (s.aim_status & XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB) != 0);
  draw_chip(cv, x + cw + 10, y, cw, 30, "AIM B9 0X200",
            (s.aim_status & (1ULL << 9)) != 0);
  y += 38;
  draw_chip(cv, x, y, cw, 30, "EXT PINCH RDY", s.ext_pinch_rdy);
  draw_chip(cv, x + cw + 10, y, cw, 30, "EXT AIM RDY", s.ext_aim_rdy);
  y += 38;
  draw_chip(cv, x, y, pw - 28, 28, "EXT GRASP RDY", s.ext_grasp_rdy);
}

void run_diag(JavaVM* vm, jobject activity, const std::string& log_dir) {
  g_stop.store(false);
  g_t0 = std::chrono::steady_clock::now();
  open_log(log_dir);
  logf("=== XRDROID HAND DIAG START ===");

  void* loader = dlopen("libopenxr_loader.so", RTLD_NOW);
  if (!loader) {
    logf("FATAL: dlopen(libopenxr_loader.so) failed: %s", dlerror());
    close_log();
    return;
  }
  auto gipa = reinterpret_cast<PFN_xrGetInstanceProcAddr>(dlsym(loader, "xrGetInstanceProcAddr"));
  auto enum_exts = reinterpret_cast<PFN_xrEnumerateInstanceExtensionProperties>(
      dlsym(loader, "xrEnumerateInstanceExtensionProperties"));
  if (!gipa || !enum_exts) {
    logf("FATAL: loader missing xrGetInstanceProcAddr/xrEnumerateInstanceExtensionProperties");
    close_log();
    return;
  }

  // Initialize Khronos Android loader before any enumeration/createInstance.
  if (auto init_loader = load_fn<PFN_xrInitializeLoaderKHR>(gipa, XR_NULL_HANDLE, "xrInitializeLoaderKHR")) {
    XrLoaderInitInfoAndroidKHR li{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR, nullptr, vm, activity};
    const XrResult lr = init_loader(reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&li));
    logf("xrInitializeLoaderKHR: %d", int(lr));
  } else {
    logf("WARN: xrInitializeLoaderKHR not found");
  }

  // Enumerate advertised extensions.
  std::set<std::string> avail;
  std::uint32_t ext_count = 0;
  if (XR_SUCCEEDED(enum_exts(nullptr, 0, &ext_count, nullptr)) && ext_count) {
    std::vector<XrExtensionProperties> props(ext_count, {XR_TYPE_EXTENSION_PROPERTIES});
    if (XR_SUCCEEDED(enum_exts(nullptr, ext_count, &ext_count, props.data()))) {
      logf("advertised extensions (%u):", ext_count);
      for (const auto& p : props) {
        avail.emplace(p.extensionName);
        std::string_view sv(p.extensionName);
        if (sv.find("hand") != std::string_view::npos ||
            sv.find("HAND") != std::string_view::npos ||
            sv.find("passthrough") != std::string_view::npos ||
            sv.find("PASSTHROUGH") != std::string_view::npos ||
            sv.find("pico") != std::string_view::npos ||
            sv.find("PICO") != std::string_view::npos ||
            sv.find("interaction") != std::string_view::npos ||
            sv.find("INTERACTION") != std::string_view::npos) {
          logf("  EXT: %s v%u", p.extensionName, p.extensionVersion);
        }
      }
    }
  } else {
    logf("WARN: xrEnumerateInstanceExtensionProperties returned count=%u", ext_count);
  }

  const bool adv_ht = avail.contains(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
  const bool adv_hi = avail.contains("XR_EXT_hand_interaction");
  const bool adv_aim = avail.contains(XR_FB_HAND_TRACKING_AIM_EXTENSION_NAME);
  const bool adv_scale = avail.contains("XR_FB_hand_tracking_scale");
  const bool adv_mesh = avail.contains(XR_FB_HAND_TRACKING_MESH_EXTENSION_NAME);
  const bool adv_pt = avail.contains(XR_FB_PASSTHROUGH_EXTENSION_NAME);
  logf("flags: EXT_ht=%d EXT_hi=%d FB_aim=%d FB_scale=%d FB_mesh=%d FB_pt=%d",
       adv_ht, adv_hi, adv_aim, adv_scale, adv_mesh, adv_pt);

  std::vector<const char*> enabled;
  auto want = [&](const char* name, bool required) {
    if (avail.contains(name) || required) enabled.push_back(name);
  };
  want(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, true);
  want(XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME, true);
  want(XR_EXT_HAND_TRACKING_EXTENSION_NAME, false);
  want("XR_EXT_hand_interaction", false);
  want(XR_FB_PASSTHROUGH_EXTENSION_NAME, false);
  want(XR_FB_HAND_TRACKING_AIM_EXTENSION_NAME, false);
  want("XR_FB_hand_tracking_scale", false);
  want(XR_FB_HAND_TRACKING_MESH_EXTENSION_NAME, false);

  XrInstanceCreateInfoAndroidKHR aci{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR, nullptr, vm, activity};
  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO, &aci};
  std::strcpy(ci.applicationInfo.applicationName, "XRdroidHandDiag");
  ci.applicationInfo.applicationVersion = 1;
  std::strcpy(ci.applicationInfo.engineName, "Native");
  ci.applicationInfo.engineVersion = 1;
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
  ci.enabledExtensionCount = static_cast<std::uint32_t>(enabled.size());
  ci.enabledExtensionNames = enabled.data();

  auto xrCreateInstanceFn = load_fn<PFN_xrCreateInstance>(gipa, XR_NULL_HANDLE, "xrCreateInstance");
  XrInstance instance = XR_NULL_HANDLE;
  const XrResult ci_rc = xrCreateInstanceFn ? xrCreateInstanceFn(&ci, &instance) : XR_ERROR_FUNCTION_UNSUPPORTED;
  if (XR_FAILED(ci_rc) || instance == XR_NULL_HANDLE) {
    logf("FATAL: xrCreateInstance failed: %d", int(ci_rc));
    close_log();
    return;
  }

  auto destroy_instance = load_fn<PFN_xrDestroyInstance>(gipa, instance, "xrDestroyInstance");
  auto get_inst_props = load_fn<PFN_xrGetInstanceProperties>(gipa, instance, "xrGetInstanceProperties");
  auto get_system = load_fn<PFN_xrGetSystem>(gipa, instance, "xrGetSystem");
  auto get_sys_props = load_fn<PFN_xrGetSystemProperties>(gipa, instance, "xrGetSystemProperties");
  auto get_gl_reqs = load_fn<PFN_xrGetOpenGLESGraphicsRequirementsKHR>(gipa, instance, "xrGetOpenGLESGraphicsRequirementsKHR");
  auto create_session = load_fn<PFN_xrCreateSession>(gipa, instance, "xrCreateSession");
  auto destroy_session = load_fn<PFN_xrDestroySession>(gipa, instance, "xrDestroySession");
  auto begin_session = load_fn<PFN_xrBeginSession>(gipa, instance, "xrBeginSession");
  auto end_session = load_fn<PFN_xrEndSession>(gipa, instance, "xrEndSession");
  auto poll_event = load_fn<PFN_xrPollEvent>(gipa, instance, "xrPollEvent");
  auto create_ref_space = load_fn<PFN_xrCreateReferenceSpace>(gipa, instance, "xrCreateReferenceSpace");
  auto destroy_space = load_fn<PFN_xrDestroySpace>(gipa, instance, "xrDestroySpace");
  auto str_to_path = load_fn<PFN_xrStringToPath>(gipa, instance, "xrStringToPath");
  auto path_to_str = load_fn<PFN_xrPathToString>(gipa, instance, "xrPathToString");
  auto create_action_set = load_fn<PFN_xrCreateActionSet>(gipa, instance, "xrCreateActionSet");
  auto destroy_action_set = load_fn<PFN_xrDestroyActionSet>(gipa, instance, "xrDestroyActionSet");
  auto create_action = load_fn<PFN_xrCreateAction>(gipa, instance, "xrCreateAction");
  auto suggest_bindings = load_fn<PFN_xrSuggestInteractionProfileBindings>(gipa, instance, "xrSuggestInteractionProfileBindings");
  auto attach_sets = load_fn<PFN_xrAttachSessionActionSets>(gipa, instance, "xrAttachSessionActionSets");
  auto sync_actions = load_fn<PFN_xrSyncActions>(gipa, instance, "xrSyncActions");
  auto get_float = load_fn<PFN_xrGetActionStateFloat>(gipa, instance, "xrGetActionStateFloat");
  auto get_bool = load_fn<PFN_xrGetActionStateBoolean>(gipa, instance, "xrGetActionStateBoolean");
  auto get_profile = load_fn<PFN_xrGetCurrentInteractionProfile>(gipa, instance, "xrGetCurrentInteractionProfile");
  auto create_ht = load_fn<PFN_xrCreateHandTrackerEXT>(gipa, instance, "xrCreateHandTrackerEXT");
  auto destroy_ht = load_fn<PFN_xrDestroyHandTrackerEXT>(gipa, instance, "xrDestroyHandTrackerEXT");
  auto locate_ht = load_fn<PFN_xrLocateHandJointsEXT>(gipa, instance, "xrLocateHandJointsEXT");
  auto enum_formats = load_fn<PFN_xrEnumerateSwapchainFormats>(gipa, instance, "xrEnumerateSwapchainFormats");
  auto create_sc = load_fn<PFN_xrCreateSwapchain>(gipa, instance, "xrCreateSwapchain");
  auto destroy_sc = load_fn<PFN_xrDestroySwapchain>(gipa, instance, "xrDestroySwapchain");
  auto enum_sc_imgs = load_fn<PFN_xrEnumerateSwapchainImages>(gipa, instance, "xrEnumerateSwapchainImages");
  auto acquire_img = load_fn<PFN_xrAcquireSwapchainImage>(gipa, instance, "xrAcquireSwapchainImage");
  auto wait_img = load_fn<PFN_xrWaitSwapchainImage>(gipa, instance, "xrWaitSwapchainImage");
  auto release_img = load_fn<PFN_xrReleaseSwapchainImage>(gipa, instance, "xrReleaseSwapchainImage");
  auto wait_frame = load_fn<PFN_xrWaitFrame>(gipa, instance, "xrWaitFrame");
  auto begin_frame = load_fn<PFN_xrBeginFrame>(gipa, instance, "xrBeginFrame");
  auto end_frame = load_fn<PFN_xrEndFrame>(gipa, instance, "xrEndFrame");
  auto locate_views = load_fn<PFN_xrLocateViews>(gipa, instance, "xrLocateViews");
  auto create_pt = load_fn<PFN_xrCreatePassthroughFB>(gipa, instance, "xrCreatePassthroughFB");
  auto destroy_pt = load_fn<PFN_xrDestroyPassthroughFB>(gipa, instance, "xrDestroyPassthroughFB");
  auto create_pt_layer = load_fn<PFN_xrCreatePassthroughLayerFB>(gipa, instance, "xrCreatePassthroughLayerFB");
  auto destroy_pt_layer = load_fn<PFN_xrDestroyPassthroughLayerFB>(gipa, instance, "xrDestroyPassthroughLayerFB");
  auto set_pt_style = load_fn<PFN_xrPassthroughLayerSetStyleFB>(gipa, instance, "xrPassthroughLayerSetStyleFB");

  XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
  std::string runtime_name = "unknown";
  if (get_inst_props && XR_SUCCEEDED(get_inst_props(instance, &ip))) {
    runtime_name = ip.runtimeName;
    logf("runtime: %s v%u.%u.%u", ip.runtimeName,
         unsigned(XR_VERSION_MAJOR(ip.runtimeVersion)),
         unsigned(XR_VERSION_MINOR(ip.runtimeVersion)),
         unsigned(XR_VERSION_PATCH(ip.runtimeVersion)));
  }

  XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
  XrSystemId system = XR_NULL_SYSTEM_ID;
  const XrResult gs_rc = get_system ? get_system(instance, &sgi, &system) : XR_ERROR_FUNCTION_UNSUPPORTED;
  if (XR_FAILED(gs_rc) || system == XR_NULL_SYSTEM_ID) {
    logf("FATAL: xrGetSystem failed: %d", int(gs_rc));
    if (destroy_instance) destroy_instance(instance);
    close_log();
    return;
  }

  XrSystemHandTrackingPropertiesEXT ht_props{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
  XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES, &ht_props};
  if (get_sys_props && XR_SUCCEEDED(get_sys_props(instance, system, &sp))) {
    logf("system: vendor=0x%x name=%s supportsHandTracking=%u",
         sp.vendorId, sp.systemName, ht_props.supportsHandTracking);
  }

  if (get_gl_reqs) {
    XrGraphicsRequirementsOpenGLESKHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    logf("xrGetOpenGLESGraphicsRequirementsKHR: %d", int(get_gl_reqs(instance, system, &reqs)));
  }

  // EGL ES3 pbuffer context
  EGLDisplay egl_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  EGLint maj = 0, min = 0;
  eglInitialize(egl_display, &maj, &min);
  const EGLint cfg_attrs[] = {
      EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
      EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
      EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
      EGL_NONE};
  EGLConfig egl_cfg = nullptr;
  EGLint num_cfg = 0;
  eglChooseConfig(egl_display, cfg_attrs, &egl_cfg, 1, &num_cfg);
  const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  EGLContext egl_ctx = eglCreateContext(egl_display, egl_cfg, EGL_NO_CONTEXT, ctx_attrs);
  const EGLint pb_attrs[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
  EGLSurface egl_surf = eglCreatePbufferSurface(egl_display, egl_cfg, pb_attrs);
  if (!egl_ctx || !egl_surf || !eglMakeCurrent(egl_display, egl_surf, egl_surf, egl_ctx)) {
    logf("FATAL: EGL setup failed");
    if (destroy_instance) destroy_instance(instance);
    close_log();
    return;
  }

  XrGraphicsBindingOpenGLESAndroidKHR gb{
      XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, egl_display, egl_cfg, egl_ctx};
  XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO, &gb, 0, system};
  XrSession session = XR_NULL_HANDLE;
  const XrResult cs_rc = create_session ? create_session(instance, &sci, &session) : XR_ERROR_FUNCTION_UNSUPPORTED;
  if (XR_FAILED(cs_rc) || session == XR_NULL_HANDLE) {
    logf("FATAL: xrCreateSession failed: %d", int(cs_rc));
    eglTerminate(egl_display);
    if (destroy_instance) destroy_instance(instance);
    close_log();
    return;
  }
  logf("session created");

  // Reference spaces
  const XrPosef identity{{0, 0, 0, 1}, {0, 0, 0}};
  auto make_space = [&](XrReferenceSpaceType t) {
    XrSpace out = XR_NULL_HANDLE;
    XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, t, identity};
    const XrResult r = create_ref_space ? create_ref_space(session, &rsci, &out) : XR_ERROR_FUNCTION_UNSUPPORTED;
    logf("space type=%d rc=%d", int(t), int(r));
    return out;
  };
  XrSpace local_space = make_space(XR_REFERENCE_SPACE_TYPE_LOCAL);
  XrSpace stage_space = make_space(XR_REFERENCE_SPACE_TYPE_STAGE);
  XrSpace view_space = make_space(XR_REFERENCE_SPACE_TYPE_VIEW);

  // Hand trackers
  XrHandTrackerEXT trackers[2]{XR_NULL_HANDLE, XR_NULL_HANDLE};
  if (adv_ht && create_ht) {
    for (int i = 0; i < 2; ++i) {
      XrHandTrackerCreateInfoEXT htci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT, nullptr,
                                      i == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT,
                                      XR_HAND_JOINT_SET_DEFAULT_EXT};
      const XrResult r = create_ht(session, &htci, &trackers[i]);
      logf("createHandTracker %s rc=%d", i == 0 ? "L" : "R", int(r));
    }
  }

  // XR_EXT_hand_interaction actions
  XrPath user_paths[2]{XR_NULL_PATH, XR_NULL_PATH};
  if (str_to_path) {
    str_to_path(instance, "/user/hand/left", &user_paths[0]);
    str_to_path(instance, "/user/hand/right", &user_paths[1]);
  }
  XrActionSet action_set = XR_NULL_HANDLE;
  XrAction act_pinch_val = XR_NULL_HANDLE, act_pinch_rdy = XR_NULL_HANDLE;
  XrAction act_aim_val = XR_NULL_HANDLE, act_aim_rdy = XR_NULL_HANDLE;
  XrAction act_grasp_val = XR_NULL_HANDLE, act_grasp_rdy = XR_NULL_HANDLE;
  if (adv_hi && create_action_set && create_action && suggest_bindings && attach_sets && str_to_path) {
    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(asci.actionSetName, "hand_diag");
    std::strcpy(asci.localizedActionSetName, "Hand Diag");
    const XrResult as_rc = create_action_set(instance, &asci, &action_set);
    logf("createActionSet rc=%d", int(as_rc));
    if (XR_SUCCEEDED(as_rc)) {
      auto mk = [&](const char* name, XrActionType type) {
        XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
        aci.actionType = type;
        std::strcpy(aci.actionName, name);
        std::strcpy(aci.localizedActionName, name);
        aci.countSubactionPaths = 2;
        aci.subactionPaths = user_paths;
        XrAction a = XR_NULL_HANDLE;
        const XrResult r = create_action(action_set, &aci, &a);
        if (XR_FAILED(r)) logf("createAction %s rc=%d", name, int(r));
        return a;
      };
      act_pinch_val = mk("pinch_val", XR_ACTION_TYPE_FLOAT_INPUT);
      act_pinch_rdy = mk("pinch_rdy", XR_ACTION_TYPE_BOOLEAN_INPUT);
      act_aim_val = mk("aim_val", XR_ACTION_TYPE_FLOAT_INPUT);
      act_aim_rdy = mk("aim_rdy", XR_ACTION_TYPE_BOOLEAN_INPUT);
      act_grasp_val = mk("grasp_val", XR_ACTION_TYPE_FLOAT_INPUT);
      act_grasp_rdy = mk("grasp_rdy", XR_ACTION_TYPE_BOOLEAN_INPUT);

      std::vector<XrActionSuggestedBinding> bindings;
      auto bind = [&](XrAction a, const char* path_str) {
        if (!a) return;
        XrPath p = XR_NULL_PATH;
        if (XR_SUCCEEDED(str_to_path(instance, path_str, &p))) bindings.push_back({a, p});
        else logf("stringToPath failed: %s", path_str);
      };
      bind(act_pinch_val, "/user/hand/left/input/pinch_ext/value");
      bind(act_pinch_val, "/user/hand/right/input/pinch_ext/value");
      bind(act_pinch_rdy, "/user/hand/left/input/pinch_ext/ready_ext");
      bind(act_pinch_rdy, "/user/hand/right/input/pinch_ext/ready_ext");
      bind(act_aim_val, "/user/hand/left/input/aim_activate_ext/value");
      bind(act_aim_val, "/user/hand/right/input/aim_activate_ext/value");
      bind(act_aim_rdy, "/user/hand/left/input/aim_activate_ext/ready_ext");
      bind(act_aim_rdy, "/user/hand/right/input/aim_activate_ext/ready_ext");
      bind(act_grasp_val, "/user/hand/left/input/grasp_ext/value");
      bind(act_grasp_val, "/user/hand/right/input/grasp_ext/value");
      bind(act_grasp_rdy, "/user/hand/left/input/grasp_ext/ready_ext");
      bind(act_grasp_rdy, "/user/hand/right/input/grasp_ext/ready_ext");

      XrPath hi_profile = XR_NULL_PATH;
      str_to_path(instance, "/interaction_profiles/ext/hand_interaction_ext", &hi_profile);
      XrInteractionProfileSuggestedBinding sb{
          XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr, hi_profile,
          static_cast<std::uint32_t>(bindings.size()), bindings.data()};
      const XrResult sb_rc = suggest_bindings(instance, &sb);
      logf("suggestBindings hand_interaction_ext count=%u rc=%d",
           unsigned(bindings.size()), int(sb_rc));

      XrSessionActionSetsAttachInfo att{
          XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1, &action_set};
      const XrResult att_rc = attach_sets(session, &att);
      logf("attachSessionActionSets rc=%d", int(att_rc));
    }
  }

  // Optional passthrough so user can see their real hands.
  XrPassthroughFB pt = XR_NULL_HANDLE;
  XrPassthroughLayerFB pt_layer = XR_NULL_HANDLE;
  if (adv_pt && create_pt && create_pt_layer && set_pt_style) {
    XrPassthroughCreateInfoFB pci{XR_TYPE_PASSTHROUGH_CREATE_INFO_FB, nullptr,
                                  XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB};
    const XrResult r1 = create_pt(session, &pci, &pt);
    logf("createPassthrough rc=%d", int(r1));
    if (XR_SUCCEEDED(r1) && pt) {
      XrPassthroughLayerCreateInfoFB plci{XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB, nullptr, pt,
                                          XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB,
                                          XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB};
      const XrResult r2 = create_pt_layer(session, &plci, &pt_layer);
      logf("createPassthroughLayer rc=%d", int(r2));
      if (XR_SUCCEEDED(r2) && pt_layer) {
        XrPassthroughStyleFB style{XR_TYPE_PASSTHROUGH_STYLE_FB, nullptr, 1.0f, {0, 0, 0, 0}};
        const XrResult r3 = set_pt_style(pt_layer, &style);
        logf("passthroughLayerSetStyle rc=%d", int(r3));
      }
    }
  }

  // Swapchain format
  int64_t fmt = GL_RGBA8;
  std::uint32_t fmt_count = 0;
  if (enum_formats && XR_SUCCEEDED(enum_formats(session, 0, &fmt_count, nullptr)) && fmt_count) {
    std::vector<int64_t> fmts(fmt_count);
    if (XR_SUCCEEDED(enum_formats(session, fmt_count, &fmt_count, fmts.data()))) {
      if (std::find(fmts.begin(), fmts.end(), int64_t(GL_RGBA8)) != fmts.end()) fmt = GL_RGBA8;
      else if (std::find(fmts.begin(), fmts.end(), int64_t(GL_SRGB8_ALPHA8)) != fmts.end()) fmt = GL_SRGB8_ALPHA8;
      else fmt = fmts[0];
    }
  }
  logf("swapchain format=0x%llx", static_cast<unsigned long long>(fmt));

  // Tiny transparent stereo projection swapchain + HUD quad swapchain.
  XrSwapchain proj_sc = XR_NULL_HANDLE;
  XrSwapchain hud_sc = XR_NULL_HANDLE;
  std::vector<XrSwapchainImageOpenGLESKHR> proj_imgs, hud_imgs;

  if (create_sc && enum_sc_imgs) {
    XrSwapchainCreateInfo psci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    psci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    psci.format = fmt;
    psci.sampleCount = 1;
    psci.width = kProjSize;
    psci.height = kProjSize;
    psci.faceCount = 1;
    psci.arraySize = 2;
    psci.mipCount = 1;
    const XrResult r1 = create_sc(session, &psci, &proj_sc);
    logf("createSwapchain proj rc=%d", int(r1));
    if (XR_SUCCEEDED(r1) && proj_sc) {
      std::uint32_t c = 0;
      if (XR_SUCCEEDED(enum_sc_imgs(proj_sc, 0, &c, nullptr)) && c) {
        proj_imgs.resize(c, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
        enum_sc_imgs(proj_sc, c, &c, reinterpret_cast<XrSwapchainImageBaseHeader*>(proj_imgs.data()));
      }
      GLuint fbo = 0;
      glGenFramebuffers(1, &fbo);
      glBindFramebuffer(GL_FRAMEBUFFER, fbo);
      for (const auto& img : proj_imgs) {
        glBindTexture(GL_TEXTURE_2D_ARRAY, img.image);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        for (int e = 0; e < 2; ++e) {
          glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, img.image, 0, e);
          glViewport(0, 0, kProjSize, kProjSize);
          glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
          glClear(GL_COLOR_BUFFER_BIT);
        }
      }
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      glDeleteFramebuffers(1, &fbo);
    }

    XrSwapchainCreateInfo hsci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    hsci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    hsci.format = fmt;
    hsci.sampleCount = 1;
    hsci.width = kHudW;
    hsci.height = kHudH;
    hsci.faceCount = 1;
    hsci.arraySize = 1;
    hsci.mipCount = 1;
    const XrResult r2 = create_sc(session, &hsci, &hud_sc);
    logf("createSwapchain hud rc=%d", int(r2));
    if (XR_SUCCEEDED(r2) && hud_sc) {
      std::uint32_t c = 0;
      if (XR_SUCCEEDED(enum_sc_imgs(hud_sc, 0, &c, nullptr)) && c) {
        hud_imgs.resize(c, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
        enum_sc_imgs(hud_sc, c, &c, reinterpret_cast<XrSwapchainImageBaseHeader*>(hud_imgs.data()));
      }
      for (const auto& img : hud_imgs) {
        glBindTexture(GL_TEXTURE_2D, img.image);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      }
    }
  }

  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  Canvas canvas;
  bool session_running = false;
  bool session_focused = false;
  bool exit_requested = false;
  int frame_count = 0;
  LastLogged last_log[2]{};
  HandSample samples[2]{};

  auto path_short = [&](XrPath p) -> std::string {
    if (!path_to_str || p == XR_NULL_PATH) return "none";
    char buf[XR_MAX_PATH_LENGTH]{};
    std::uint32_t sz = 0;
    if (XR_SUCCEEDED(path_to_str(instance, p, sizeof(buf), &sz, buf)) && sz > 0) {
      return short_profile_name(std::string_view(buf, sz > 0 ? sz - 1 : 0));
    }
    return "none";
  };

  while (!g_stop.load() && !exit_requested) {
    // Poll events
    if (poll_event) {
      XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
      while (poll_event(instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
          const auto* sc = reinterpret_cast<const XrEventDataSessionStateChanged*>(&ev);
          logf("session state -> %d", int(sc->state));
          if (sc->state == XR_SESSION_STATE_READY && !session_running && begin_session) {
            XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO, nullptr,
                                  XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
            const XrResult r = begin_session(session, &bi);
            logf("xrBeginSession rc=%d", int(r));
            session_running = XR_SUCCEEDED(r);
          } else if (sc->state == XR_SESSION_STATE_FOCUSED) {
            session_focused = true;
          } else if (sc->state == XR_SESSION_STATE_VISIBLE || sc->state == XR_SESSION_STATE_SYNCHRONIZED) {
            session_focused = false;
          } else if (sc->state == XR_SESSION_STATE_STOPPING) {
            session_focused = false;
            if (session_running && end_session) {
              end_session(session);
              session_running = false;
            }
          } else if (sc->state == XR_SESSION_STATE_EXITING || sc->state == XR_SESSION_STATE_LOSS_PENDING) {
            exit_requested = true;
          }
        } else if (ev.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) {
          logf("event: INTERACTION_PROFILE_CHANGED");
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
      }
    }

    if (!session_running || !wait_frame || !begin_frame || !end_frame) {
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
      continue;
    }

    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    if (XR_FAILED(wait_frame(session, &wi, &fs))) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      continue;
    }
    XrFrameBeginInfo fbi{XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(begin_frame(session, &fbi))) continue;
    ++frame_count;

    // Sync actions when focused (also safe when visible; runtime returns NOT_FOCUSED harmlessly).
    if (action_set && sync_actions) {
      XrActiveActionSet aas{action_set, XR_NULL_PATH};
      XrActionsSyncInfo asi{XR_TYPE_ACTIONS_SYNC_INFO, nullptr, 1, &aas};
      sync_actions(session, &asi);
    }

    const int64_t now_ms = elapsed_ms();
    const bool probe_stage = (frame_count == 1 || frame_count % 30 == 0) && stage_space;

    // Sample both hands
    for (int i = 0; i < 2; ++i) {
      HandSample& s = samples[i];
      if (get_profile && user_paths[i] != XR_NULL_PATH) {
        XrInteractionProfileState ips{XR_TYPE_INTERACTION_PROFILE_STATE};
        if (XR_SUCCEEDED(get_profile(session, user_paths[i], &ips))) {
          s.profile = path_short(ips.interactionProfile);
        }
      }

      if (action_set && get_float && get_bool && user_paths[i] != XR_NULL_PATH) {
        auto rf = [&](XrAction a, bool& active) -> float {
          if (!a) { active = false; return 0.0f; }
          XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, a, user_paths[i]};
          XrActionStateFloat st{XR_TYPE_ACTION_STATE_FLOAT};
          if (XR_SUCCEEDED(get_float(session, &gi, &st))) {
            active = st.isActive == XR_TRUE;
            return st.currentState;
          }
          active = false;
          return 0.0f;
        };
        auto rb = [&](XrAction a, bool& active) -> bool {
          if (!a) { active = false; return false; }
          XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, a, user_paths[i]};
          XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
          if (XR_SUCCEEDED(get_bool(session, &gi, &st))) {
            active = st.isActive == XR_TRUE;
            return st.currentState == XR_TRUE;
          }
          active = false;
          return false;
        };
        s.ext_pinch_val = rf(act_pinch_val, s.ext_pinch_val_act);
        s.ext_pinch_rdy = rb(act_pinch_rdy, s.ext_pinch_rdy_act);
        s.ext_aim_val = rf(act_aim_val, s.ext_aim_val_act);
        s.ext_aim_rdy = rb(act_aim_rdy, s.ext_aim_rdy_act);
        s.ext_grasp_val = rf(act_grasp_val, s.ext_grasp_val_act);
        s.ext_grasp_rdy = rb(act_grasp_rdy, s.ext_grasp_rdy_act);
      }

      if (trackers[i] && locate_ht && local_space) {
        auto do_locate = [&](XrSpace sp_ref, XrHandJointLocationEXT* joints,
                             XrHandTrackingAimStateFB& aim, XrHandTrackingScaleFB& scale,
                             bool& out_used_aim, bool& out_used_scale,
                             XrHandJointLocationsEXT& locs) -> XrResult {
          aim = {XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
          aim.aimPose.orientation.w = 1.0f;
          scale = {XR_TYPE_HAND_TRACKING_SCALE_FB};
          scale.next = &aim;
          locs = {XR_TYPE_HAND_JOINT_LOCATIONS_EXT, &scale, XR_FALSE, XR_HAND_JOINT_COUNT_EXT, joints};
          XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, nullptr,
                                       sp_ref, fs.predictedDisplayTime};
          out_used_aim = true;
          out_used_scale = true;
          XrResult rc = locate_ht(trackers[i], &li, &locs);
          if (rc == XR_ERROR_VALIDATION_FAILURE) {
            // Retry with aim only (without scale)
            locs.next = &aim;
            out_used_scale = false;
            rc = locate_ht(trackers[i], &li, &locs);
          }
          if (rc == XR_ERROR_VALIDATION_FAILURE) {
            // Retry with joints only (no aim, no scale)
            locs.next = nullptr;
            out_used_aim = false;
            out_used_scale = false;
            rc = locate_ht(trackers[i], &li, &locs);
          }
          return rc;
        };

        XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT]{};
        XrHandTrackingAimStateFB aim{};
        XrHandTrackingScaleFB scale{};
        XrHandJointLocationsEXT locs{};
        s.loc_rc = do_locate(local_space, joints, aim, scale, s.used_aim, s.used_scale, locs);
        s.active = XR_SUCCEEDED(s.loc_rc) && locs.isActive == XR_TRUE;
        if (s.used_aim && XR_SUCCEEDED(s.loc_rc)) {
          s.aim_status = aim.status;
          s.aim_str[0] = aim.pinchStrengthIndex;
          s.aim_str[1] = aim.pinchStrengthMiddle;
          s.aim_str[2] = aim.pinchStrengthRing;
          s.aim_str[3] = aim.pinchStrengthLittle;
        } else {
          s.aim_status = 0;
          std::fill(std::begin(s.aim_str), std::end(s.aim_str), 0.0f);
        }
        if (s.used_scale && XR_SUCCEEDED(s.loc_rc)) {
          s.scale_sensor = scale.sensorOutput;
          s.scale_current = scale.currentOutput;
        } else {
          s.scale_sensor = 0.0f;
          s.scale_current = 0.0f;
        }

        constexpr int kTips[4] = {
            XR_HAND_JOINT_INDEX_TIP_EXT,
            XR_HAND_JOINT_MIDDLE_TIP_EXT,
            XR_HAND_JOINT_RING_TIP_EXT,
            XR_HAND_JOINT_LITTLE_TIP_EXT,
        };
        const bool thumb_ok = s.active &&
            (joints[XR_HAND_JOINT_THUMB_TIP_EXT].locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
        for (int f = 0; f < 4; ++f) {
          const auto& jt = joints[kTips[f]];
          const bool ok = thumb_ok && (jt.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
          s.tip_valid[f] = ok;
          if (ok) {
            const float d = dist3(joints[XR_HAND_JOINT_THUMB_TIP_EXT].pose.position, jt.pose.position);
            s.tip_mm[f] = d * 1000.0f;
            s.gap_mm[f] = (d - joints[XR_HAND_JOINT_THUMB_TIP_EXT].radius - jt.radius) * 1000.0f;
          } else {
            s.tip_mm[f] = 0.0f;
            s.gap_mm[f] = 0.0f;
          }
        }

        if (probe_stage) {
          XrHandJointLocationEXT s_joints[XR_HAND_JOINT_COUNT_EXT]{};
          XrHandTrackingAimStateFB s_aim{};
          XrHandTrackingScaleFB s_scale{};
          XrHandJointLocationsEXT s_locs{};
          bool s_ua = false, s_us = false;
          s.stage_rc = do_locate(stage_space, s_joints, s_aim, s_scale, s_ua, s_us, s_locs);
          s.stage_active = XR_SUCCEEDED(s.stage_rc) && s_locs.isActive == XR_TRUE;
          s.stage_aim_status = (s_ua && XR_SUCCEEDED(s.stage_rc)) ? s_aim.status : 0;
          s.stage_aim_str[0] = (s_ua && XR_SUCCEEDED(s.stage_rc)) ? s_aim.pinchStrengthIndex : 0.0f;
          s.stage_aim_str[1] = (s_ua && XR_SUCCEEDED(s.stage_rc)) ? s_aim.pinchStrengthMiddle : 0.0f;
          s.stage_aim_str[2] = (s_ua && XR_SUCCEEDED(s.stage_rc)) ? s_aim.pinchStrengthRing : 0.0f;
          s.stage_aim_str[3] = (s_ua && XR_SUCCEEDED(s.stage_rc)) ? s_aim.pinchStrengthLittle : 0.0f;
        }
      }

      // Telemetry logging
      LastLogged& ll = last_log[i];
      const bool first_active = s.active && !ll.initialized;
      const bool changed = !ll.initialized ||
                           s.active != ll.active ||
                           s.aim_status != ll.aim_status ||
                           s.ext_pinch_rdy != ll.ext_pinch_rdy ||
                           s.ext_aim_rdy != ll.ext_aim_rdy ||
                           s.ext_grasp_rdy != ll.ext_grasp_rdy ||
                           std::fabs(s.aim_str[0] - ll.aim_str_idx) >= 0.10f ||
                           std::fabs(s.ext_pinch_val - ll.ext_pinch_val) >= 0.10f ||
                           std::fabs(s.ext_aim_val - ll.ext_aim_val) >= 0.10f;
      const bool periodic = (now_ms - ll.last_ms) >= (s.active ? 500 : 2000);
      if (first_active || changed || periodic) {
        ll.initialized = true;
        ll.active = s.active;
        ll.aim_status = s.aim_status;
        ll.ext_pinch_rdy = s.ext_pinch_rdy;
        ll.ext_aim_rdy = s.ext_aim_rdy;
        ll.ext_grasp_rdy = s.ext_grasp_rdy;
        ll.aim_str_idx = s.aim_str[0];
        ll.ext_pinch_val = s.ext_pinch_val;
        ll.ext_aim_val = s.ext_aim_val;
        ll.last_ms = now_ms;
        logf("t=%lld %c act=%d prof=%s aim_rc=%d aim_st=0x%llx aim_str=%.2f,%.2f,%.2f,%.2f "
             "scale=%.3f,%.3f ext_p=%.2f,%d ext_a=%.2f,%d ext_g=%.2f,%d "
             "tip_mm=%.0f,%.0f,%.0f,%.0f gap_mm=%.0f,%.0f,%.0f,%.0f stage_st=0x%llx",
             static_cast<long long>(now_ms), i == 0 ? 'L' : 'R', s.active ? 1 : 0,
             s.profile.c_str(), int(s.loc_rc),
             static_cast<unsigned long long>(s.aim_status),
             s.aim_str[0], s.aim_str[1], s.aim_str[2], s.aim_str[3],
             s.scale_sensor, s.scale_current,
             s.ext_pinch_val, s.ext_pinch_rdy ? 1 : 0,
             s.ext_aim_val, s.ext_aim_rdy ? 1 : 0,
             s.ext_grasp_val, s.ext_grasp_rdy ? 1 : 0,
             s.tip_mm[0], s.tip_mm[1], s.tip_mm[2], s.tip_mm[3],
             s.gap_mm[0], s.gap_mm[1], s.gap_mm[2], s.gap_mm[3],
             static_cast<unsigned long long>(s.stage_aim_status));
      }
    }

    // Submit layers
    std::vector<const XrCompositionLayerBaseHeader*> layers;
    XrCompositionLayerPassthroughFB pt_comp{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};
    if (pt_layer) {
      pt_comp.flags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
      pt_comp.layerHandle = pt_layer;
      layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&pt_comp));
    }

    XrCompositionLayerProjection proj{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerProjectionView proj_views[2]{};
    if (fs.shouldRender && proj_sc && !proj_imgs.empty() && local_space && locate_views &&
        acquire_img && wait_img && release_img) {
      std::uint32_t idx = 0;
      XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
      if (XR_SUCCEEDED(acquire_img(proj_sc, &ai, &idx))) {
        XrSwapchainImageWaitInfo wii{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
        wait_img(proj_sc, &wii);
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        release_img(proj_sc, &ri);

        XrViewState vs{XR_TYPE_VIEW_STATE};
        XrView views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
        XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO, nullptr,
                             XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                             fs.predictedDisplayTime, local_space};
        std::uint32_t vc = 0;
        if (XR_SUCCEEDED(locate_views(session, &vli, &vs, 2, &vc, views)) && vc == 2) {
          for (uint32_t e = 0; e < 2; ++e) {
            proj_views[e] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            proj_views[e].pose = views[e].pose;
            proj_views[e].fov = views[e].fov;
            proj_views[e].subImage = {proj_sc, {{0, 0}, {kProjSize, kProjSize}}, e};
          }
          proj.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
          proj.space = local_space;
          proj.viewCount = 2;
          proj.views = proj_views;
          layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&proj));
        }
      }
    }

    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    if (fs.shouldRender && hud_sc && !hud_imgs.empty() && view_space &&
        acquire_img && wait_img && release_img) {
      std::uint32_t idx = 0;
      XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
      if (XR_SUCCEEDED(acquire_img(hud_sc, &ai, &idx))) {
        XrSwapchainImageWaitInfo wii{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
        if (XR_SUCCEEDED(wait_img(hud_sc, &wii)) && idx < hud_imgs.size()) {
          // Redraw every frame so all swapchain ring images stay current without flicker.
          canvas.clear(rgba(8, 12, 20, 210));
          canvas.stroke_rect(4, 4, kHudW - 8, kHudH - 8, rgba(80, 145, 220));
          canvas.draw_text(20, 16, "XRDROID HAND DIAG  (RAW PICO OPENXR)", rgba(110, 220, 255), 2);
          char hdr[128];
          std::snprintf(hdr, sizeof(hdr), "RT:%s  F:%d  EXT HT:%d HI:%d AIM:%d  FOC:%d",
                        runtime_name.c_str(), frame_count,
                        adv_ht ? 1 : 0, adv_hi ? 1 : 0, adv_aim ? 1 : 0,
                        session_focused ? 1 : 0);
          canvas.draw_text(20, 38, hdr, rgba(190, 205, 225), 2);

          draw_hand_panel(canvas, 18, 66, 486, 492, "LEFT HAND", samples[0]);
          draw_hand_panel(canvas, 520, 66, 486, 492, "RIGHT HAND", samples[1]);

          glBindTexture(GL_TEXTURE_2D, hud_imgs[idx].image);
          glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kHudW, kHudH,
                          GL_RGBA, GL_UNSIGNED_BYTE, canvas.px.data());
          glFlush();
        }
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        release_img(hud_sc, &ri);

        quad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        quad.space = view_space;
        quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        quad.subImage = {hud_sc, {{0, 0}, {kHudW, kHudH}}, 0};
        quad.pose = {{0, 0, 0, 1}, {0.0f, -0.02f, -1.15f}};
        quad.size = {0.96f, 0.54f};
        layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad));
      }
    }

    XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO, nullptr, fs.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND,
                       static_cast<std::uint32_t>(layers.size()),
                       layers.empty() ? nullptr : layers.data()};
    const XrResult ef_rc = end_frame(session, &fei);
    if (XR_FAILED(ef_rc) && frame_count < 10) {
      logf("xrEndFrame failed at f=%d rc=%d", frame_count, int(ef_rc));
    }
  }

  logf("=== XRDROID HAND DIAG STOP frames=%d ===", frame_count);
  for (int i = 0; i < 2; ++i) {
    if (trackers[i] && destroy_ht) destroy_ht(trackers[i]);
  }
  if (pt_layer && destroy_pt_layer) destroy_pt_layer(pt_layer);
  if (pt && destroy_pt) destroy_pt(pt);
  if (hud_sc && destroy_sc) destroy_sc(hud_sc);
  if (proj_sc && destroy_sc) destroy_sc(proj_sc);
  if (local_space && destroy_space) destroy_space(local_space);
  if (stage_space && destroy_space) destroy_space(stage_space);
  if (view_space && destroy_space) destroy_space(view_space);
  if (action_set && destroy_action_set) destroy_action_set(action_set);
  if (session_running && end_session) end_session(session);
  if (destroy_session) destroy_session(session);
  if (destroy_instance) destroy_instance(instance);
  eglMakeCurrent(egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroySurface(egl_display, egl_surf);
  eglDestroyContext(egl_display, egl_ctx);
  eglTerminate(egl_display);
  close_log();
}

}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_handdiag_DiagActivity_nativeStart(JNIEnv* env, jclass, jobject activity, jstring log_dir_j) {
  JavaVM* vm = nullptr;
  env->GetJavaVM(&vm);
  jobject act_global = env->NewGlobalRef(activity);
  std::string log_dir;
  if (log_dir_j) {
    const char* chars = env->GetStringUTFChars(log_dir_j, nullptr);
    if (chars) {
      log_dir = chars;
      env->ReleaseStringUTFChars(log_dir_j, chars);
    }
  }
  run_diag(vm, act_global, log_dir);
  env->DeleteGlobalRef(act_global);
}

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_handdiag_DiagActivity_nativeStop(JNIEnv*, jclass) {
  g_stop.store(true);
}
