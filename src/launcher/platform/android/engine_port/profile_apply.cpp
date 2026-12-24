// Target device profile application (Sanbuff 1.6 libnative 0x190ab4..0x19446c,
// 0x199018..0x1998c8).
//
// Part of the engine runtime; module layout documented in engine_internal.h.
//
// The original keeps one process-wide profile state (the libc++ function
// static at 0x3fc02c) holding the property table, GPU/UA strings, CPU/audio/
// storage values and the profile id.  This file mirrors that state and the
// exact application order:
//
//   0x19150c profile name -> property table + setters
//   0x1922dc debug.vdesk.* overrides the ro.* entries of that table
//   0x1923d4 property context resolution (/dev/__properties__/<ctx>)
//   0x192694 inline property value write into the shared prop_info
//   0x192bd4 sync + inline all properties
//   0x192d34 Build / Build$VERSION static field reflection
//   0x19329c / 0x193d70 DisplayMetrics (getResources + Resources.getSystem)
//   0x199018 devcfg/fp_cpu_* files + sysfs redirect registration
//   0x19957c AudioSystem.getPrimaryOutput{SamplingRate,FrameCount} natives
//   0x198858 / 0x199254 / 0x1998c8 GL / sysconf / statfs hooks (fp_inline)

#include "engine_internal.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace desk {

