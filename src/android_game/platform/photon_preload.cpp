// SPDX-License-Identifier: GPL-3.0-or-later
// Photon's next-video decoder preload has two gaps in the PICO sandbox:
//   * MyVulkanSurfacePlugin.PreloadVideo() skips the decoder until
//     LoginManager.HeadsetType is initialized (OVRPlugin.GetSystemHeadsetType),
//     which only happens after Photon's own backend login finishes;
//   * VideoPreloadPolicy.ShouldPreloadNextFeed() rejects half-equirectangular
//     (VR180) feeds, which are the common case in Photon's spatial feed, so the
//     next decoder is never prepared and every swipe has to build one.
// The headset is a Quest 3 here, which has decoder headroom for the preload.
// Set the headset type as soon as IL2CPP is available and prepare the next
// feed's decoder in PreloadUpcomingVideos even when the game's policy skipped
// it. The managed call runs on PreloadUpcomingVideos' own (main) thread with
// the direct IL2CPP method ABI; il2cpp_runtime_invoke did not execute the
// bool-returning method body in this runtime.
#include <android/log.h>
#include <dlfcn.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

#if defined(__aarch64__)
#include "dobby.h"
#endif

namespace {

constexpr const char* kTag = "XRdroidPhoton";
constexpr int kQuest3HeadsetType = 11;

struct Il2CppDomain;
struct Il2CppAssembly;
struct Il2CppImage;
struct Il2CppClass;
struct Il2CppObject;
struct MethodInfo;
struct FieldInfo;

using DomainGetFn = Il2CppDomain* (*)();
using GetAssembliesFn = const Il2CppAssembly* const* (*)(const Il2CppDomain*, size_t*);
using AssemblyGetImageFn = const Il2CppImage* (*)(const Il2CppAssembly*);
using ImageGetNameFn = const char* (*)(const Il2CppImage*);
using ClassFromNameFn = Il2CppClass* (*)(const Il2CppImage*, const char*, const char*);
using ClassGetMethodFn = const MethodInfo* (*)(Il2CppClass*, const char*, int);
using RuntimeInvokeFn = Il2CppObject* (*)(const MethodInfo*, void*, void**, void**);
using ClassGetFieldFn = FieldInfo* (*)(Il2CppClass*, const char*);
using FieldGetValueFn = void (*)(Il2CppObject*, FieldInfo*, void*);
using FieldStaticSetValueFn = void (*)(FieldInfo*, void*);
using ObjectGetClassFn = Il2CppClass* (*)(Il2CppObject*);
using ThreadAttachFn = void* (*)(Il2CppDomain*);
using ThreadDetachFn = void (*)(void*);
using StringLengthFn = int32_t (*)(Il2CppObject*);

struct Api {
  DomainGetFn domain_get = nullptr;
  GetAssembliesFn get_assemblies = nullptr;
  AssemblyGetImageFn assembly_get_image = nullptr;
  ImageGetNameFn image_get_name = nullptr;
  ClassFromNameFn class_from_name = nullptr;
  ClassGetMethodFn class_get_method = nullptr;
  RuntimeInvokeFn runtime_invoke = nullptr;
  ClassGetFieldFn class_get_field = nullptr;
  FieldGetValueFn field_get_value = nullptr;
  FieldStaticSetValueFn field_static_set = nullptr;
  ObjectGetClassFn object_get_class = nullptr;
  ThreadAttachFn thread_attach = nullptr;
  ThreadDetachFn thread_detach = nullptr;
  StringLengthFn string_length = nullptr;

