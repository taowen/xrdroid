// SPDX-License-Identifier: GPL-3.0-or-later
// Frame loop, crop handling, and reference space handlers.
// Split out of src/quest_layer/layer.cpp.
#include "quest_layer/layer_state.h"

#ifdef __ANDROID__
#include "quest_layer/projection_depth.h"
#endif
#include "runtime/xr/subimage_rect.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <memory_resource>

namespace venture::quest_layer::detail {
namespace {

// Unity's main thread can recenter while the render thread is finishing
// a frame on the old origin. As on the desktop path, retain that actual
// reference space until a submitted frame no longer uses it.
struct Reference {
  std::shared_ptr<Instance> instance;
  XrSession session;
  bool retired = false;
};

std::mutex space_mutex;
std::unordered_map<XrSpace, Reference> references;

void collect_spaces(Instance& instance, XrSession session, const XrFrameEndInfo& info) {
  std::vector<XrSpace> finished;
  {
    std::lock_guard lock(space_mutex);
    std::erase_if(references, [&](const auto& entry) {
      const auto& [space, ref] = entry;
      if (!ref.retired || ref.session != session) return false;
      for (std::uint32_t i = 0; i < info.layerCount; ++i) {
        if (info.layers[i] && info.layers[i]->space == space) {
          VENTURE_QUEST_RECORD_ONCE(std::string("shim: retained the previous tracking origin for a pending frame"));
          return false;
        }
      }
      finished.push_back(space);
      --instance.retired_spaces;
      return true;
    });
  }
  for (auto space : finished) instance.destroy_space(space);
}

// The desktop bridge clips partially overlapping eye rectangles before the
// compositor sees them. On a headset the OpenXR layer is the only such hop.
// Keep the game's original pointers on the common path. Copies live only
// through the downstream call, with space for a stereo frame on the stack.
class FrameCrops {
  std::byte buffer[1536];
  std::pmr::monotonic_buffer_resource scratch{buffer, sizeof(buffer)};
  XrFrameEndInfo frame;

  template <typename T>
  T* copy(const T* source, std::size_t count = 1) {
    auto* target = static_cast<T*>(scratch.allocate(count * sizeof(T), alignof(T)));
    std::memcpy(target, source, count * sizeof(T));
    return target;
  }

  static bool clip(XrSession session, XrSwapchainSubImage& image, PicoViews* views = nullptr,
                   bool* flip_external = nullptr) {
    if (!image.swapchain) return false;
    // Keep xrEndFrame off the global lock once the eye, motion and depth
    // images are known. Cache values only, never runtime or map pointers.
    struct Extent {
      XrSwapchain handle;
      std::uint32_t width, height;
      PicoViews views;
      bool flip_external;
    };
    struct Cache {
      XrSession session;
      std::uint64_t generation;
      std::array<Extent, 8> entries;
      std::size_t next;
    };
    static thread_local Cache cache{};
    const auto generation = chain_extent_generation();
    if (generation != cache.generation || cache.session != session) cache = {session, generation, {}, 0};
    auto found = std::ranges::find(cache.entries, image.swapchain, &Extent::handle);
    if (found == cache.entries.end()) {
      ChainExtent extent{};
      if (!lookup_chain_extent(session, image.swapchain, extent)) return false;
      found = cache.entries.begin() + cache.next;
      *found = {image.swapchain, extent.width, extent.height, extent.views, extent.flip_external};
      cache.next = (cache.next + 1) % cache.entries.size();
    }
    if (flip_external) *flip_external = found->flip_external;
    const auto rect = xr::clipped_subimage(image.imageRect, found->width, found->height);
    if (!rect) return false;
    if (views) *views = found->views;
    image.imageRect = *rect;
    return true;
  }

  // Keep the depth and motion images in their own swapchains' coordinates.
  // Preserve an unknown tail verbatim, including its position in the chain.
  const void* attachments(XrSession session, const void* source, unsigned left = 2) {
    if (!source || !left) return source;
    const auto type = static_cast<const XrBaseInStructure*>(source)->type;
    if (type == XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR) {
      auto depth = *static_cast<const XrCompositionLayerDepthInfoKHR*>(source);
      const auto next = attachments(session, depth.next, left - 1);
      if (!clip(session, depth.subImage) && next == depth.next) return source;
      depth.next = next;
      return copy(&depth);
    }
    if (type == XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB) {
      auto warp = *static_cast<const XrCompositionLayerSpaceWarpInfoFB*>(source);
      const auto next = attachments(session, warp.next, left - 1);
      const bool motion = clip(session, warp.motionVectorSubImage);
      if (!clip(session, warp.depthSubImage) && !motion && next == warp.next) return source;
      warp.next = next;
      return copy(&warp);
    }
    return source;
  }