namespace {

constexpr int kMaxProps = 0x40;
constexpr int kMaxMappedPropertyFiles = 8;
constexpr size_t kPropNameSize = 0x60;
constexpr size_t kPropValueSize = 0x60;
constexpr size_t kPropPathSize = 0xc0;
constexpr size_t kPropValueMax = 0x5c;  // PROP_VALUE_MAX on 64-bit bionic

struct PropEntry {
  char name[kPropNameSize];
  char value[kPropValueSize];
  char context_path[kPropPathSize];
};

// Layout mirrors 0x3fc02c well enough to keep the same behavior; only the
// fields that participate in the chain are modelled.
struct ProfileState {
  PropEntry props[kMaxProps];
  int prop_count = 0;
  bool overrides_applied = false;  // +0x3004
  int width = 0;                   // +0x3008
  int height = 0;                  // +0x300c
  int dpi = 0;                     // +0x3010
  int window_width = 0;            // +0x3014
  int window_height = 0;           // +0x3018
  float refresh = 0.0f;            // +0x301c
  char gpu_vendor[kPropNameSize] = {};
  char gpu_renderer[kPropNameSize] = {};
  char web_ua[0x100] = {};
  char web_platform[0x20] = {};
  int cores = 0;                   // +0x3200
  int memory_mb = 0;               // +0x3204
  int audio_rate = 0;              // +0x3208
  int audio_frames = 0;            // +0x320c
  long storage_total_mb = 0;
  long storage_free_mb = 0;
  char profile_name[0x20] = {};    // +0x32d8
  bool contexts_resolved = false;  // +0x62f8
  int mapped_count = 0;            // +0x62fc
  char mapped_files[kMaxMappedPropertyFiles][kPropPathSize] = {};
  unsigned char match_length[kMaxProps] = {};
};

ProfileState& profile_state() {
  static ProfileState state;
  return state;
}

// ---------------------------------------------------------------------------
// Property table (0x190bf4 / 0x1910c4)
// ---------------------------------------------------------------------------
int prop_put(ProfileState& state, const char* name, const char* value) {
  if (!name || !*name || !value)
    return -1;
  const size_t name_len = strlen(name);
  const size_t value_len = strlen(value);
  if (name_len >= kPropNameSize || value_len >= kPropValueSize)
    return -1;
  for (int i = 0; i < state.prop_count; ++i) {
    if (strcmp(state.props[i].name, name) == 0) {
      snprintf(state.props[i].value, kPropValueSize, "%s", value);
      return 0;
    }
  }
  if (state.prop_count >= kMaxProps)
    return -1;
  PropEntry& entry = state.props[state.prop_count];
  memset(&entry, 0, sizeof(entry));
  snprintf(entry.name, kPropNameSize, "%s", name);
  snprintf(entry.value, kPropValueSize, "%s", value);
  state.prop_count += 1;
  return 0;
}

const char* prop_get(const ProfileState& state, const char* name) {
  if (!name)
    return nullptr;
  for (int i = 0; i < state.prop_count; ++i) {
    if (strcmp(state.props[i].name, name) == 0)
      return state.props[i].value;
  }
  return nullptr;
}

// 0x190b5c baseline properties forced for every profile (including native).
void props_baseline(ProfileState& state) {
  static const char* const kBaseline[][2] = {
      {"ro.debuggable", "0"},
      {"ro.build.tags", "release-keys"},
      {"ro.secure", "1"},
      {"ro.build.type", "user"},
      {"ro.boot.verifiedbootstate", "green"},
  };
  for (const auto& kv : kBaseline)
    prop_put(state, kv[0], kv[1]);
}

// 0x191198 - device identity properties from the profile struct (+0x08..).
void props_from_profile(ProfileState& state, const TargetProfile& profile) {
  struct Pair {
    const char* prop;
    const std::string* value;
  };
  const Pair kPairs[] = {
      {"ro.product.model", &profile.model},
      {"ro.product.brand", &profile.brand},
      {"ro.product.manufacturer", &profile.manufacturer},
      {"ro.product.device", &profile.device},
      {"ro.product.name", &profile.product},
      {"ro.product.board", &profile.board},
      {"ro.build.fingerprint", &profile.fingerprint},
      {"ro.build.id", &profile.build_id},
      {"ro.build.display.id", &profile.display_id},
      {"ro.build.version.release", &profile.version_release},
      {"ro.build.version.incremental", &profile.version_incremental},
      {"ro.build.version.security_patch", &profile.security_patch},
  };
  for (const Pair& p : kPairs) {
    if (!p.value->empty())
      prop_put(state, p.prop, p.value->c_str());
  }
}

// 0x1922dc - debug.vdesk.* overrides applied once to the ro.* entries.
void props_debug_overrides(ProfileState& state) {
  if (state.overrides_applied)
    return;
  state.overrides_applied = true;
  static const char* const kOverrides[][2] = {
      {"debug.vdesk.model", "ro.product.model"},
      {"debug.vdesk.brand", "ro.product.brand"},
      {"debug.vdesk.manufacturer", "ro.product.manufacturer"},
      {"debug.vdesk.device", "ro.product.device"},
      {"debug.vdesk.product", "ro.product.name"},
      {"debug.vdesk.board", "ro.product.board"},
      {"debug.vdesk.fingerprint", "ro.build.fingerprint"},
      {"debug.vdesk.build_id", "ro.build.id"},
      {"debug.vdesk.display_id", "ro.build.display.id"},
      {"debug.vdesk.release", "ro.build.version.release"},
      {"debug.vdesk.incremental", "ro.build.version.incremental"},
      {"debug.vdesk.security_patch", "ro.build.version.security_patch"},
  };
  for (const auto& kv : kOverrides) {
    char value[PROP_VALUE_MAX] = {};
    int len = __system_property_get(kv[0], value);
    if (len > 0 && value[0] != '\0')
      prop_put(state, kv[1], value);
  }
}

// ---------------------------------------------------------------------------
// Setters (0x1919e8 .. 0x1920b8) and reset (0x191410)
// ---------------------------------------------------------------------------
void set_screen(ProfileState& state, float refresh, int width, int height,
                int dpi) {
  if (width < 1 || height < 1 || dpi < 1)
    return;
  state.width = width;
  state.height = height;
  state.dpi = dpi;
  state.refresh = refresh > 0.0f ? refresh : 0.0f;
}

void set_window(ProfileState& state, int width, int height) {
  if (width < 1 || height < 1)
    return;
  state.window_width = width;
  state.window_height = height;
}

void set_gpu(ProfileState& state, const char* vendor, const char* renderer) {
  snprintf(state.gpu_vendor, sizeof(state.gpu_vendor), "%s", vendor ? vendor : "");
  snprintf(state.gpu_renderer, sizeof(state.gpu_renderer), "%s",
           renderer ? renderer : "");
}

void set_web(ProfileState& state, const char* user_agent, const char* platform) {
  snprintf(state.web_ua, sizeof(state.web_ua), "%s", user_agent ? user_agent : "");
  snprintf(state.web_platform, sizeof(state.web_platform), "%s",
           platform ? platform : "");
}

void set_cores(ProfileState& state, int cores, int memory_mb) {
  state.cores = cores < 1 ? 0 : cores;
  state.memory_mb = memory_mb < 1 ? 0 : memory_mb;
}

void set_audio(ProfileState& state, int rate, int frames) {
  state.audio_rate = rate < 1 ? 0 : rate;
  state.audio_frames = frames < 1 ? 0 : frames;
}

int set_timezone(ProfileState& state, const char* timezone, const char* locale) {
  bool any = false;
  if (timezone && *timezone)
    any = prop_put(state, "persist.sys.timezone", timezone) == 0;
  if (locale && *locale) {
    int rc = prop_put(state, "persist.sys.locale", locale);
    any = any || rc == 0;
  }
  return any ? 0 : -1;
}

void set_storage(ProfileState& state, long total_mb, long free_mb) {
  state.storage_total_mb = total_mb < 1 ? 0 : total_mb;
  state.storage_free_mb = free_mb < 1 ? 0 : free_mb;
}

// 0x191410 - native profile: drop device identity, keep only the baseline
// properties and clear every profile-derived value.
void reset_profile(ProfileState& state) {
  state.prop_count = 0;
  props_baseline(state);
  state.width = 0;
  state.height = 0;
  state.dpi = 0;
  state.window_width = 0;
  state.window_height = 0;
  state.refresh = 0.0f;
  state.gpu_vendor[0] = '\0';
  state.gpu_renderer[0] = '\0';
  state.web_ua[0] = '\0';
  state.web_platform[0] = '\0';
  state.cores = 0;
  state.memory_mb = 0;
  state.audio_rate = 0;
  state.audio_frames = 0;
  state.storage_total_mb = 0;
  state.storage_free_mb = 0;
}

// 0x19150c - apply a profile id into the state.
void apply_profile_name(ProfileState& state, const char* name) {
  if (!name || !*name || profile_is_native(name)) {
    reset_profile(state);
    return;
  }
  TargetProfile profile;
  if (!resolve_target_profile(name, &profile)) {
    reset_profile(state);
    return;
  }
  state.prop_count = 0;
  props_baseline(state);
  props_from_profile(state, profile);
  set_screen(state, 0.0f, profile.scr_w, profile.scr_h, profile.dpi);
  set_window(state, profile.wnd_w, profile.wnd_h);
  set_gpu(state, profile.gpu_vendor.c_str(), profile.gpu_renderer.c_str());
  set_web(state, profile.web_ua.c_str(), profile.web_platform.c_str());
  set_cores(state, profile.cores, profile.mem_mb);
  set_audio(state, profile.audio_rate, profile.audio_frames);
  set_timezone(state, profile.timezone.c_str(), profile.locale.c_str());
  set_storage(state, profile.storage_total_mb, profile.storage_free_mb);
}

// 0x192228 - adopt the target profile id if it changed since last time.
void sync_profile_name(ProfileState& state) {
  const char* name = g_target_profile[0] ? g_target_profile : "p0";
  if (strcmp(name, state.profile_name) == 0)
    return;
  snprintf(state.profile_name, sizeof(state.profile_name), "%s", name);
  apply_profile_name(state, name);
  state.contexts_resolved = false;
}

// ---------------------------------------------------------------------------
// Property context resolution + inline write (0x1923d4 .. 0x192b08)
// ---------------------------------------------------------------------------
void resolve_property_contexts(ProfileState& state) {
  if (state.contexts_resolved)
    return;
  state.contexts_resolved = true;
  for (int i = 0; i < state.prop_count && i < kMaxProps; ++i) {
    state.props[i].context_path[0] = '\0';
    state.match_length[i] = 0;
  }
  static const char* const kContextFiles[] = {
      "/system/etc/selinux/plat_property_contexts",
      "/vendor/etc/selinux/vendor_property_contexts",
  };
  for (const char* file : kContextFiles) {
    FILE* fp = fopen(file, "re");
    if (!fp)
      continue;
    char line[0x200];
    while (fgets(line, sizeof(line), fp)) {
      if (line[0] == '#' || line[0] == '\n' || line[0] == '\r')
        continue;
      char prefix[256] = {};
      char context[256] = {};
      char type[64] = {};
      int fields = sscanf(line, "%255s %255s %63s", prefix, context, type);
      if (fields < 2)
        continue;
      const size_t prefix_len = strlen(prefix);
      for (int i = 0; i < state.prop_count && i < kMaxProps; ++i) {
        if (state.match_length[i] < prefix_len &&
            strncmp(state.props[i].name, prefix, prefix_len) == 0) {
          state.match_length[i] = static_cast<unsigned char>(prefix_len);
          snprintf(state.props[i].context_path, kPropPathSize,
                   "/dev/__properties__/%s", context);
        }
      }
    }
    fclose(fp);
  }
}

// 0x198270: locate the mapping that backs the property area.
bool property_mapping(const void* pi, uintptr_t* base, size_t* size) {
  FILE* fp = fopen("/proc/self/maps", "re");
  if (!fp)
    return false;
  char line[1024];
  const uintptr_t address = reinterpret_cast<uintptr_t>(pi);
  bool found = false;
  while (fgets(line, sizeof(line), fp)) {
    unsigned long start = 0, end = 0, offset = 0, inode = 0;
    char perms[8] = {};
    char dev[32] = {};
    char path[768] = {};
    int n = sscanf(line, "%lx-%lx %7s %lx %31s %lu %767s", &start, &end, perms,
                   &offset, dev, &inode, path);
    if (n < 6 || path[0] == '\0')
      continue;
    if (strncmp(path, "/dev/__properties__/", 21) != 0)
      continue;
    if (address >= start && address < end) {
      *base = static_cast<uintptr_t>(start);
      *size = static_cast<size_t>(end - start);
      found = true;
      break;
    }
  }
  fclose(fp);
  return found;
}

// 0x19929 58: remap the property-area file writable at the address the
// process already maps it at (MAP_SHARED | MAP_FIXED).
int ensure_writable_mapping(ProfileState& state, const char* context_path,
                            const void* pi) {
  for (int i = 0; i < state.mapped_count; ++i) {
    if (strcmp(state.mapped_files[i], context_path) == 0)
      return 0;
  }
  int fd = open(context_path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return -1;
  struct stat info {};
  if (fstat(fd, &info) != 0 || info.st_size <= 0) {
    close(fd);
    return -1;
  }
  uintptr_t base = 0;
  size_t mapped_size = 0;
  if (!property_mapping(pi, &base, &mapped_size) ||
      static_cast<size_t>(info.st_size) > mapped_size) {
    close(fd);
    return -1;
  }
  void* addr = mmap(reinterpret_cast<void*>(base), static_cast<size_t>(info.st_size),
                    PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
  const bool ok = addr != MAP_FAILED;
  if (ok && state.mapped_count < kMaxMappedPropertyFiles) {
    snprintf(state.mapped_files[state.mapped_count], kPropPathSize, "%s",
             context_path);
    state.mapped_count += 1;
  }
  close(fd);
  return ok ? 0 : -1;
}

// 0x192694: write one property value directly into the shared prop_info.
// Layout on 64-bit bionic: uint32 serial; char value[92]; char name[].
int inline_one_property(ProfileState& state, int index) {
  PropEntry& entry = state.props[index];
  const size_t value_len = strlen(entry.value);
  if (value_len >= kPropValueMax)
    return -1;
  if (entry.context_path[0] == '\0')
    return -1;
  const prop_info* pi = __system_property_find(entry.name);
  if (!pi)
    return -1;
  if (ensure_writable_mapping(state, entry.context_path, pi) != 0)
    return -1;
  pi = __system_property_find(entry.name);
  if (!pi)
    return -1;
  auto* header = reinterpret_cast<volatile uint32_t*>(const_cast<prop_info*>(pi));
  const uint32_t old_serial = *header;
  *header = old_serial | 1u;  // dirty
  __sync_synchronize();
  strlcpy(reinterpret_cast<char*>(const_cast<prop_info*>(pi)) + 4, entry.value,
          kPropValueMax);
  *header = (((old_serial | 1u) + 1u) & 0xfffffeu) |
            (static_cast<uint32_t>(value_len) << 24);
  return 0;
}

// 0x192bd4
int inline_properties(ProfileState& state) {
  sync_profile_name(state);
  resolve_property_contexts(state);
  int applied = 0;
  for (int i = 0; i < state.prop_count; ++i) {
    if (inline_one_property(state, i) == 0)
      applied += 1;
  }
  return applied;
}

// ---------------------------------------------------------------------------
// android.os.Build / Build$VERSION reflection (0x192d34)
// ---------------------------------------------------------------------------
struct BuildField {
  const char* prop;
  const char* field;
};

void apply_build_fields(JNIEnv* env, ProfileState& state) {
  props_debug_overrides(state);
  if (!env)
    return;
  static const BuildField kBuildFields[] = {
      {"ro.product.model", "MODEL"},
      {"ro.product.brand", "BRAND"},
      {"ro.product.manufacturer", "MANUFACTURER"},
      {"ro.product.device", "DEVICE"},
      {"ro.product.name", "PRODUCT"},
      {"ro.product.board", "BOARD"},
      {"ro.build.fingerprint", "FINGERPRINT"},
      {"ro.build.id", "ID"},
      {"ro.build.display.id", "DISPLAY"},
      {"ro.build.tags", "TAGS"},
      {"ro.build.type", "TYPE"},
      {"ro.soc.manufacturer", "SOC_MANUFACTURER"},
      {"ro.soc.model", "SOC_MODEL"},
  };
  static const BuildField kVersionFields[] = {
      {"ro.build.version.release", "RELEASE"},
      {"ro.build.version.incremental", "INCREMENTAL"},
      {"ro.build.version.security_patch", "SECURITY_PATCH"},
  };
  struct ClassFields {
    const char* name;
    const BuildField* fields;
    size_t count;
  };
  const ClassFields kClasses[] = {
      {"android/os/Build", kBuildFields, sizeof(kBuildFields) / sizeof(kBuildFields[0])},
      {"android/os/Build$VERSION", kVersionFields,
       sizeof(kVersionFields) / sizeof(kVersionFields[0])},
  };
  for (const ClassFields& entry : kClasses) {
    jclass cls = env->FindClass(entry.name);
    if (!cls) {
      env->ExceptionClear();
      continue;
    }
    for (size_t i = 0; i < entry.count; ++i) {
      const char* value = prop_get(state, entry.fields[i].prop);
      if (!value)
        continue;
      jfieldID field = env->GetStaticFieldID(cls, entry.fields[i].field,
                                             "Ljava/lang/String;");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        field = nullptr;
      }
      if (!field)
        continue;
      jstring jvalue = env->NewStringUTF(value);
      if (!jvalue) {
        env->ExceptionClear();
        continue;
      }
      env->SetStaticObjectField(cls, field, jvalue);
      env->DeleteLocalRef(jvalue);
      // Read back through the reflected field and release the UTF buffer so
      // the Java side observes the new value before the guest starts.
      if (env->ExceptionCheck())
        env->ExceptionClear();
      jstring current = static_cast<jstring>(
          env->GetStaticObjectField(cls, field));
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        current = nullptr;
      }
      if (current) {
        const char* text = env->GetStringUTFChars(current, nullptr);
        if (text) {
          env->ReleaseStringUTFChars(current, text);
        } else {
          env->ExceptionClear();
        }
        env->DeleteLocalRef(current);
      }
    }
    env->DeleteLocalRef(cls);
  }
  if (env->ExceptionCheck())
    env->ExceptionClear();
}

// ---------------------------------------------------------------------------
// DisplayMetrics (0x19329c / 0x193d70)
// ---------------------------------------------------------------------------
// 0x193d70
bool apply_display_metrics(JNIEnv* env, jobject metrics, const ProfileState& state) {
  if (!env || !metrics)
    return false;
  jclass cls = env->GetObjectClass(metrics);
  if (!cls) {
    env->ExceptionClear();
    return false;
  }
  jfieldID width = env->GetFieldID(cls, "widthPixels", "I");
  jfieldID height = env->GetFieldID(cls, "heightPixels", "I");
  jfieldID density_dpi = env->GetFieldID(cls, "densityDpi", "I");
  jfieldID density = env->GetFieldID(cls, "density", "F");
  jfieldID scaled_density = env->GetFieldID(cls, "scaledDensity", "F");
  jfieldID xdpi = env->GetFieldID(cls, "xdpi", "F");
  jfieldID ydpi = env->GetFieldID(cls, "ydpi", "F");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    if (!width || !height || !density_dpi || !density) {
      env->DeleteLocalRef(cls);
      return false;
    }
  }
  bool applied = false;
  if (width && height && density_dpi && density) {
    const float scale = static_cast<float>(state.dpi) / 160.0f;
    env->SetIntField(metrics, width, state.width);
    env->SetIntField(metrics, height, state.height);
    env->SetIntField(metrics, density_dpi, state.dpi);
    env->SetFloatField(metrics, density, scale);
    if (scaled_density)
      env->SetFloatField(metrics, scaled_density, scale);
    if (xdpi)
      env->SetFloatField(metrics, xdpi, static_cast<float>(state.dpi));
    if (ydpi)
      env->SetFloatField(metrics, ydpi, static_cast<float>(state.dpi));
    applied = true;
  }
  if (env->ExceptionCheck())
    env->ExceptionClear();
  env->DeleteLocalRef(cls);
  return applied;
}

