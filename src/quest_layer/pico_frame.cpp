// SPDX-License-Identifier: GPL-3.0-or-later
// PICO Space Pro swapchains, Vulkan sampler normalization, Android surface queues,
// passthrough style fallback, reference spaces, canted stereo alignment, crop
// clipping, incomplete depth-test stripping, and recommended layer resolution.
#include "quest_layer/pico_layer.h"

#include "common/android/pico_surface.h"
#ifdef VENTURE_DEBUG_INPUT
#include "quest_layer/debug_input.h"
#endif
#include "quest_layer/projection_depth.h"
#include "runtime/xr/subimage_rect.h"

#include <array>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <ctime>
#include <memory_resource>

namespace venture::quest_layer {
namespace {

struct Reference {
  std::shared_ptr<Instance> instance;
  XrSession session;
  bool retired = false;
  XrReferenceSpaceType space_type = XR_REFERENCE_SPACE_TYPE_LOCAL;
  XrPosef video_pose{{0, 0, 0, 1}, {}};
};

struct Chain {
  std::shared_ptr<Instance> instance;
  XrSession session;
  std::uint32_t width = 0, height = 0, mip_count = 1;
  PicoViews views;
  bool external = false;
  bool flip_external = false;
  enum class SamplerState { untouched, retained, native };
  xr::SamplerOpenGLES gles{};
  SamplerState gles_sampler = SamplerState::untouched;
#ifdef XR_USE_GRAPHICS_API_VULKAN
  XrSwapchainStateSamplerVulkanFB vulkan = xr::default_sampler();
  SamplerState sampler = SamplerState::untouched;
#endif
};

struct PassthroughLayer {
  std::shared_ptr<Instance> instance;
  XrSession session;
  bool plain = true;
};

std::mutex space_mutex;
std::unordered_map<XrSpace, Reference> references;

std::mutex swapchain_mutex;
std::unordered_map<XrSwapchain, Chain> chains;
std::unordered_map<XrPassthroughLayerFB, PassthroughLayer> passthrough_layers;
std::atomic<std::uint64_t> extent_generation{0};

bool supply_auxiliary_extent(XrSwapchainCreateInfo& info, bool space_warp, bool has_stereo_target) {
  constexpr auto attachments =
      XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  const auto usage = info.usageFlags & attachments;
  if (space_warp || !has_stereo_target || info.type != XR_TYPE_SWAPCHAIN_CREATE_INFO || info.next ||
      info.createFlags || info.width || info.height || info.arraySize != 2 || info.faceCount != 1 ||
      info.mipCount != 1 || info.sampleCount != 1 || !(info.usageFlags & XR_SWAPCHAIN_USAGE_SAMPLED_BIT) ||
      !usage || usage == attachments)
    return false;
  info.width = info.height = 1;
  return true;
}

bool plain_passthrough(const XrPassthroughStyleFB* style) {
  if (!style || style->type != XR_TYPE_PASSTHROUGH_STYLE_FB ||
      style->textureOpacityFactor != 1 || style->edgeColor.a != 0)
    return false;
  if (!style->next) return true;
  const auto* next = static_cast<const XrBaseInStructure*>(style->next);
  if (next->next || next->type != XR_TYPE_PASSTHROUGH_BRIGHTNESS_CONTRAST_SATURATION_FB) return false;
  const auto* color = static_cast<const XrPassthroughBrightnessContrastSaturationFB*>(style->next);
  return color->brightness == 0 && color->contrast == 1 && color->saturation == 1;
}

void remember_chain(XrSession session, XrSwapchain handle, const XrSwapchainCreateInfo& info, bool external = false) {
  auto owner = find_session_state(session);
  if (!owner) return;
  const bool flip_external = external && owner->views.vulkan;
  std::lock_guard lock(swapchain_mutex);
  chains[handle] = {owner->instance, session, info.width, info.height, info.mipCount, owner->views, external, flip_external};
}

void collect_spaces(Instance& instance, XrSession session, const XrFrameEndInfo& info) {
  std::vector<XrSpace> finished;
  {
    std::lock_guard lock(space_mutex);
    std::erase_if(references, [&](const auto& entry) {
      const auto& [space, ref] = entry;
      if (!ref.retired || ref.session != session) return false;
      for (std::uint32_t i = 0; i < info.layerCount; ++i) {
        if (info.layers[i] && info.layers[i]->space == space) {
          PICO_LOG_ONCE("shim: retained the previous tracking origin for a pending frame");
          return false;
        }
      }
      finished.push_back(space);
      --instance.retired_spaces;
      return true;
    });
  }
  for (XrSpace s : finished) instance.destroy_space(s);
}

class FrameCrops {
  std::byte buffer[1536];
  std::pmr::monotonic_buffer_resource scratch{buffer, sizeof(buffer)};
  XrFrameEndInfo frame{};

  template <typename T>
  T* copy(const T* source, std::size_t count = 1) {
    auto* target = static_cast<T*>(scratch.allocate(count * sizeof(T), alignof(T)));
    std::memcpy(target, source, count * sizeof(T));
    return target;
  }