  // Any one invalid menu or video layer can cause the compositor to
  // reject the entire frame. Preserve its shape, order and extension list.
  template <class T>
  const XrCompositionLayerBaseHeader* overlay(XrSession session, const XrCompositionLayerBaseHeader* base) {
    const auto* layer = reinterpret_cast<const T*>(base);
    auto image = layer->subImage;
    bool flip_external = false;
    const bool cropped = clip(session, image, nullptr, &flip_external);
    const auto* layout = flip_external && (base->type == XR_TYPE_COMPOSITION_LAYER_QUAD ||
                                           base->type == XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR)
                             ? static_cast<const XrCompositionLayerImageLayoutFB*>(layer->next)
                             : nullptr;
    const bool flip = layout && layout->type == XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB;
    if (!cropped && !flip) return base;
    auto* result = copy(layer);
    if (cropped) {
      result->subImage = image;
      VENTURE_QUEST_RECORD_ONCE("shim: clipped an overlay rectangle to its swapchain");
    }
    if (flip) {
      auto* converted = copy(layout);
      converted->flags ^= XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB;
      result->next = converted;
      VENTURE_QUEST_RECORD_ONCE("Adjusted PICO Vulkan Surface image origin");
    }
    return reinterpret_cast<const XrCompositionLayerBaseHeader*>(result);
  }

  static bool flipped(const XrCompositionLayerProjection& projection) {
    for (auto* item = static_cast<const XrBaseInStructure*>(projection.next); item; item = item->next)
      if (item->type == XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB)
        return reinterpret_cast<const XrCompositionLayerImageLayoutFB*>(item)->flags &
               XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB;
    return false;
  }

 public:
  bool projection_submitted = false, passthrough_submitted = false;