// 0x1937d4 - debug.vdesk.screen "WxHxD[fx]"
bool read_debug_screen(int* width, int* height, int* dpi, float* refresh) {
  char value[64] = {};
  if (__system_property_get("debug.vdesk.screen", value) < 1)
    return false;
  int w = 0, h = 0, d = 0;
  float fps = 0.0f;
  int n = sscanf(value, "%dx%dx%d%f", &w, &h, &d, &fps);
  if (n < 3 || w < 1 || h < 1 || d < 1)
    return false;
  *width = w;
  *height = h;
  *dpi = d;
  *refresh = (n >= 4 && fps > 0.0f) ? fps : 0.0f;
  return true;
}

// 0x19399c - debug.vdesk.window "WxH"
bool read_debug_window(int* width, int* height) {
  char value[48] = {};
  if (__system_property_get("debug.vdesk.window", value) < 1)
    return false;
  int w = 0, h = 0;
  if (sscanf(value, "%dx%d", &w, &h) < 2 || w < 1 || h < 1)
    return false;
  *width = w;
  *height = h;
  return true;
}

void apply_display(JNIEnv* env, jobject app) {
  if (!env || !app)
    return;
  ProfileState& state = profile_state();
  if (state.width < 1 || state.height < 1 || state.dpi < 1) {
    int w = 0, h = 0, d = 0;
    float fps = 0.0f;
    if (!read_debug_screen(&w, &h, &d, &fps))
      return;
    set_screen(state, fps, w, h, d);
  }
  if (state.window_width < 1 || state.window_height < 1) {
    int w = 0, h = 0;
    if (read_debug_window(&w, &h))
      set_window(state, w, h);
  }
  jclass context_cls = env->FindClass("android/content/Context");
  if (!context_cls) {
    env->ExceptionClear();
    return;
  }
  jmethodID get_resources = env->GetMethodID(
      context_cls, "getResources", "()Landroid/content/res/Resources;");
  env->DeleteLocalRef(context_cls);
  if (!get_resources) {
    env->ExceptionClear();
    return;
  }
  jclass resources_cls = env->FindClass("android/content/res/Resources");
  if (!resources_cls) {
    env->ExceptionClear();
    return;
  }
  jmethodID get_display_metrics = env->GetMethodID(
      resources_cls, "getDisplayMetrics", "()Landroid/util/DisplayMetrics;");
  if (!get_display_metrics) {
    env->ExceptionClear();
    env->DeleteLocalRef(resources_cls);
    return;
  }
  auto apply_resources = [&](jobject resources) {
    if (!resources) return;
    jobject metrics = env->CallObjectMethod(resources, get_display_metrics);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      metrics = nullptr;
    }
    if (metrics) {
      apply_display_metrics(env, metrics, state);
      env->DeleteLocalRef(metrics);
    }
  };

  jobject resources = env->CallObjectMethod(app, get_resources);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    resources = nullptr;
  }
  if (resources) {
    apply_resources(resources);
    env->DeleteLocalRef(resources);
  }
  jmethodID get_system = env->GetStaticMethodID(
      resources_cls, "getSystem", "()Landroid/content/res/Resources;");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    get_system = nullptr;
  }
  if (get_system) {
    jobject system = env->CallStaticObjectMethod(resources_cls, get_system);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      system = nullptr;
    }
    if (system) {
      apply_resources(system);
      env->DeleteLocalRef(system);
    }
  }
  env->DeleteLocalRef(resources_cls);
  if (env->ExceptionCheck())
    env->ExceptionClear();
}