  static bool clip(XrSession session, XrSwapchainSubImage& image, PicoViews* views = nullptr,
                   bool* flip_external = nullptr, bool* external = nullptr) {
    if (!image.swapchain) return false;
    struct Extent {
      XrSwapchain handle;
      std::uint32_t width, height;
      PicoViews views;
      bool flip_external;
      bool external;
    };
    struct Cache {
      XrSession session;
      std::uint64_t generation;
      std::array<Extent, 8> entries;
      std::size_t next;
    };
    static thread_local Cache cache{};
    const auto gen = extent_generation.load(std::memory_order_acquire);
    if (gen != cache.generation || cache.session != session) cache = {session, gen, {}, 0};
    auto found = std::ranges::find(cache.entries, image.swapchain, &Extent::handle);
    if (found == cache.entries.end()) {
      std::lock_guard lock(swapchain_mutex);
      const auto it = chains.find(image.swapchain);
      if (it == chains.end() || it->second.session != session) return false;
      found = cache.entries.begin() + cache.next;
      *found = {image.swapchain, it->second.width, it->second.height, it->second.views,
                it->second.flip_external, it->second.external};
      cache.next = (cache.next + 1) % cache.entries.size();
    }
    if (flip_external) *flip_external = found->flip_external;
    if (external) *external = found->external;
    const auto rect = xr::clipped_subimage(image.imageRect, found->width, found->height);
    if (!rect) return false;
    if (views) *views = found->views;
    image.imageRect = *rect;
    return true;
  }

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

  template <class T>
  const XrCompositionLayerBaseHeader* overlay(XrSession session, const XrCompositionLayerBaseHeader* base) {
    const auto* layer = reinterpret_cast<const T*>(base);
    auto image = layer->subImage;
    bool flip_external = false;
    bool external = false;
    const bool cropped = clip(session, image, nullptr, &flip_external, &external);
    // Photon can send NaNs while switching from its flat preview to VR180.
    // Keep the orientation across swapchain replacement, scoped to the same
    // reference space. A single malformed overlay makes PICO reject both eyes.
    const auto& q = layer->pose.orientation;
    const auto& p = layer->pose.position;
    const float norm = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
    const bool bad_rotation = !std::isfinite(norm) || norm < 1e-8f;
    const bool bad_position = !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z);
    XrPosef previous{{0, 0, 0, 1}, {}};
    if (external || bad_rotation || bad_position) {
      std::lock_guard lock(space_mutex);
      auto it = references.find(layer->space);
      if (it != references.end() && it->second.session == session) {
        previous = it->second.video_pose;
        if (external && !bad_position && std::abs(norm - 1.f) < 0.001f)
          it->second.video_pose = layer->pose;
      }
    }
    const auto* layout = flip_external && (base->type == XR_TYPE_COMPOSITION_LAYER_QUAD ||
                                           base->type == XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR)
                             ? static_cast<const XrCompositionLayerImageLayoutFB*>(layer->next)
                             : nullptr;
    const bool flip = layout && layout->type == XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB;
    if (!cropped && !flip && !bad_rotation && !bad_position) return base;
    auto* result = copy(layer);
    if (bad_rotation) result->pose.orientation = previous.orientation;
    if (bad_position)
      result->pose.position = base->type == XR_TYPE_COMPOSITION_LAYER_QUAD ? previous.position : XrVector3f{};
    if (bad_rotation || bad_position)
      PICO_LOG_ONCE("shim: repaired invalid overlay pose type=" + std::to_string(base->type) +
                    " rotation=" + std::to_string(bad_rotation) + " position=" + std::to_string(bad_position));
    if (cropped) {
      result->subImage = image;
      PICO_LOG_ONCE("shim: clipped an overlay rectangle to its swapchain");
    }
    if (flip) {
      auto* converted = copy(layout);
      converted->flags ^= XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB;
      result->next = converted;
      PICO_LOG_ONCE("Adjusted PICO Vulkan Surface image origin");
    }
    return reinterpret_cast<const XrCompositionLayerBaseHeader*>(result);
  }

  static bool is_external_quad(XrSession session, const XrCompositionLayerBaseHeader* base) {
    if (!base || base->type != XR_TYPE_COMPOSITION_LAYER_QUAD) return false;
    const auto* q = reinterpret_cast<const XrCompositionLayerQuad*>(base);
    if (!q->subImage.swapchain) return false;
    std::lock_guard lock(swapchain_mutex);
    const auto it = chains.find(q->subImage.swapchain);
    return it != chains.end() && it->second.session == session && it->second.external;
  }

  static bool flipped(const XrCompositionLayerProjection& projection) {
    for (auto* item = static_cast<const XrBaseInStructure*>(projection.next); item; item = item->next)
      if (item->type == XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB)
        return reinterpret_cast<const XrCompositionLayerImageLayoutFB*>(item)->flags &
               XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB;
    return false;
  }

  // CALIVERSE asks the compositor to exclude its video from capture with
  // XR_COMPOSITION_LAYER_SECURE_CONTENT_EXCLUDE_LAYER_BIT_FB. PICO responds by
  // marking the display protected (persist.pxr.contentprotect.status=1) and
  // restoring it after the session. This is the guest's own OpenXR request,
  // not XRdroid's FLAG_SECURE, so drop it before forwarding any layer.
  const void* without_secure_content(const void* head) {
    const auto* node = static_cast<const XrBaseInStructure*>(head);
    if (!node) return nullptr;
    if (node->type == XR_TYPE_COMPOSITION_LAYER_SECURE_CONTENT_FB)
      return without_secure_content(node->next);
    const void* next = without_secure_content(node->next);
    if (next == node->next) return head;
    switch (node->type) {
      case XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB: {
        auto* copy_node = copy(reinterpret_cast<const XrCompositionLayerImageLayoutFB*>(node));
        copy_node->next = const_cast<void*>(next);
        return copy_node;
      }
      case XR_TYPE_COMPOSITION_LAYER_ALPHA_BLEND_FB: {
        auto* copy_node = copy(reinterpret_cast<const XrCompositionLayerAlphaBlendFB*>(node));
        copy_node->next = const_cast<void*>(next);
        return copy_node;
      }
      case XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR: {
        auto* copy_node = copy(reinterpret_cast<const XrCompositionLayerColorScaleBiasKHR*>(node));
        copy_node->next = const_cast<void*>(next);
        return copy_node;
      }
      case XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB: {
        auto* copy_node = copy(reinterpret_cast<const XrCompositionLayerSettingsFB*>(node));
        copy_node->next = const_cast<void*>(next);
        return copy_node;
      }
      default:
        return head;
    }
  }

