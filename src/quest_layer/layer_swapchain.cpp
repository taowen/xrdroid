// SPDX-License-Identifier: GPL-3.0-or-later
// Swapchain, foveation, passthrough, and view recommendation handlers.
// Split out of src/quest_layer/layer.cpp.
#include "quest_layer/layer_state.h"

#include "common/android/pico_surface.h"
#include "quest_layer/stereo_images.h"

#include <cmath>

namespace venture::quest_layer::detail {
namespace {

// Where the compositor lacks foveation, keep profile state for the game
// and render ordinary full-resolution images. A native sampler update
// extension on the same device can still process its own update types.
struct Profile {
  XrSession session;
};

struct Chain {
  std::shared_ptr<Instance> instance;
  XrSession session;
  std::uint32_t width, height, mip_count;
  PicoViews views;
  bool flip_external = false;
  XrFoveationProfileFB profile = XR_NULL_HANDLE;
#ifdef XR_USE_GRAPHICS_API_VULKAN
  xr::SamplerOpenGLES gles{};
  XrSwapchainStateSamplerVulkanFB vulkan = xr::default_sampler();
  enum class Sampler { untouched, retained, native } sampler = Sampler::untouched;
#endif
};

struct PassthroughLayer {
  std::shared_ptr<Instance> instance;
  XrSession session;
  bool plain = true;
};

std::mutex swapchain_mutex;
std::unordered_map<XrPassthroughLayerFB, PassthroughLayer> passthrough_layers;
std::unordered_map<XrFoveationProfileFB, std::unique_ptr<Profile>> profiles;
std::unordered_map<XrSwapchain, Chain> chains;
// Swapchain dimensions are immutable. A destroyed handle can be reused by
// the runtime, including after a whole session is destroyed implicitly.
std::atomic<std::uint64_t> extent_generation{};

// PICO can present passthrough but reject even a neutral style. Track the
// actual layer: a failed reset after an accepted effect is not a no-op.
bool plain_passthrough(const XrPassthroughStyleFB* style) {
  if (!style || style->type != XR_TYPE_PASSTHROUGH_STYLE_FB ||
      style->textureOpacityFactor != 1 || style->edgeColor.a != 0) return false;
  if (!style->next) return true;
  const auto* next = static_cast<const XrBaseInStructure*>(style->next);
  if (next->next || next->type != XR_TYPE_PASSTHROUGH_BRIGHTNESS_CONTRAST_SATURATION_FB) return false;
  const auto* color = static_cast<const XrPassthroughBrightnessContrastSaturationFB*>(style->next);
  return color->brightness == 0 && color->contrast == 1 && color->saturation == 1;
}

void remember_chain(XrSession session, XrSwapchain handle, const XrSwapchainCreateInfo& info, bool external = false) {
  auto owner = find_session_state(session);
  if (!owner) return;
  const bool flip_external = external && owner->views.vulkan && owner->instance->pico_runtime;
  std::lock_guard lock(swapchain_mutex);
  chains[handle] = {owner->instance, session, info.width, info.height, info.mipCount, owner->views, flip_external};
}

}  // namespace

std::uint64_t chain_extent_generation() {
  return extent_generation.load(std::memory_order_acquire);
}

bool lookup_chain_extent(XrSession session, XrSwapchain swapchain, ChainExtent& out) {
  std::lock_guard lock(swapchain_mutex);
  const auto it = chains.find(swapchain);
  if (it == chains.end() || it->second.session != session) return false;
  out = {it->second.width, it->second.height, it->second.views, it->second.flip_external};
  return true;
}

void swapchain_forget_session(XrSession session) {
  std::lock_guard lock(swapchain_mutex);
  std::erase_if(profiles, [&](const auto& entry) { return entry.second->session == session; });
  std::erase_if(passthrough_layers, [&](const auto& entry) { return entry.second.session == session; });
  if (std::erase_if(chains, [&](const auto& entry) { return entry.second.session == session; }))
    extent_generation.fetch_add(1, std::memory_order_release);
}

XRAPI_ATTR XrResult XRAPI_CALL create_profile(XrSession session, const XrFoveationProfileCreateInfoFB* info,
                                               XrFoveationProfileFB* out) {
  auto owner = find_session_state(session);
  if (!owner) return XR_ERROR_HANDLE_INVALID;
  auto& instance = *owner->instance;
  if (!instance.emulates("XR_FB_foveation")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info || !out || info->type != XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB) return XR_ERROR_VALIDATION_FAILURE;
  *out = XR_NULL_HANDLE;
  if (instance.emulates("XR_FB_foveation_configuration")) {
    unsigned count = 0;
    for (auto* p = static_cast<const XrBaseInStructure*>(info->next); p; p = p->next) {
      if (++count > 64) return XR_ERROR_VALIDATION_FAILURE;
      if (p->type != XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB) continue;
      const auto& level = *reinterpret_cast<const XrFoveationLevelProfileCreateInfoFB*>(p);
      if (level.level < XR_FOVEATION_LEVEL_NONE_FB || level.level > XR_FOVEATION_LEVEL_HIGH_FB ||
          !std::isfinite(level.verticalOffset) || level.dynamic < XR_FOVEATION_DYNAMIC_DISABLED_FB ||
          level.dynamic > XR_FOVEATION_DYNAMIC_LEVEL_ENABLED_FB) return XR_ERROR_VALIDATION_FAILURE;
      break;
    }
  }
  auto profile = std::make_unique<Profile>(session);
  *out = reinterpret_cast<XrFoveationProfileFB>(profile.get());
  {
    std::lock_guard lock(swapchain_mutex);
    profiles.emplace(*out, std::move(profile));
  }
  VENTURE_QUEST_RECORD_ONCE(std::string("shim: using full-resolution images for foveation profiles"));
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_profile(XrFoveationProfileFB profile) {
  std::lock_guard lock(swapchain_mutex);
  if (!profiles.erase(profile)) return XR_ERROR_HANDLE_INVALID;
  for (auto& [_, chain] : chains)
    if (chain.profile == profile) chain.profile = XR_NULL_HANDLE;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_swapchain(XrSwapchain swapchain) {
  std::unique_lock lock(swapchain_mutex);
  auto found = chains.find(swapchain);
  if (found == chains.end()) return XR_ERROR_HANDLE_INVALID;
  auto instance = found->second.instance;
  auto destroy = instance->destroy_chain;
  auto chain = chains.extract(found);
  extent_generation.fetch_add(1, std::memory_order_release);
  lock.unlock();
  const auto result = destroy(swapchain);
  if (XR_FAILED(result)) {
    lock.lock();
    chains.insert(std::move(chain));
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL update_swapchain(XrSwapchain swapchain, const XrSwapchainStateBaseHeaderFB* state) {
  std::unique_lock lock(swapchain_mutex);
  auto found = chains.find(swapchain);
  if (found == chains.end()) return XR_ERROR_HANDLE_INVALID;
  auto& chain = found->second;
  if (!state) return XR_ERROR_VALIDATION_FAILURE;
  if (state->type != XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB ||
      !chain.instance->emulates("XR_FB_foveation")) {
    // OVRPlugin updates its sampler even with only the base extension
    // enabled. Retain the requested settings on a compositor that chooses
    // its own filtering. Forward native sampler updates unmodified.
#ifdef XR_USE_GRAPHICS_API_VULKAN
    if (chain.instance->pico_sampler && chain.views.vulkan &&
        state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB) {
      const auto& sampler = *reinterpret_cast<const XrSwapchainStateSamplerVulkanFB*>(state);
      if (chain.sampler != Chain::Sampler::native && default_vulkan_sampling(sampler, chain.mip_count)) {
        chain.vulkan = sampler;
        chain.sampler = Chain::Sampler::retained;
        VENTURE_QUEST_RECORD_ONCE("shim: kept PICO's default Vulkan sampler");
        return XR_SUCCESS;
      }
      XrSwapchainStateSamplerVulkanFB normalized{};
      const XrSwapchainStateBaseHeaderFB* forwarded_state = state;
      if (unset_oculus_vulkan_sampler(sampler)) {
        normalized = sampler;
        normalized.swizzleRed = VK_COMPONENT_SWIZZLE_R;
        normalized.swizzleGreen = VK_COMPONENT_SWIZZLE_G;
        normalized.swizzleBlue = VK_COMPONENT_SWIZZLE_B;
        normalized.swizzleAlpha = VK_COMPONENT_SWIZZLE_A;
        forwarded_state = reinterpret_cast<const XrSwapchainStateBaseHeaderFB*>(&normalized);
        VENTURE_QUEST_RECORD_ONCE("Restored RGBA for unset Oculus Vulkan sampler");
      }
      auto instance = chain.instance;
      const auto update = instance->update_chain;
      lock.unlock();
      const auto result = update(swapchain, forwarded_state);
      if (XR_SUCCEEDED(result)) {
        lock.lock();
        if (auto it = chains.find(swapchain); it != chains.end()) it->second.sampler = Chain::Sampler::native;
      }
      return result;
    }
    if (!chain.instance->update_chain && !state->next) {
      if (state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_OPENGL_ES_FB) {
        const auto& sampler = *reinterpret_cast<const xr::SamplerOpenGLES*>(state);
        XrSwapchainStateSamplerVulkanFB checked{};
        if (!xr::gles_sampler(sampler, checked)) return XR_ERROR_VALIDATION_FAILURE;
        chain.gles = sampler;
        return XR_SUCCESS;
      }
      if (state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB) {
        const auto& sampler = *reinterpret_cast<const XrSwapchainStateSamplerVulkanFB*>(state);
        if (!xr::valid_sampler(sampler)) return XR_ERROR_VALIDATION_FAILURE;
        chain.vulkan = sampler;
        return XR_SUCCESS;
      }
    }
#endif
    auto instance = chain.instance;
    auto update = instance->update_chain;
    lock.unlock();
    return update ? update(swapchain, state) : XR_ERROR_VALIDATION_FAILURE;
  }
  auto& request = *reinterpret_cast<const XrSwapchainStateFoveationFB*>(state);
  if (request.flags) return XR_ERROR_VALIDATION_FAILURE;
  if (request.profile) {
    auto it = profiles.find(request.profile);
    if (it == profiles.end() || it->second->session != chain.session) return XR_ERROR_HANDLE_INVALID;
  }
  chain.profile = request.profile;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL read_swapchain(XrSwapchain swapchain, XrSwapchainStateBaseHeaderFB* state) {
  std::unique_lock lock(swapchain_mutex);
  auto found = chains.find(swapchain);
  if (found == chains.end()) return XR_ERROR_HANDLE_INVALID;
  auto& chain = found->second;
  if (!state) return XR_ERROR_VALIDATION_FAILURE;
  if (state->type != XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB ||
      !chain.instance->emulates("XR_FB_foveation")) {
#ifdef XR_USE_GRAPHICS_API_VULKAN
    if (!state->next && state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB &&
        chain.sampler == Chain::Sampler::retained) {
      *reinterpret_cast<XrSwapchainStateSamplerVulkanFB*>(state) = chain.vulkan;
      return XR_SUCCESS;
    }
    if (!chain.instance->read_chain && !state->next) {
      if (state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_OPENGL_ES_FB) {
        *reinterpret_cast<xr::SamplerOpenGLES*>(state) = chain.gles;
        return XR_SUCCESS;
      }
      if (state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB) {
        *reinterpret_cast<XrSwapchainStateSamplerVulkanFB*>(state) = chain.vulkan;
        return XR_SUCCESS;
      }
    }
#endif
    auto instance = chain.instance;
    auto read = instance->read_chain;
    lock.unlock();
    return read ? read(swapchain, state) : XR_ERROR_VALIDATION_FAILURE;
  }
  auto& output = *reinterpret_cast<XrSwapchainStateFoveationFB*>(state);
  output.flags = 0;
  output.profile = chain.profile;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL create_passthrough_layer(XrSession session, const XrPassthroughLayerCreateInfoFB* info,
                                                        XrPassthroughLayerFB* out) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->create_passthrough_layer) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = instance->create_passthrough_layer(session, info, out);
  if (XR_SUCCEEDED(result) && out) {
    std::lock_guard lock(swapchain_mutex);
    passthrough_layers[*out] = {instance, session};
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_passthrough_layer(XrPassthroughLayerFB layer) {
  std::unique_lock lock(swapchain_mutex);
  auto entry = passthrough_layers.extract(layer);
  if (!entry) return XR_ERROR_HANDLE_INVALID;
  lock.unlock();
  const auto result = entry.mapped().instance->destroy_passthrough_layer(layer);
  if (XR_FAILED(result)) {
    lock.lock();
    passthrough_layers.insert(std::move(entry));
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL set_passthrough_style(XrPassthroughLayerFB layer, const XrPassthroughStyleFB* style) {
  std::unique_lock lock(swapchain_mutex);
  const auto found = passthrough_layers.find(layer);
  if (found == passthrough_layers.end()) return XR_ERROR_HANDLE_INVALID;
  const auto previous = found->second;
  lock.unlock();
  const auto result = previous.instance->set_style(layer, style);
  if (XR_FAILED(result) && result != XR_ERROR_FEATURE_UNSUPPORTED) return result;
  const bool plain = plain_passthrough(style);
  if (XR_SUCCEEDED(result) && plain != previous.plain) {
    lock.lock();
    if (auto it = passthrough_layers.find(layer); it != passthrough_layers.end()) it->second.plain = plain;
  }
  if (result == XR_ERROR_FEATURE_UNSUPPORTED && plain && previous.plain) {
    VENTURE_QUEST_RECORD_ONCE("shim: kept PICO's default passthrough style");
    return XR_SUCCESS;
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL create_swapchain(XrSession session, const XrSwapchainCreateInfo* info, XrSwapchain* out) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto create = resolve<PFN_xrCreateSwapchain>(instance->next, instance->handle, "xrCreateSwapchain");
  if (!create) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info) return XR_ERROR_VALIDATION_FAILURE;
  auto plain = *info;
  // OVRPlugin can prepend this hint even when XR_FB_foveation was never
  // enabled. Preserve the remaining chain and request normal eye images.
  if (!instance->runtime_foveation && info->next) {
    const auto* first = static_cast<const XrBaseInStructure*>(info->next);
    if (first->type == XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB) {
      plain.next = first->next;
      VENTURE_QUEST_RECORD_ONCE(std::string("shim: ignoring disabled foveation hint on swapchain"));
    }
  }
  if (supply_auxiliary_extent(plain, instance->runtime_space_warp,
                              instance->stereo_target_created.load(std::memory_order_relaxed)))
    VENTURE_QUEST_RECORD_ONCE(std::string("shim: supplied storage for an unused stereo attachment"));
  const auto result = create(session, &plain, out);
  if (XR_SUCCEEDED(result) && info->width && info->height && info->arraySize == 2 && info->faceCount == 1 &&
      (info->usageFlags & XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT))
    instance->stereo_target_created.store(true, std::memory_order_relaxed);
  if (XR_SUCCEEDED(result) && instance->destroy_chain && out) remember_chain(session, *out, plain);
#ifdef VENTURE_TEST_XR_FALLBACKS
  records::write("Test xrCreateSwapchain size=" + std::to_string(plain.width) + "x" + std::to_string(plain.height) +
                 " layers=" + std::to_string(plain.arraySize) + " format=" + std::to_string(plain.format) +
                 " result=" + std::to_string(result));
#endif
  return result;
}

// Android video surfaces are swapchains too. They have their own creation
// command, but share xrDestroySwapchain with the projection targets.
XRAPI_ATTR XrResult XRAPI_CALL create_surface(XrSession session, const XrSwapchainCreateInfo* info,
                                             XrSwapchain* out, SurfaceHandle* surface) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->create_surface) return XR_ERROR_FUNCTION_UNSUPPORTED;
  // The Spatial SDK requests Meta's queue hints on top of the KHR Surface.
  // PICO owns the BufferQueue and chooses its pacing. Remove only the hint
  // we answer. Preserve the rest of the chain and the native result.
  XrSwapchainCreateInfo copy{};
  if (instance->emulates(pico_surface::extension) && info && info->next &&
      static_cast<const XrBaseInStructure*>(info->next)->type == XR_TYPE_ANDROID_SURFACE_SWAPCHAIN_CREATE_INFO_FB) {
    const auto& hints = *static_cast<const SurfaceHints*>(info->next);
    if (hints.createFlags & ~queue_flags) return XR_ERROR_VALIDATION_FAILURE;
    copy = *info;
    copy.next = hints.next;
    info = &copy;
    VENTURE_QUEST_RECORD_ONCE("shim: using PICO's Android Surface queue");
  }
  const auto result = instance->create_surface(session, info, out, surface);
  if (XR_SUCCEEDED(result) && info && out && instance->destroy_chain) remember_chain(session, *out, *info, true);
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL enumerate_views(XrInstance handle, XrSystemId system, XrViewConfigurationType type,
                                              uint32_t capacity, uint32_t* count, XrViewConfigurationView* views) {
  auto instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  auto next = resolve<PFN_xrEnumerateViewConfigurationViews>(instance->next, handle, "xrEnumerateViewConfigurationViews");
  if (!next) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = next(handle, system, type, capacity, count, views);
  if (XR_SUCCEEDED(result) && views && count && capacity >= *count &&
      (type == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO || type == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_MONO)) {
    for (uint32_t i = 0; i < *count; ++i) {
      const auto size = xr::override_view_size(instance->display, views[i]);
      views[i].recommendedImageRectWidth = size.width;
      views[i].recommendedImageRectHeight = size.height;
    }
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL recommended_resolution(XrSession session,
    const XrRecommendedLayerResolutionGetInfoMETA* info, XrRecommendedLayerResolutionMETA* out) {
  auto owner = find_session_state(session);
  if (!owner) return XR_ERROR_HANDLE_INVALID;
  const auto& instance = *owner->instance;
  if (!instance.emulates("XR_META_recommended_layer_resolution")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info || info->type != XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_GET_INFO_META ||
      !out || out->type != XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META || !info->layer)
    return XR_ERROR_VALIDATION_FAILURE;
  if (info->predictedDisplayTime <= 0 ||
      info->predictedDisplayTime < instance.predicted_time.load(std::memory_order_relaxed))
    return XR_ERROR_TIME_INVALID;
  const auto* layer = info->layer;
  xr::LayerResolution query;
  const auto result = query.inspect(layer);
  if (XR_FAILED(result)) return result;
  if (query.count) {
    if (!layer->space || !is_valid_reference_space(session, layer->space)) return XR_ERROR_HANDLE_INVALID;
  }
  {
    std::lock_guard lock(swapchain_mutex);
    for (auto image : query.swapchains()) {
      if (!image) { query.unbounded = true; continue; }
      const auto chain = chains.find(image);
      if (chain == chains.end() || chain->second.session != session) return XR_ERROR_HANDLE_INVALID;
      query.constrain(chain->second.width, chain->second.height);
    }
  }
  query.recommend(instance.budget, out);
  VENTURE_QUEST_RECORD_ONCE("shim: queried recommended layer resolution");
  return XR_SUCCESS;
}
}  // namespace venture::quest_layer::detail