  const XrFrameEndInfo* apply(XrSession session, const XrFrameEndInfo* info) {
    if (!info || !info->layers || info->type != XR_TYPE_FRAME_END_INFO) return info;
    const XrCompositionLayerBaseHeader** layers = nullptr;
    for (std::uint32_t i = 0; i < info->layerCount; ++i) {
      const auto* base = info->layers[i];
      if (!base) continue;
      if (base->type == XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB) passthrough_submitted = true;
      if (base->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
        const XrCompositionLayerBaseHeader* result = base;
        switch (base->type) {
          case XR_TYPE_COMPOSITION_LAYER_QUAD: result = overlay<XrCompositionLayerQuad>(session, base); break;
          case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR: result = overlay<XrCompositionLayerCylinderKHR>(session, base); break;
          case XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR: result = overlay<XrCompositionLayerEquirectKHR>(session, base); break;
          case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR: result = overlay<XrCompositionLayerEquirect2KHR>(session, base); break;
          default: continue;
        }
        if (result != base) {
          if (!layers) layers = copy(info->layers, info->layerCount);
          layers[i] = result;
        }
        continue;
      }
      projection_submitted = true;
      const auto* projection = reinterpret_cast<const XrCompositionLayerProjection*>(base);
      if (!projection->views || projection->viewCount > 2) continue;
      XrCompositionLayerProjectionView* views = nullptr;
      for (std::uint32_t j = 0; j < projection->viewCount; ++j) {
        const auto& view = projection->views[j];
        if (view.type != XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW) continue;
        auto image = view.subImage;
        const auto next = attachments(session, view.next);
        PicoViews binding;
        const bool cropped = clip(session, image, &binding);
        if (!cropped && next == view.next) continue;
        if (!views) views = copy(projection->views, projection->viewCount);
        views[j].subImage = image;
        views[j].next = next;
        if (cropped && binding.mutable_stereo_fov && projection->viewCount == 2)
          views[j].fov = xr::clipped_fov(view.fov, view.subImage.imageRect, image.imageRect,
                                        binding.vulkan != flipped(*projection));
      }
      if (!views) continue;
      if (!layers) layers = copy(info->layers, info->layerCount);
      auto* adjusted = copy(projection);
      adjusted->views = views;
      layers[i] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(adjusted);
      VENTURE_QUEST_RECORD_ONCE("shim: clipped a projection rectangle to its swapchain");
    }
    if (!layers) return info;
    frame = *info;
    frame.layers = layers;
    return &frame;
  }
};

}  // namespace

bool is_valid_reference_space(XrSession session, XrSpace space) {
  std::lock_guard lock(space_mutex);
  const auto ref = references.find(space);
  return ref == references.end() || (ref->second.session == session && !ref->second.retired);
}

void frame_forget_session(XrSession session) {
  std::lock_guard lock(space_mutex);
  std::erase_if(references, [&](const auto& entry) {
    if (entry.second.session != session) return false;
    if (entry.second.retired) --entry.second.instance->retired_spaces;
    return true;
  });
}

XRAPI_ATTR XrResult XRAPI_CALL wait_frame(XrSession session, const XrFrameWaitInfo* info, XrFrameState* state) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto result = instance->wait_frame(session, info, state);
#ifdef VENTURE_TEST_XR_FALLBACKS
  VENTURE_QUEST_RECORD_ONCE("Test xrWaitFrame result=" + std::to_string(result));
#endif
  if (XR_SUCCEEDED(result) && state && state->predictedDisplayPeriod > 0) {
    instance->display_period.store(state->predictedDisplayPeriod, std::memory_order_relaxed);
    instance->predicted_time.store(state->predictedDisplayTime, std::memory_order_relaxed);
    if (auto* timing = instance->timing.get()) timing->waited(state->predictedDisplayPeriod);
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_space(XrSpace space) {
  std::unique_lock lock(space_mutex);
  if (auto found = references.find(space); found != references.end()) {
    auto& ref = found->second;
    if (ref.retired) return XR_ERROR_HANDLE_INVALID;
    ref.retired = true;
    ++ref.instance->retired_spaces;
    return XR_SUCCESS;
  }
  lock.unlock();
  // Action and extension spaces go straight to the runtime. The Android
  // loader has one active runtime for the process.
  const auto destroy = current_destroy_space();
  if (!destroy) return XR_ERROR_HANDLE_INVALID;
  const auto result = destroy(space);
  if (XR_SUCCEEDED(result)) anchors::destroyed(space);
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL end_frame(XrSession session, const XrFrameEndInfo* info) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (instance->retired_spaces.load(std::memory_order_relaxed) && info && (!info->layerCount || info->layers))
    collect_spaces(*instance, session, *info);
#ifdef __ANDROID__
  thread_local ProjectionDepth depth;
  const auto* compatible = depth.prepare(info);
  if (compatible != info)
    VENTURE_QUEST_RECORD_ONCE("Forwarding color projection without incomplete depth test");
  info = compatible;
#endif
  FrameCrops crops;
  info = crops.apply(session, info);
#ifdef __ANDROID__
  if (instance->stats && session == instance->timing_session)
    info = instance->stats->append(info, display_rate(*instance));
#endif
  const auto result = instance->end_frame(session, info);
#ifdef VENTURE_TEST_XR_FALLBACKS
  VENTURE_QUEST_RECORD_ONCE("Test xrEndFrame result=" + std::to_string(result));
  if (XR_FAILED(result)) {
    VENTURE_QUEST_RECORD_ONCE("Test xrEndFrame failure=" + std::to_string(result));
  }
#endif
  if (XR_SUCCEEDED(result)) {
    if (crops.projection_submitted) VENTURE_QUEST_RECORD_ONCE("projection frame accepted");
    if (crops.passthrough_submitted) VENTURE_QUEST_RECORD_ONCE("passthrough frame accepted");
    if (auto* timing = instance->timing.get()) timing->ended();
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL locate_views(XrSession session, const XrViewLocateInfo* info, XrViewState* state,
                                            std::uint32_t capacity, std::uint32_t* count, XrView* views) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto result = instance->locate_views(session, info, state, capacity, count, views);
  if (!XR_SUCCEEDED(result) || !instance->parallel_views.load(std::memory_order_acquire) || !info ||
      info->viewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO ||
      capacity < 2 || !count)
    return result;
  float cant_deg = 0.0f;
  if (align_parallel_stereo_views(views, *count, cant_deg) && cant_deg > 0.05f) {
    char msg[128];
    std::snprintf(msg, sizeof msg,
                  "shim: aligned PICO canted stereo views (%.2f deg) to parallel eye cameras", cant_deg);
    VENTURE_QUEST_RECORD_ONCE(std::string(msg));
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL locate_space(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* out) {
  const auto locate = current_locate_space();
  if (!locate) return XR_ERROR_HANDLE_INVALID;
  const auto result = locate(space, base, time, out);
  if (XR_SUCCEEDED(result) && out && (!anchors::locatable(space) || !anchors::locatable(base))) {
    out->locationFlags = 0;
    for (auto* item = static_cast<XrBaseOutStructure*>(out->next); item; item = item->next)
      if (item->type == XR_TYPE_SPACE_VELOCITY) reinterpret_cast<XrSpaceVelocity*>(item)->velocityFlags = 0;
  }
  return result;
}

// xrLocateSpaces (1.1 core) and xrLocateSpacesKHR. Use the native batch
// when available and honor the LOCATABLE component for local anchors.
XRAPI_ATTR XrResult XRAPI_CALL locate_spaces(XrSession session, const XrSpacesLocateInfo* info,
                                             XrSpaceLocations* locations) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!info || !locations || info->type != XR_TYPE_SPACES_LOCATE_INFO || locations->type != XR_TYPE_SPACE_LOCATIONS ||
      info->spaceCount != locations->locationCount || (info->spaceCount && (!info->spaces || !locations->locations)))
    return XR_ERROR_VALIDATION_FAILURE;
  XrSpaceVelocities* velocities = nullptr;
  for (auto* next = static_cast<XrBaseOutStructure*>(locations->next); next; next = next->next)
    if (next->type == XR_TYPE_SPACE_VELOCITIES) velocities = reinterpret_cast<XrSpaceVelocities*>(next);
  if (velocities && (velocities->velocityCount != info->spaceCount || (info->spaceCount && !velocities->velocities)))
    return XR_ERROR_VALIDATION_FAILURE;
  if (instance->locate_many) {
    const auto result = instance->locate_many(session, info, locations);
    // A runtime can expose a dispatch stub for a missing batch operation.
    if (result != XR_ERROR_FUNCTION_UNSUPPORTED) {
      if (XR_SUCCEEDED(result))
        for (std::uint32_t i = 0; i < info->spaceCount; ++i)
          if (!anchors::locatable(info->spaces[i]) || !anchors::locatable(info->baseSpace)) {
            locations->locations[i].locationFlags = 0;
            if (velocities) velocities->velocities[i].velocityFlags = 0;
          }
      return result;
    }
  }
  VENTURE_QUEST_RECORD_ONCE(std::string("shim: xrLocateSpaces answered with one xrLocateSpace per space"));
  for (std::uint32_t i = 0; i < info->spaceCount; ++i) {
    XrSpaceVelocity velocity{XR_TYPE_SPACE_VELOCITY};
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION, velocities ? &velocity : nullptr};
    const auto result = locate_space(info->spaces[i], info->baseSpace, info->time, &location);
    if (XR_FAILED(result)) return result;
    locations->locations[i] = {location.locationFlags, location.pose};
    if (velocities)
      velocities->velocities[i] = {velocity.velocityFlags, velocity.linearVelocity, velocity.angularVelocity};
  }
  return XR_SUCCESS;
}

// LOCAL_FLOOR (1.1 core) on a 1.0 runtime: the runtime's XR_EXT_local_floor
// space where it has one (the same enum value), otherwise its STAGE space,
// which is also floor-level.
XRAPI_ATTR XrResult XRAPI_CALL create_reference_space(XrSession session, const XrReferenceSpaceCreateInfo* info,
                                                      XrSpace* space) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  auto make = [&](const XrReferenceSpaceCreateInfo* adjusted) {
    const auto result = instance->create_reference_space(session, adjusted, space);
    if (XR_SUCCEEDED(result) && space && instance->destroy_space) {
      std::lock_guard lock(space_mutex);
      references[*space] = {instance, session};
    }
    return result;
  };
  // Legacy OVRPlugin creates private raw and floor spaces even without
  // enabling the extension. Match the guest types used by the OpenXR HLE.
  if (info && (int(info->referenceSpaceType) == 1000043000 || int(info->referenceSpaceType) == 1000043001)) {
    auto host = *info;
    host.referenceSpaceType = int(info->referenceSpaceType) == 1000043001 && instance->runtime_local_floor
                                  ? XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR : XR_REFERENCE_SPACE_TYPE_STAGE;
    VENTURE_QUEST_RECORD_ONCE(std::string("shim: mapped legacy raw and floor reference spaces"));
    const auto result = make(&host);
    if (XR_SUCCEEDED(result) && instance->pico_runtime)
      instance->parallel_views.store(true, std::memory_order_release);
    return result;
  }
  if (instance->lowered && info && info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR && !instance->runtime_local_floor) {
    VENTURE_QUEST_RECORD_ONCE(std::string("shim: the LOCAL_FLOOR space is the runtime's STAGE space"));
    auto stage = *info;
    stage.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    return make(&stage);
  }
  return make(info);
}

XRAPI_ATTR XrResult XRAPI_CALL enumerate_reference_spaces(XrSession session, std::uint32_t capacity,
                                                          std::uint32_t* count, XrReferenceSpaceType* spaces) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  std::uint32_t available = 0;
  auto result = instance->enumerate_reference_spaces(session, 0, &available, nullptr);
  if (XR_FAILED(result)) return result;
  std::vector<XrReferenceSpaceType> values(available);
  result = instance->enumerate_reference_spaces(session, available, &available, values.data());
  if (XR_FAILED(result)) return result;
  values.resize(available);
  const bool floor = std::ranges::find(values, XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR) != values.end();
  const bool stage = std::ranges::find(values, XR_REFERENCE_SPACE_TYPE_STAGE) != values.end();
  if (!floor && stage) {
    VENTURE_QUEST_RECORD_ONCE(std::string("shim: LOCAL_FLOOR added to the runtime's reference spaces"));
    values.push_back(XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR);
  }
  return enumerate(capacity, count, spaces, values);
}
}  // namespace venture::quest_layer::detail