  template <class T>
  bool load(void* handle, const char* name, T& out) {
    void* symbol = handle ? dlsym(handle, name) : nullptr;
    if (!symbol) symbol = dlsym(RTLD_DEFAULT, name);
    if (!symbol) return false;
    out = reinterpret_cast<T>(symbol);
    return true;
  }
};

Api g_api;
FieldInfo* g_app_model_field = nullptr;
FieldInfo* g_current_feed_field = nullptr;
FieldInfo* g_current_feed_list_field = nullptr;
FieldInfo* g_remote_video_uri_field = nullptr;
const MethodInfo* g_preload_video = nullptr;
using PreloadUpcomingFn = void (*)(void*, const MethodInfo*);
PreloadUpcomingFn g_original_preload_upcoming = nullptr;

template <class T>
bool load_symbol(void* handle, const char* name, T& out) {
  return g_api.load(handle, name, out);
}

bool resolve_api(void* handle) {
  return load_symbol(handle, "il2cpp_domain_get", g_api.domain_get) &&
         load_symbol(handle, "il2cpp_domain_get_assemblies", g_api.get_assemblies) &&
         load_symbol(handle, "il2cpp_assembly_get_image", g_api.assembly_get_image) &&
         load_symbol(handle, "il2cpp_image_get_name", g_api.image_get_name) &&
         load_symbol(handle, "il2cpp_class_from_name", g_api.class_from_name) &&
         load_symbol(handle, "il2cpp_class_get_method_from_name", g_api.class_get_method) &&
         load_symbol(handle, "il2cpp_runtime_invoke", g_api.runtime_invoke) &&
         load_symbol(handle, "il2cpp_class_get_field_from_name", g_api.class_get_field) &&
         load_symbol(handle, "il2cpp_field_get_value", g_api.field_get_value) &&
         load_symbol(handle, "il2cpp_field_static_set_value", g_api.field_static_set) &&
         load_symbol(handle, "il2cpp_object_get_class", g_api.object_get_class) &&
         load_symbol(handle, "il2cpp_thread_attach", g_api.thread_attach) &&
         load_symbol(handle, "il2cpp_thread_detach", g_api.thread_detach) &&
         load_symbol(handle, "il2cpp_string_length", g_api.string_length);
}

Il2CppImage* find_assembly_image(const char* wanted) {
  const Il2CppDomain* domain = g_api.domain_get();
  if (!domain) return nullptr;
  size_t count = 0;
  const Il2CppAssembly* const* assemblies = g_api.get_assemblies(domain, &count);
  if (!assemblies) return nullptr;
  for (size_t i = 0; i < count; ++i) {
    const Il2CppImage* image = g_api.assembly_get_image(assemblies[i]);
    const char* name = image ? g_api.image_get_name(image) : nullptr;
    if (name && std::strcmp(name, wanted) == 0) return const_cast<Il2CppImage*>(image);
  }
  return nullptr;
}

Il2CppObject* invoke0(const MethodInfo* method, void* object) {
  if (!method || !object) return nullptr;
  void* exception = nullptr;
  Il2CppObject* result = g_api.runtime_invoke(method, object, nullptr, &exception);
  return exception ? nullptr : result;
}

const MethodInfo* method_on(Il2CppObject* object, const char* name, int argc) {
  Il2CppClass* klass = object ? g_api.object_get_class(object) : nullptr;
  return klass ? g_api.class_get_method(klass, name, argc) : nullptr;
}

void preload_next_decoder(void* self) {
  if (!g_app_model_field || !g_current_feed_field || !g_current_feed_list_field || !g_preload_video)
    return;
  void* app_model = nullptr;
  g_api.field_get_value(static_cast<Il2CppObject*>(self), g_app_model_field, &app_model);
  if (!app_model) return;
  Il2CppObject* current_prop = nullptr;
  Il2CppObject* list_prop = nullptr;
  g_api.field_get_value(static_cast<Il2CppObject*>(app_model), g_current_feed_field, &current_prop);
  g_api.field_get_value(static_cast<Il2CppObject*>(app_model), g_current_feed_list_field, &list_prop);
  if (!current_prop || !list_prop) return;
  Il2CppObject* current = invoke0(method_on(current_prop, "get_CurrentValue", 0), current_prop);
  Il2CppObject* feed_list = invoke0(method_on(list_prop, "get_CurrentValue", 0), list_prop);
  if (!current || !feed_list) return;
  Il2CppObject* next = invoke0(method_on(feed_list, "GetNextFeed", 0), feed_list);
  if (!next) return;
  if (g_remote_video_uri_field) {
    Il2CppObject* uri = nullptr;
    g_api.field_get_value(next, g_remote_video_uri_field, &uri);
    if (!uri || g_api.string_length(uri) <= 0) return;
  }
  using PreloadVideoFn = bool (*)(void*, void*, const MethodInfo*);
  const auto preload = reinterpret_cast<PreloadVideoFn>(*reinterpret_cast<void* const*>(g_preload_video));
  preload(self, next, g_preload_video);
}

void preload_upcoming_after(void* self, const MethodInfo* method);

struct InvokeOriginal {
  void* self;
  const MethodInfo* method;
  ~InvokeOriginal() {
    if (g_original_preload_upcoming) g_original_preload_upcoming(self, method);
  }
};

// Prepare the next decoder first, then let the game's own PreloadUpcomingVideos
// run: when its policy accepts the feed, PreloadVideo reuses this request and
// UpdatePreloadWindow(true) skips the next item; when the policy rejects a
// VR180 feed, UpdatePreloadWindow(false) still keeps the window cache.
void preload_upcoming_after(void* self, const MethodInfo* method) {
  InvokeOriginal original_guard{self, method};
  preload_next_decoder(self);
}

// Returns true once patching is finished or this is not Photon.
bool install() {
  Il2CppImage* image = find_assembly_image("Assembly-CSharp.dll");
  if (!image) return false;
  Il2CppClass* plugin = g_api.class_from_name(image, "", "MyVulkanSurfacePlugin");
  if (!plugin) return true;
  Il2CppClass* app_model = g_api.class_from_name(image, "PhotonUnity.PhotonApp", "AppModel");
  if (!app_model) return false;
  g_app_model_field = g_api.class_get_field(plugin, "appModel");
  g_current_feed_field = g_api.class_get_field(app_model, "CurrentFeed");
  g_current_feed_list_field = g_api.class_get_field(app_model, "CurrentFeedList");
  g_preload_video = g_api.class_get_method(plugin, "PreloadVideo", 1);
  if (!g_app_model_field || !g_current_feed_field || !g_current_feed_list_field || !g_preload_video) {
    __android_log_print(ANDROID_LOG_WARN, kTag, "Photon preload members unavailable");
    return true;
  }
  Il2CppClass* feed = g_api.class_from_name(image, "PhotonUnity.PhotonApp.Models", "Feed");
  if (feed) g_remote_video_uri_field = g_api.class_get_field(feed, "remoteVideoUri");

  Il2CppClass* login = g_api.class_from_name(image, "PhotonUnity.PhotonApp", "LoginManager");
  if (login) {
    FieldInfo* headset = g_api.class_get_field(login, "_HeadsetType_k__BackingField");
    if (!headset) headset = g_api.class_get_field(login, "<HeadsetType>k__BackingField");
    if (headset) {
      std::int32_t quest3 = kQuest3HeadsetType;
      g_api.field_static_set(headset, &quest3);
      __android_log_print(ANDROID_LOG_INFO, kTag, "LoginManager.HeadsetType=Meta_Quest_3");
    }
  }

  const MethodInfo* preload = g_api.class_get_method(plugin, "PreloadUpcomingVideos", 0);
  if (!preload) {
    __android_log_print(ANDROID_LOG_WARN, kTag, "PreloadUpcomingVideos not found");
    return true;
  }
#if defined(__aarch64__)
  void* entry = *reinterpret_cast<void* const*>(preload);
  const int result = DobbyHook(entry, reinterpret_cast<void*>(&preload_upcoming_after),
                               reinterpret_cast<void**>(&g_original_preload_upcoming));
  __android_log_print(result == 0 ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, kTag,
                      "PreloadUpcomingVideos hook result=%d", result);
#else
  (void)preload;
#endif
  return true;
}

void watch_for_il2cpp() {
  void* il2cpp_thread = nullptr;
  bool mapped = false;
  bool resolved = false;
  // IL2CPP is mapped early in Unity startup; wait for its runtime instead of
  // calling into it while il2cpp_init is still running on the main thread.
  for (int attempt = 0; attempt < 400; ++attempt) {
    void* handle = dlopen("libil2cpp.so", RTLD_NOW | RTLD_NOLOAD);
    if (!handle) {
      FILE* maps = std::fopen("/proc/self/maps", "re");
      if (maps) {
        char line[512];
        while (std::fgets(line, sizeof(line), maps)) {
          if (std::strstr(line, "libil2cpp.so")) {
            char path[384] = {};
            if (std::sscanf(line, "%*x-%*x %*s %*s %*s %*s %383s", path) == 1)
              handle = dlopen(path, RTLD_NOW | RTLD_NOLOAD);
            break;
          }
        }
        std::fclose(maps);
      }
    }
    if (!handle) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      continue;
    }
    if (!mapped) {
      mapped = true;
      std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    }
    if (!resolved) {
      resolved = resolve_api(handle);
      if (!resolved) {
        dlclose(handle);
        return;
      }
    }
    if (!il2cpp_thread) {
      Il2CppDomain* domain = g_api.domain_get();
      if (!domain) {
        dlclose(handle);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        continue;
      }
      il2cpp_thread = g_api.thread_attach(domain);
    }
    const bool done = install();
    dlclose(handle);
    if (done) {
      if (il2cpp_thread && g_api.thread_detach) g_api.thread_detach(il2cpp_thread);
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  if (il2cpp_thread && g_api.thread_detach) g_api.thread_detach(il2cpp_thread);
}

}  // namespace

// Called once the Platform loader is attached to a guest; the thread exits
// quietly for games that never load IL2CPP (and for non-Photon Unity games).
void venture_start_photon_preload_patch() {
  static std::atomic_bool started{false};
  if (started.exchange(true)) return;
  std::thread(watch_for_il2cpp).detach();
}