// ---------------------------------------------------------------------------
// AudioSystem natives (0x19957c)
// ---------------------------------------------------------------------------
int g_audio_rate_value = 0;
int g_audio_frames_value = 0;

jint JNICALL audio_sampling_rate_proxy(JNIEnv*, jclass) {
  return g_audio_rate_value;
}

jint JNICALL audio_frame_count_proxy(JNIEnv*, jclass) {
  return g_audio_frames_value;
}

void apply_audio_system(JNIEnv* env) {
  if (!env)
    return;
  ProfileState& state = profile_state();
  g_audio_rate_value = state.audio_rate;
  g_audio_frames_value = state.audio_frames;
  if (state.audio_rate < 1 && state.audio_frames < 1)
    return;
  jclass cls = env->FindClass("android/media/AudioSystem");
  if (!cls) {
    env->ExceptionClear();
    return;
  }
  JNINativeMethod methods[2] = {};
  int count = 0;
  if (state.audio_rate > 0) {
    methods[count++] = {const_cast<char*>("getPrimaryOutputSamplingRate"),
                        const_cast<char*>("()I"),
                        reinterpret_cast<void*>(&audio_sampling_rate_proxy)};
  }
  if (state.audio_frames > 0) {
    methods[count++] = {const_cast<char*>("getPrimaryOutputFrameCount"),
                        const_cast<char*>("()I"),
                        reinterpret_cast<void*>(&audio_frame_count_proxy)};
  }
  if (count > 0)
    env->RegisterNatives(cls, methods, count);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  env->DeleteLocalRef(cls);
}