  template <class T>
  const XrCompositionLayerBaseHeader* ignore_secure_content(const T* layer) {
    const void* next = without_secure_content(layer->next);
    if (next == layer->next) return reinterpret_cast<const XrCompositionLayerBaseHeader*>(layer);
    auto* result = copy(layer);
    result->next = const_cast<void*>(next);
    return reinterpret_cast<const XrCompositionLayerBaseHeader*>(result);
  }

  const XrCompositionLayerBaseHeader* ignore_secure_content(const XrCompositionLayerBaseHeader* base) {
    switch (base->type) {
      case XR_TYPE_COMPOSITION_LAYER_PROJECTION:
        return ignore_secure_content(reinterpret_cast<const XrCompositionLayerProjection*>(base));
      case XR_TYPE_COMPOSITION_LAYER_QUAD:
        return ignore_secure_content(reinterpret_cast<const XrCompositionLayerQuad*>(base));
      case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR:
        return ignore_secure_content(reinterpret_cast<const XrCompositionLayerCylinderKHR*>(base));
      case XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR:
        return ignore_secure_content(reinterpret_cast<const XrCompositionLayerEquirectKHR*>(base));
      case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR:
        return ignore_secure_content(reinterpret_cast<const XrCompositionLayerEquirect2KHR*>(base));
      default:
        return base;
    }
  }

 public:
  bool projection_submitted = false;
  bool passthrough_submitted = false;
  bool distinct_stereo = false;
  std::uint64_t promoted_quad_mask = 0;

