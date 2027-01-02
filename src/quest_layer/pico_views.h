// SPDX-License-Identifier: GPL-3.0-or-later
// PICO stereo view alignment and Vulkan sampler normalization helpers.
// Split out of src/quest_layer/layer.cpp.
#pragma once

#if __has_include(<vulkan/vulkan.h>)
#include "runtime/xr/sampler_types.h"
#endif
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace venture::quest_layer {

// The graphics binding belongs to a session. An instance may be reused
// for another session with a different API and image origin.
struct PicoViews {
  bool vulkan = false;
  bool mutable_stereo_fov = false;
};

inline PicoViews query_pico_views(PFN_xrGetInstanceProcAddr next, XrInstance handle,
                                  const XrSessionCreateInfo& info) {
  PicoViews views;
  bool gles = false;
  for (auto* item = static_cast<const XrBaseInStructure*>(info.next); item; item = item->next) {
    if (item->type == XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR) views.vulkan = true;
    if (item->type == XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR) gles = true;
  }
  if (!views.vulkan && !gles) return {};
  PFN_xrVoidFunction fn = nullptr;
  const auto get = XR_SUCCEEDED(next(handle, "xrGetViewConfigurationProperties", &fn))
                       ? reinterpret_cast<PFN_xrGetViewConfigurationProperties>(fn)
                       : nullptr;
  XrViewConfigurationProperties properties{XR_TYPE_VIEW_CONFIGURATION_PROPERTIES};
  views.mutable_stereo_fov =
      get &&
      XR_SUCCEEDED(get(handle, info.systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, &properties)) &&
      properties.fovMutable == XR_TRUE;
  return views;
}

// Align physically canted stereo eye orientations (e.g. PICO Space Pro's
// 10-degree cant when parallel_camera_type_in_whitelist == 0) to their
// normalized midpoint quaternion while preserving eye positions and FOVs.
inline bool align_parallel_stereo_views(XrView* views, std::uint32_t count, float& cant_deg_out) {
  cant_deg_out = 0.0f;
  if (!views || count != 2) return false;
  const auto& left = views[0].pose.orientation;
  const auto& right = views[1].pose.orientation;
  const float dot = left.x * right.x + left.y * right.y + left.z * right.z + left.w * right.w;
  const float sign = dot < 0.0f ? -1.0f : 1.0f;
  XrQuaternionf middle{left.x + sign * right.x, left.y + sign * right.y,
                       left.z + sign * right.z, left.w + sign * right.w};
  const float len = std::sqrt(middle.x * middle.x + middle.y * middle.y +
                              middle.z * middle.z + middle.w * middle.w);
  if (!(len > 0.001f)) return false;
  middle.x /= len;
  middle.y /= len;
  middle.z /= len;
  middle.w /= len;
  const float left_len = std::sqrt(left.x * left.x + left.y * left.y + left.z * left.z + left.w * left.w);
  const float right_len = std::sqrt(right.x * right.x + right.y * right.y + right.z * right.z + right.w * right.w);
  const float cos_half = (left_len > 0.001f && right_len > 0.001f)
                             ? std::min(1.0f, std::fabs(dot) / (left_len * right_len))
                             : 1.0f;
  cant_deg_out = 2.0f * std::acos(cos_half) * (180.0f / 3.14159265f);
  views[0].pose.orientation = views[1].pose.orientation = middle;
  return true;
}

inline constexpr std::uint32_t kGlLinear = 0x2601;
inline constexpr std::uint32_t kGlClampToEdge = 0x812f;
inline constexpr std::uint32_t kGlRed = 0x1903;
inline constexpr std::uint32_t kGlGreen = 0x1904;
inline constexpr std::uint32_t kGlBlue = 0x1905;
inline constexpr std::uint32_t kGlAlpha = 0x1906;

inline bool default_gles_sampling(const xr::SamplerOpenGLES& s) {
  return !s.next && s.minFilter == kGlLinear && s.magFilter == kGlLinear &&
         s.wrapModeS == kGlClampToEdge && s.wrapModeT == kGlClampToEdge &&
         s.swizzleRed == kGlRed && s.swizzleGreen == kGlGreen &&
         s.swizzleBlue == kGlBlue && s.swizzleAlpha == kGlAlpha &&
         std::isfinite(s.maxAnisotropy) && s.maxAnisotropy <= 1.0f;
}

// Oculus/Meta Quest GLES apps (e.g. Virtual Desktop) can leave the four
// swizzle fields zero-initialized. PICO interprets GL_ZERO literally, turning
// every channel black.
inline bool unset_oculus_gles_sampler(const xr::SamplerOpenGLES& s) {
  return s.swizzleRed == 0 && s.swizzleGreen == 0 &&
         s.swizzleBlue == 0 && s.swizzleAlpha == 0;
}

inline bool normalize_oculus_gles_sampler(xr::SamplerOpenGLES& s) {
  if (!unset_oculus_gles_sampler(s)) return false;
  s.swizzleRed = kGlRed;
  s.swizzleGreen = kGlGreen;
  s.swizzleBlue = kGlBlue;
  s.swizzleAlpha = kGlAlpha;
  if (s.minFilter == 0) s.minFilter = kGlLinear;
  if (s.magFilter == 0) s.magFilter = kGlLinear;
  if (s.wrapModeS == 0) s.wrapModeS = kGlClampToEdge;
  if (s.wrapModeT == 0) s.wrapModeT = kGlClampToEdge;
  if (s.maxAnisotropy < 1.0f) s.maxAnisotropy = 1.0f;
  return true;
}

#ifdef XR_USE_GRAPHICS_API_VULKAN
// On PICO, OVRPlugin setting the default Vulkan sampler can turn every
// channel black (Vulkan IDENTITY and GL_ZERO both have value zero). Leave
// the initial sampler alone. Once a game changes it, even a reset has to
// go to the runtime. Do not discard custom filtering or channel mappings.
inline bool default_vulkan_sampling(const XrSwapchainStateSamplerVulkanFB& s, std::uint32_t mip_count) {
  return xr::valid_sampler(s) && s.minFilter == VK_FILTER_LINEAR && s.magFilter == VK_FILTER_LINEAR &&
         (mip_count == 1 || s.mipmapMode == VK_SAMPLER_MIPMAP_MODE_NEAREST) && s.maxAnisotropy == 1 &&
         s.wrapModeS == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE && s.wrapModeT == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE &&
         s.swizzleRed == VK_COMPONENT_SWIZZLE_IDENTITY && s.swizzleGreen == VK_COMPONENT_SWIZZLE_IDENTITY &&
         s.swizzleBlue == VK_COMPONENT_SWIZZLE_IDENTITY && s.swizzleAlpha == VK_COMPONENT_SWIZZLE_IDENTITY;
}

// OVRPlugin can pass an unset Vulkan sampler (maxAnisotropy == 0 and all four
// swizzles == VK_COMPONENT_SWIZZLE_ZERO) on Unity video/overlay swapchains.
// PICO interprets the four ZERO swizzles literally, turning the layer black.
inline bool unset_oculus_vulkan_sampler(const XrSwapchainStateSamplerVulkanFB& s) {
  return s.maxAnisotropy == 0 &&
         s.swizzleRed == VK_COMPONENT_SWIZZLE_ZERO &&
         s.swizzleGreen == VK_COMPONENT_SWIZZLE_ZERO &&
         s.swizzleBlue == VK_COMPONENT_SWIZZLE_ZERO &&
         s.swizzleAlpha == VK_COMPONENT_SWIZZLE_ZERO;
}
#endif

}  // namespace venture::quest_layer