// ---------------------------------------------------------------------------
// devcfg/fp_cpu_* (0x199018) + sysfs redirect (0x2ec31c)
// ---------------------------------------------------------------------------
void devcfg_dir(char* out, size_t size) {
  char files[512] = {};
  if (!host_files_root(files, sizeof(files))) {
    out[0] = '\0';
    return;
  }
  snprintf(out, size, "%s/devcfg", files);
}

void write_cpu_files() {
  ProfileState& state = profile_state();
  if (state.cores < 1)
    return;
  static bool done = false;
  if (done)
    return;
  done = true;
  char dir[640] = {};
  devcfg_dir(dir, sizeof(dir));
  if (!dir[0])
    return;
  mkdir(dir, 0700);
  char content[32] = {};
  if (state.cores == 1)
    snprintf(content, sizeof(content), "0\n");
  else
    snprintf(content, sizeof(content), "0-%d\n", state.cores - 1);
  static const char* const kNodes[] = {"possible", "online", "present"};
  for (const char* node : kNodes) {
    char target[760] = {};
    char sysfs[256] = {};
    snprintf(target, sizeof(target), "%s/fp_cpu_%s", dir, node);
    snprintf(sysfs, sizeof(sysfs), "/sys/devices/system/cpu/%s", node);
    FILE* fp = fopen(target, "we");
    if (!fp)
      continue;
    bool wrote = fwrite(content, 1, strlen(content), fp) == strlen(content);
    fclose(fp);
    if (wrote)
      register_redirect_path(sysfs, target);
  }
}

}  // namespace