  const XrFrameEndInfo* apply(XrSession session, const XrFrameEndInfo* info) {
    if (!info || !info->layers || info->type != XR_TYPE_FRAME_END_INFO) return info;
#ifdef VENTURE_DEBUG_INPUT
    // Omit whole layers before calculating indices. Never edit the guest's secure flags.
    if (debug_input::enabled && debug_input::Clock::now().time_since_epoch().count() < debug_input::ui_only_until) {
      frame = *info;
      auto** visible = copy(info->layers, info->layerCount);
      frame.layers = visible;
      frame.layerCount = 0;
      for (std::uint32_t i = 0; i < info->layerCount; ++i) {
        const auto* base = info->layers[i];
        auto* ext = base ? static_cast<const XrBaseInStructure*>(base->next) : nullptr;
        for (unsigned depth = 0; ext && depth < 32; ++depth, ext = ext->next)
          if (ext->type == XR_TYPE_COMPOSITION_LAYER_SECURE_CONTENT_FB) break;
        if (!ext) visible[frame.layerCount++] = base;
      }
      info = &frame;
    }
#endif
    const XrCompositionLayerBaseHeader** sanitized = nullptr;
    for (std::uint32_t i = 0; i < info->layerCount; ++i) {
      const auto* base = info->layers[i];
      if (!base) continue;
      const auto* replaced = ignore_secure_content(base);
      if (replaced == base) continue;
      if (!sanitized) sanitized = copy(info->layers, info->layerCount);
      sanitized[i] = replaced;
    }
    if (sanitized) {
      frame = *info;
      frame.layers = sanitized;
      info = &frame;
      PICO_LOG_ONCE("shim: ignored guest OpenXR secure-content layer request");
    }
    const XrCompositionLayerBaseHeader** layers = nullptr;
    for (std::uint32_t i = 0; i < info->layerCount; ++i) {
      const auto* base = info->layers[i];
      if (!base) continue;
      if (base->type == XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB) {
        passthrough_submitted = true;
        continue;
      }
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
      if (projection->viewCount == 2) {
        const auto& a = projection->views[0].subImage;
        const auto& b = projection->views[1].subImage;
        if (a.swapchain != b.swapchain || a.imageArrayIndex != b.imageArrayIndex ||
            a.imageRect.offset.x != b.imageRect.offset.x || a.imageRect.offset.y != b.imageRect.offset.y)
          distinct_stereo = true;
      }
      XrCompositionLayerProjectionView* views = nullptr;
      bool any_clipped = false;
#ifdef VENTURE_DEBUG_INPUT
      const bool dbg_unrot = debug_input::has_view_offset();
      const XrQuaternionf dbg_qinv = dbg_unrot ? debug_input::quat_conj(debug_input::view_offset_quat())
                                               : XrQuaternionf{0.0f, 0.0f, 0.0f, 1.0f};
#endif
      for (std::uint32_t j = 0; j < projection->viewCount; ++j) {
        const auto& view = projection->views[j];
        if (view.type != XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW) continue;
        auto image = view.subImage;
        const auto next = attachments(session, view.next);
        PicoViews binding{};
        const bool cropped = clip(session, image, &binding);
#ifdef VENTURE_DEBUG_INPUT
        if (!cropped && next == view.next && !dbg_unrot) continue;
#else
        if (!cropped && next == view.next) continue;
#endif
        if (!views) views = copy(projection->views, projection->viewCount);
        views[j].subImage = image;
        views[j].next = next;
#ifdef VENTURE_DEBUG_INPUT
        if (dbg_unrot)
          views[j].pose.orientation = debug_input::quat_mul(views[j].pose.orientation, dbg_qinv);
#endif
        if (cropped) {
          any_clipped = true;
          if (binding.mutable_stereo_fov && projection->viewCount == 2)
            views[j].fov = xr::clipped_fov(view.fov, view.subImage.imageRect, image.imageRect,
                                           binding.vulkan != flipped(*projection));
        }
      }
      if (!views) continue;
      if (!layers) layers = copy(info->layers, info->layerCount);
      auto* adjusted = copy(projection);
      adjusted->views = views;
      layers[i] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(adjusted);
      if (any_clipped)
        PICO_LOG_ONCE("shim: clipped a projection rectangle to its swapchain");
    }
    // PICO's compositor treats PROJECTION layers as opaque over preceding QUAD
    // underlays in non-passthrough VR frames (e.g. YouTube VR Home / Player HUD)
    // even when XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT is set.
    // When a passthrough layer is active (e.g. Photon MR/VR180 flat preview),
    // PICO already alpha-blends PROJECTION over preceding QUAD underlays;
    // promoting the video underlay above PROJECTION would cover UI rendered
    // over the video (such as Photon's Enter Immersive button).
    if (info->layerCount >= 2 && !passthrough_submitted) {
      const XrCompositionLayerBaseHeader* const* src = layers ? layers : info->layers;
      std::uint32_t proj_idx = info->layerCount;
      bool has_underlay_quad = false;
      for (std::uint32_t i = 0; i < info->layerCount; ++i) {
        const auto* b = src[i];
        if (!b) continue;
        if (b->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION &&
            (b->layerFlags & XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT)) {
          proj_idx = i;
          break;
        }
        if (is_external_quad(session, b)) has_underlay_quad = true;
      }
      if (has_underlay_quad && proj_idx < info->layerCount) {
        auto* reordered = copy(src, info->layerCount);
        std::uint32_t out = 0;
        for (std::uint32_t i = 0; i <= proj_idx; ++i) {
          if (!is_external_quad(session, src[i])) reordered[out++] = src[i];
        }
        for (std::uint32_t i = 0; i < proj_idx; ++i) {
          if (is_external_quad(session, src[i])) {
            if (out < 64) promoted_quad_mask |= (std::uint64_t{1} << out);
            reordered[out++] = src[i];
          }
        }
        for (std::uint32_t i = proj_idx + 1; i < info->layerCount; ++i) {
          reordered[out++] = src[i];
        }
        layers = reordered;
        PICO_LOG_ONCE("shim: promoted external AndroidSurface underlay quad above projection");
      }
    }
    if (!layers) return info;
    frame = *info;
    frame.layers = layers;
    return &frame;
  }
};

#ifdef VENTURE_DEBUG_INPUT
void dump_layers(XrSession session, const XrFrameEndInfo* info) {
  const std::uint32_t count = info && info->layers ? info->layerCount : 0;
  pico_log::write("DEBUG layers count=" + std::to_string(count));
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto* base = info->layers[i];
    if (!base) {
      pico_log::write("DEBUG layer " + std::to_string(i) + " null");
      continue;
    }
    const char* kind = "OTHER";
    switch (base->type) {
      case XR_TYPE_COMPOSITION_LAYER_PROJECTION: kind = "PROJECTION"; break;
      case XR_TYPE_COMPOSITION_LAYER_QUAD: kind = "QUAD"; break;
      case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR: kind = "CYLINDER"; break;
      case XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR: kind = "EQUIRECT"; break;
      case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR: kind = "EQUIRECT2"; break;
      case XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB: kind = "PASSTHROUGH"; break;
      default: break;
    }
    char buf[320];
    if (base->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
      const auto* q = reinterpret_cast<const XrCompositionLayerQuad*>(base);
      bool external = false;
      std::uint32_t w = 0, h = 0;
      {
        std::lock_guard lock(swapchain_mutex);
        const auto it = chains.find(q->subImage.swapchain);
        if (it != chains.end() && it->second.session == session) {
          external = it->second.external;
          w = it->second.width;
          h = it->second.height;
        }
      }
      int space_type = -1;
      {
        std::lock_guard lock(space_mutex);
        const auto it = references.find(q->space);
        if (it != references.end()) space_type = static_cast<int>(it->second.space_type);
      }
      std::string next_info = "[";
      std::string bias_info;
      bool first = true;
      for (const auto* n = static_cast<const XrBaseInStructure*>(q->next); n; n = n->next) {
        if (!first) next_info += ",";
        first = false;
        next_info += std::to_string(static_cast<int>(n->type));
        if (n->type == XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR) {
          const auto* cb = reinterpret_cast<const XrCompositionLayerColorScaleBiasKHR*>(n);
          char bb[96];
          std::snprintf(bb, sizeof(bb), " rgba=(%.3f,%.3f,%.3f,%.3f)",
                        cb->colorScale.r, cb->colorScale.g, cb->colorScale.b, cb->colorScale.a);
          bias_info += bb;
        }
      }
      next_info += "]";
      const auto& rc = q->subImage.imageRect;
      const auto& p = q->pose.position;
      const auto& o = q->pose.orientation;
      std::snprintf(buf, sizeof(buf),
                    "DEBUG layer %u %s flags=0x%llx external=%d chain=%ux%u space=%d eye=%d "
                    "rect=%d,%d,%dx%d size=%.3fx%.3f pos=(%.3f,%.3f,%.3f) rot=(%.3f,%.3f,%.3f,%.3f) "
                    "next=%s%s",
                    i, kind, static_cast<unsigned long long>(base->layerFlags), external ? 1 : 0, w, h,
                    space_type, static_cast<int>(q->eyeVisibility),
                    rc.offset.x, rc.offset.y, rc.extent.width, rc.extent.height,
                    q->size.width, q->size.height, p.x, p.y, p.z, o.x, o.y, o.z, o.w,
                    next_info.c_str(), bias_info.c_str());
    } else {
      std::snprintf(buf, sizeof(buf), "DEBUG layer %u %s type=%d flags=0x%llx",
                    i, kind, static_cast<int>(base->type), static_cast<unsigned long long>(base->layerFlags));
    }
    pico_log::write(buf);
  }
}
#endif

}  // namespace

void frame_forget_session(XrSession session) {
  {
    std::lock_guard lock(space_mutex);
    std::erase_if(references, [&](const auto& entry) {
      if (entry.second.session != session) return false;
      if (entry.second.retired) --entry.second.instance->retired_spaces;
      return true;
    });
  }
  {
    std::lock_guard lock(swapchain_mutex);
    std::erase_if(passthrough_layers, [&](const auto& entry) { return entry.second.session == session; });
    if (std::erase_if(chains, [&](const auto& entry) { return entry.second.session == session; }))
      extent_generation.fetch_add(1, std::memory_order_release);
  }
}

XRAPI_ATTR XrResult XRAPI_CALL wait_frame(XrSession session, const XrFrameWaitInfo* info, XrFrameState* state) {
  auto owner = find_session_state(session);
  if (!owner) return XR_ERROR_HANDLE_INVALID;
  const auto result = owner->instance->wait_frame(session, info, state);
  if (XR_SUCCEEDED(result) && state && state->predictedDisplayPeriod > 0) {
    owner->instance->predicted_time.store(state->predictedDisplayTime, std::memory_order_relaxed);
    owner->stats.waited(state->predictedDisplayPeriod);
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL end_frame(XrSession session, const XrFrameEndInfo* info) {
  auto owner = find_session_state(session);
  if (!owner) return XR_ERROR_HANDLE_INVALID;
  auto& instance = *owner->instance;
  if (instance.retired_spaces.load(std::memory_order_relaxed) && info && (!info->layerCount || info->layers))
    collect_spaces(instance, session, *info);
  FrameCrops crops;
  const auto* cropped = crops.apply(session, info);
  thread_local ProjectionDepth depth;
  const auto* adjusted = depth.prepare(cropped, crops.promoted_quad_mask);
  if (adjusted != cropped)
    PICO_LOG_ONCE("Forwarding composition layer without incomplete depth test");
#ifdef VENTURE_DEBUG_INPUT
  if (debug_input::consume_layer_dump()) dump_layers(session, adjusted);
#endif
  const auto result = instance.end_frame(session, adjusted);
  if (XR_SUCCEEDED(result)) {
    if (crops.projection_submitted) PICO_LOG_ONCE("projection frame accepted");
    if (crops.passthrough_submitted) PICO_LOG_ONCE("passthrough frame accepted");
    if (crops.distinct_stereo) PICO_LOG_ONCE("stereo projection accepted: distinct left and right subimages");
    owner->stats.ended();
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL locate_views(XrSession session, const XrViewLocateInfo* info, XrViewState* state,
                                            std::uint32_t capacity, std::uint32_t* count, XrView* views) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto result = instance->locate_views(session, info, state, capacity, count, views);
  if (!XR_SUCCEEDED(result) || !info ||
      info->viewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO || capacity < 2 || !count || !views)
    return result;
  if (state && !(state->viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT))
    return result;
  float cant_deg = 0.0f;
  if (align_parallel_stereo_views(views, *count, cant_deg) && cant_deg > 0.05f) {
    char msg[128];
    std::snprintf(msg, sizeof(msg),
                  "shim: aligned PICO canted stereo views (%.2f deg) to parallel eye cameras", cant_deg);
    PICO_LOG_ONCE(std::string(msg));
  }
#ifdef VENTURE_DEBUG_INPUT
  if (debug_input::has_view_offset()) {
    const XrQuaternionf qoff = debug_input::view_offset_quat();
    for (std::uint32_t i = 0; i < *count; ++i)
      views[i].pose.orientation = debug_input::quat_mul(views[i].pose.orientation, qoff);
  }
#endif
  return result;
}

static XrTime reference_time(Instance& instance) {
  using ConvertTimespecFn = XrResult(XRAPI_PTR*)(XrInstance, const struct timespec*, XrTime*);
  XrTime now = instance.predicted_time.load(std::memory_order_relaxed);
  if (now <= 0) {
    if (const auto convert = resolve<ConvertTimespecFn>(instance.next, instance.handle,
                                                        "xrConvertTimespecTimeToTimeKHR")) {
      timespec ts{};
      if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        XrTime converted = 0;
        if (XR_SUCCEEDED(convert(instance.handle, &ts, &converted)) && converted > 0)
          now = converted;
      }
    }
  }
  return now;
}

// PICO can retain a LOCAL origin far from the launch pose. Use one level
// origin per session so the scene and input stay aligned as the user moves.
static XrPosef launch_origin(Instance& instance, XrSession session,
                             XrReferenceSpaceType type = XR_REFERENCE_SPACE_TYPE_LOCAL) {
  XrPosef origin{{0, 0, 0, 1}, {}};
  const auto now = reference_time(instance);
  if (!now || !instance.locate_space || !instance.destroy_space) return origin;
  XrSpace local{}, view{};
  XrReferenceSpaceCreateInfo ref{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, type, origin};
  if (XR_FAILED(instance.create_reference_space(session, &ref, &local))) return origin;
  ref.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
  if (XR_SUCCEEDED(instance.create_reference_space(session, &ref, &view))) {
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    constexpr auto valid = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    if (XR_SUCCEEDED(instance.locate_space(view, local, now, &loc)) && (loc.locationFlags & valid) == valid) {
      const auto& q = loc.pose.orientation;
      const float yaw = std::atan2(2 * (q.x*q.z + q.w*q.y), 1 - 2 * (q.x*q.x + q.y*q.y));
      origin.orientation = {0, std::sin(yaw/2), 0, std::cos(yaw/2)};
      origin.position = loc.pose.position;
      pico_log::write(std::string(type == XR_REFERENCE_SPACE_TYPE_STAGE ? "STAGE launch yaw " : "LOCAL launch yaw ") +
                      std::to_string(yaw));
    }
    instance.destroy_space(view);
  }
  instance.destroy_space(local);
  return origin;
}

// A runtime can refuse LOCAL_FLOOR even though the layer mapped Quest's legacy
// floor space (XR_OCULUS_common_reference_spaces 1000043001) to it, e.g. when
// XR_EXT_local_floor is unavailable or the host refuses it. OVRPlugin then
// keeps a null app space and every xrEndFrame fails validation with
// "layers[0]->space must not be XR_NULL_HANDLE". Emulate the floor space like
// the standalone runtime does: LOCAL lowered to the measured STAGE floor
// height, or STAGE itself when the floor height cannot be measured yet.
XrReferenceSpaceCreateInfo emulated_floor_space(Instance& instance, XrSession session,
                                                XrReferenceSpaceCreateInfo native, const XrPosef& requested) {
  const auto now = reference_time(instance);
  XrSpace local = XR_NULL_HANDLE;
  XrSpace stage = XR_NULL_HANDLE;
  const auto probe = [&](XrReferenceSpaceType type, XrSpace& out) {
    if (!instance.create_reference_space) return false;
    XrReferenceSpaceCreateInfo identity{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, type, {{0, 0, 0, 1}, {0, 0, 0}}};
    return XR_SUCCEEDED(instance.create_reference_space(session, &identity, &out)) && out != XR_NULL_HANDLE;
  };
  bool lowered = now > 0 && instance.locate_space && instance.destroy_space;
  if (lowered) lowered = probe(XR_REFERENCE_SPACE_TYPE_LOCAL, local) && probe(XR_REFERENCE_SPACE_TYPE_STAGE, stage);
  XrSpaceLocation where{XR_TYPE_SPACE_LOCATION};
  if (lowered)
    lowered = XR_SUCCEEDED(instance.locate_space(local, stage, now, &where)) &&
              (where.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
  if (local && instance.destroy_space) instance.destroy_space(local);
  if (stage && instance.destroy_space) instance.destroy_space(stage);
  native.poseInReferenceSpace = fallback_floor_pose(native.poseInReferenceSpace, requested, lowered,
                                                    where.pose.position.y);
  if (lowered) {
    native.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    PICO_LOG_ONCE("shim: PICO runtime refused LOCAL_FLOOR; emulated floor from LOCAL at the STAGE floor height");
  } else {
    native.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    PICO_LOG_ONCE("shim: PICO runtime refused LOCAL_FLOOR; using STAGE as the floor space");
  }
  return native;
}

XRAPI_ATTR XrResult XRAPI_CALL create_reference_space(XrSession session, const XrReferenceSpaceCreateInfo* info,
                                                      XrSpace* space) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  auto make = [&](const XrReferenceSpaceCreateInfo* adjusted) {
    const auto result = instance->create_reference_space(session, adjusted, space);
    if (XR_SUCCEEDED(result) && space && instance->destroy_space) {
      std::lock_guard lock(space_mutex);
      references[*space] = {instance, session, false,
                            adjusted ? adjusted->referenceSpaceType : XR_REFERENCE_SPACE_TYPE_LOCAL};
    }
    return result;
  };
  if (!info) return make(info);
  auto host = *info;
  constexpr auto raw_space = static_cast<XrReferenceSpaceType>(1000043000);
  constexpr auto floor_space = static_cast<XrReferenceSpaceType>(1000043001);
  const bool legacy_floor = info->referenceSpaceType == floor_space;
  if (legacy_floor || info->referenceSpaceType == raw_space) {
    host.referenceSpaceType = legacy_floor ? XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR : XR_REFERENCE_SPACE_TYPE_STAGE;
    PICO_LOG_ONCE("shim: mapped legacy raw and floor reference spaces");
  }
  if (aligns_space(instance->launch_alignment, host.referenceSpaceType)) {
    auto owner = find_session_state(session);
    if (!owner) return XR_ERROR_HANDLE_INVALID;
    if (host.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE) {
      std::call_once(owner->stage_origin_once, [&] {
        owner->stage_origin = launch_origin(*instance, session, XR_REFERENCE_SPACE_TYPE_STAGE);
      });
      host.poseInReferenceSpace = align_stage_pose(owner->stage_origin, info->poseInReferenceSpace);
    } else {
      std::call_once(owner->home_origin_once, [&] { owner->home_origin = launch_origin(*instance, session); });
      host.poseInReferenceSpace = align_local_pose(owner->home_origin, info->poseInReferenceSpace,
                                                  host.referenceSpaceType);
    }
  }
  auto result = make(&host);
  if (legacy_floor && result == XR_ERROR_REFERENCE_SPACE_UNSUPPORTED && !host.next) {
    host = emulated_floor_space(*instance, session, host, info->poseInReferenceSpace);
    result = make(&host);
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_space(XrSpace space) {
  input_forget_space(space);
  std::unique_lock lock(space_mutex);
  if (auto found = references.find(space); found != references.end()) {
    auto& ref = found->second;
    if (ref.retired) return XR_ERROR_HANDLE_INVALID;
    ref.retired = true;
    ++ref.instance->retired_spaces;
    return XR_SUCCESS;
  }
  lock.unlock();
  const auto destroy = current_destroy_space();
  return destroy ? destroy(space) : XR_ERROR_HANDLE_INVALID;
}

XRAPI_ATTR XrResult XRAPI_CALL create_swapchain(XrSession session, const XrSwapchainCreateInfo* info,
                                                XrSwapchain* out) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto create = resolve<PFN_xrCreateSwapchain>(instance->next, instance->handle, "xrCreateSwapchain");
  if (!create) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info) return XR_ERROR_VALIDATION_FAILURE;
  auto plain = *info;
  if (plain.createFlags & XR_SWAPCHAIN_CREATE_PROTECTED_CONTENT_BIT) {
    plain.createFlags &= ~XR_SWAPCHAIN_CREATE_PROTECTED_CONTENT_BIT;
    PICO_LOG_ONCE("shim: ignored protected-content swapchain request");
  }
  if (!instance->runtime_foveation && info->next) {
    const auto* first = static_cast<const XrBaseInStructure*>(info->next);
    if (first->type == XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB) {
      plain.next = first->next;
      PICO_LOG_ONCE("shim: ignoring disabled foveation hint on swapchain");
    }
  }
  if (supply_auxiliary_extent(plain, instance->runtime_space_warp,
                              instance->stereo_target_created.load(std::memory_order_relaxed)))
    PICO_LOG_ONCE("shim: supplied storage for an unused stereo attachment");
  const auto result = create(session, &plain, out);
  if (XR_SUCCEEDED(result) && info->width && info->height && info->arraySize == 2 && info->faceCount == 1 &&
      (info->usageFlags & XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT))
    instance->stereo_target_created.store(true, std::memory_order_relaxed);
  if (XR_SUCCEEDED(result) && instance->destroy_swapchain && out) remember_chain(session, *out, plain);
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL create_surface(XrSession session, const XrSwapchainCreateInfo* info,
                                              XrSwapchain* out, jobject* surface) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->create_surface) return XR_ERROR_FUNCTION_UNSUPPORTED;
  constexpr XrFlags64 queue_flags =
      XR_ANDROID_SURFACE_SWAPCHAIN_SYNCHRONOUS_BIT_FB | XR_ANDROID_SURFACE_SWAPCHAIN_USE_TIMESTAMPS_BIT_FB;
  XrSwapchainCreateInfo copy{};
  if (instance->emulates(pico_surface::extension) && info && info->next &&
      static_cast<const XrBaseInStructure*>(info->next)->type == XR_TYPE_ANDROID_SURFACE_SWAPCHAIN_CREATE_INFO_FB) {
    const auto& hints = *static_cast<const XrAndroidSurfaceSwapchainCreateInfoFB*>(info->next);
    if (hints.createFlags & ~queue_flags) return XR_ERROR_VALIDATION_FAILURE;
    copy = *info;
    copy.next = hints.next;
    info = &copy;
    PICO_LOG_ONCE("shim: using PICO's Android Surface queue");
  }
  XrSwapchainCreateInfo unprotected{};
  if (info && (info->createFlags & XR_SWAPCHAIN_CREATE_PROTECTED_CONTENT_BIT)) {
    unprotected = *info;
    unprotected.createFlags &= ~XR_SWAPCHAIN_CREATE_PROTECTED_CONTENT_BIT;
    info = &unprotected;
    PICO_LOG_ONCE("shim: ignored protected-content swapchain request");
  }
  const auto result = instance->create_surface(session, info, out, surface);
  if (XR_SUCCEEDED(result) && info && out && instance->destroy_swapchain)
    remember_chain(session, *out, *info, true);
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_swapchain(XrSwapchain swapchain) {
  std::unique_lock lock(swapchain_mutex);
  auto found = chains.find(swapchain);
  if (found == chains.end()) return XR_ERROR_HANDLE_INVALID;
  auto instance = found->second.instance;
  auto destroy = instance->destroy_swapchain;
  auto entry = chains.extract(found);
  extent_generation.fetch_add(1, std::memory_order_release);
  lock.unlock();
  const auto result = destroy(swapchain);
  if (XR_FAILED(result)) {
    lock.lock();
    chains.insert(std::move(entry));
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL update_swapchain(XrSwapchain swapchain, const XrSwapchainStateBaseHeaderFB* state) {
  std::unique_lock lock(swapchain_mutex);
  auto found = chains.find(swapchain);
  if (found == chains.end()) return XR_ERROR_HANDLE_INVALID;
  auto& chain = found->second;
  if (!state) return XR_ERROR_VALIDATION_FAILURE;
#ifdef XR_USE_GRAPHICS_API_VULKAN
  if (chain.instance->pico_sampler && chain.views.vulkan &&
      state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB) {
    const auto& sampler = *reinterpret_cast<const XrSwapchainStateSamplerVulkanFB*>(state);
    if (chain.sampler != Chain::SamplerState::native && default_vulkan_sampling(sampler, chain.mip_count)) {
      chain.vulkan = sampler;
      chain.sampler = Chain::SamplerState::retained;
      PICO_LOG_ONCE("shim: kept PICO's default Vulkan sampler");
      return XR_SUCCESS;
    }
    XrSwapchainStateSamplerVulkanFB normalized{};
    const XrSwapchainStateBaseHeaderFB* forwarded = state;
    if (unset_oculus_vulkan_sampler(sampler)) {
      normalized = sampler;
      normalized.swizzleRed = VK_COMPONENT_SWIZZLE_R;
      normalized.swizzleGreen = VK_COMPONENT_SWIZZLE_G;
      normalized.swizzleBlue = VK_COMPONENT_SWIZZLE_B;
      normalized.swizzleAlpha = VK_COMPONENT_SWIZZLE_A;
      forwarded = reinterpret_cast<const XrSwapchainStateBaseHeaderFB*>(&normalized);
      PICO_LOG_ONCE("Restored RGBA for unset Oculus Vulkan sampler");
    }
    auto update = chain.instance->update_chain;
    lock.unlock();
    const auto result = update(swapchain, forwarded);
    if (XR_SUCCEEDED(result)) {
      lock.lock();
      if (auto it = chains.find(swapchain); it != chains.end()) it->second.sampler = Chain::SamplerState::native;
    }
    return result;
  }
#endif
  if (chain.instance->pico_sampler && !chain.views.vulkan &&
      state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_OPENGL_ES_FB) {
    xr::SamplerOpenGLES normalized = *reinterpret_cast<const xr::SamplerOpenGLES*>(state);
    if (normalize_oculus_gles_sampler(normalized)) {
      PICO_LOG_ONCE("Restored RGBA for unset Oculus OpenGL ES sampler");
    }
    if (chain.gles_sampler != Chain::SamplerState::native && default_gles_sampling(normalized)) {
      chain.gles = normalized;
      chain.gles_sampler = Chain::SamplerState::retained;
      PICO_LOG_ONCE("shim: kept PICO's default OpenGL ES sampler");
      return XR_SUCCESS;
    }
    auto update = chain.instance->update_chain;
    lock.unlock();
    const auto result = update(swapchain, reinterpret_cast<const XrSwapchainStateBaseHeaderFB*>(&normalized));
    if (XR_SUCCEEDED(result)) {
      lock.lock();
      if (auto it = chains.find(swapchain); it != chains.end()) it->second.gles_sampler = Chain::SamplerState::native;
    }
    return result;
  }
  auto update = chain.instance->update_chain;
  lock.unlock();
  return update ? update(swapchain, state) : XR_ERROR_VALIDATION_FAILURE;
}

XRAPI_ATTR XrResult XRAPI_CALL read_swapchain(XrSwapchain swapchain, XrSwapchainStateBaseHeaderFB* state) {
  std::unique_lock lock(swapchain_mutex);
  auto found = chains.find(swapchain);
  if (found == chains.end()) return XR_ERROR_HANDLE_INVALID;
  auto& chain = found->second;
  if (!state) return XR_ERROR_VALIDATION_FAILURE;
#ifdef XR_USE_GRAPHICS_API_VULKAN
  if (!state->next && state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB &&
      chain.sampler == Chain::SamplerState::retained) {
    *reinterpret_cast<XrSwapchainStateSamplerVulkanFB*>(state) = chain.vulkan;
    return XR_SUCCESS;
  }
#endif
  if (!state->next && state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_OPENGL_ES_FB &&
      chain.gles_sampler == Chain::SamplerState::retained) {
    *reinterpret_cast<xr::SamplerOpenGLES*>(state) = chain.gles;
    return XR_SUCCESS;
  }
  auto read = chain.instance->read_chain;
  lock.unlock();
  return read ? read(swapchain, state) : XR_ERROR_VALIDATION_FAILURE;
}

XRAPI_ATTR XrResult XRAPI_CALL create_passthrough_layer(XrSession session, const XrPassthroughLayerCreateInfoFB* info,
                                                        XrPassthroughLayerFB* out) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->create_passthrough_layer) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = instance->create_passthrough_layer(session, info, out);
  if (XR_SUCCEEDED(result) && out) {
    std::lock_guard lock(swapchain_mutex);
    passthrough_layers[*out] = {instance, session, true};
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
    PICO_LOG_ONCE("shim: kept PICO's default passthrough style");
    return XR_SUCCESS;
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL recommended_resolution(XrSession session,
                                                      const XrRecommendedLayerResolutionGetInfoMETA* info,
                                                      XrRecommendedLayerResolutionMETA* out) {
  auto owner = find_session_state(session);
  if (!owner) return XR_ERROR_HANDLE_INVALID;
  const auto& instance = *owner->instance;
  if (!info || info->type != XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_GET_INFO_META ||
      !out || out->type != XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META || !info->layer)
    return XR_ERROR_VALIDATION_FAILURE;
  if (info->predictedDisplayTime <= 0 ||
      info->predictedDisplayTime < instance.predicted_time.load(std::memory_order_relaxed))
    return XR_ERROR_TIME_INVALID;
  xr::LayerResolution query;
  if (const auto r = query.inspect(info->layer); XR_FAILED(r)) return r;
  if (query.count) {
    std::lock_guard lock(space_mutex);
    const auto it = references.find(info->layer->space);
    if (!info->layer->space || (it != references.end() && (it->second.session != session || it->second.retired)))
      return XR_ERROR_HANDLE_INVALID;
  }
  {
    std::lock_guard lock(swapchain_mutex);
    for (auto image : query.swapchains()) {
      if (!image) {
        query.unbounded = true;
        continue;
      }
      const auto it = chains.find(image);
      if (it == chains.end() || it->second.session != session) return XR_ERROR_HANDLE_INVALID;
      query.constrain(it->second.width, it->second.height);
    }
  }
  query.recommend(instance.budget, out);
  PICO_LOG_ONCE("shim: queried recommended layer resolution");
  return XR_SUCCESS;
}

}  // namespace venture::quest_layer