const char* target_profile_name() {
  return profile_state().profile_name;
}

// 0x1942fc
bool target_profile_fp_inline() {
  char value[PROP_VALUE_MAX] = {};
  int len = __system_property_get("debug.vdesk.fp_inline", value);
  return len > 0 && value[0] == '1';
}

void target_profile_write_cpu_files() {
  write_cpu_files();
}

// 0x194360 / 0x1917f4ac tail: apply the profile to the current process.
void target_profile_apply(JNIEnv* env, jobject app) {
  // The host process keeps its own identity; Sanbuff only applies profiles in
  // virtual worker processes (0x2a6728 host branch skips 0x17f4ac).
  if (is_host_process())
    return;
  ProfileState& state = profile_state();
  sync_profile_name(state);
  inline_properties(state);
  apply_build_fields(env, state);
  const bool fp_inline = target_profile_fp_inline();
  if (fp_inline) {
    target_profile_install_hooks(!is_host_process());
  }
  write_cpu_files();
  apply_audio_system(env);
  if (!app && env)
    app = zygote_current_application(env);
  if (app)
    apply_display(env, app);
  if (env && env->ExceptionCheck())
    env->ExceptionClear();
}

// 0x19446c (DisplayMetrics only entry used by the renderer path).
void target_profile_apply_display(JNIEnv* env, jobject app) {
  if (!app && env)
    app = zygote_current_application(env);
  apply_display(env, app);
}

// 0x194360 hook install branch.
void target_profile_install_hooks(bool allow_gl) {
  ProfileState& state = profile_state();
  if (!target_profile_fp_inline())
    return;
  if (allow_gl && (state.gpu_vendor[0] || state.gpu_renderer[0]))
    profile_install_gl_hooks(state.gpu_vendor, state.gpu_renderer);
  if (state.cores > 0 || state.memory_mb > 0)
    profile_install_sysconf_hook(state.cores, state.memory_mb);
  if (state.storage_total_mb > 0 || state.storage_free_mb > 0)
    profile_install_statfs_hook(state.storage_total_mb, state.storage_free_mb);
}

}  // namespace desk
