// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <openxr/openxr.h>
#include <vector>

namespace venture::quest_layer {
// Some runtimes discard the entire color projection when a client requests
// FB depth testing but has not supplied a KHR depth image for every view.
class ProjectionDepth {
  struct Copy {
    XrCompositionLayerProjection projection;
    XrCompositionLayerImageLayoutFB layout;
    XrCompositionLayerAlphaBlendFB blend;
    XrCompositionLayerColorScaleBiasKHR color;
    XrCompositionLayerSettingsFB settings;
    XrCompositionLayerSecureContentFB secure;

    template <typename T>
    static const void* link(T& dest, const XrBaseInStructure* src, const void* tail) {
      dest = *reinterpret_cast<const T*>(src);
      dest.next = const_cast<void*>(tail);
      return &dest;
    }

    // Copy only the prefix before the depth test. Leave unknown extensions
    // intact by forwarding the original layer if we cannot copy that prefix.
    bool without_test(const XrBaseInStructure* node, const XrBaseInStructure* test, const void*& out) {
      if (node == test) {
        out = test->next;
        return true;
      }
      if (!without_test(node->next, test, out)) return false;
      switch (node->type) {
        case XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB: out = link(layout, node, out); break;
        case XR_TYPE_COMPOSITION_LAYER_ALPHA_BLEND_FB: out = link(blend, node, out); break;
        case XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR: out = link(color, node, out); break;
        case XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB: out = link(settings, node, out); break;
        case XR_TYPE_COMPOSITION_LAYER_SECURE_CONTENT_FB: out = link(secure, node, out); break;
        default: return false;
      }
      return true;
    }
  };

  static bool has_depth(const XrCompositionLayerProjectionView& view) {
    for (auto* node = static_cast<const XrBaseInStructure*>(view.next); node; node = node->next)
      if (node->type == XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR)
        return reinterpret_cast<const XrCompositionLayerDepthInfoKHR*>(node)->subImage.swapchain != XR_NULL_HANDLE;
    return false;
  }

  std::vector<Copy> copies;
  std::vector<const XrCompositionLayerBaseHeader*> layers;
  XrFrameEndInfo frame{};

 public:
  const XrFrameEndInfo* prepare(const XrFrameEndInfo* info) {
    if (!info || !info->layers) return info;
    layers.clear();
    copies.clear();
    for (uint32_t i = 0; i < info->layerCount; ++i) {
      const auto* layer = info->layers[i];
      if (!layer || layer->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) continue;
      const auto* head = static_cast<const XrBaseInStructure*>(layer->next);
      auto* test = head;
      while (test && test->type != XR_TYPE_COMPOSITION_LAYER_DEPTH_TEST_FB) test = test->next;

      const auto& projection = *reinterpret_cast<const XrCompositionLayerProjection*>(layer);
      if (!test || !projection.views || !projection.viewCount) continue;
      uint32_t eye = 0;
      while (eye < projection.viewCount && has_depth(projection.views[eye])) ++eye;
      if (eye == projection.viewCount) continue;
      // Pointers handed to the runtime must stay stable through xrEndFrame.
      copies.reserve(info->layerCount);
      auto& copy = copies.emplace_back();
      copy.projection = projection;
      if (!copy.without_test(head, test, copy.projection.next)) continue;
      if (layers.empty()) layers.assign(info->layers, info->layers + info->layerCount);
      layers[i] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&copy.projection);
    }
    if (layers.empty()) return info;
    frame = *info;
    frame.layers = layers.data();
    return &frame;
  }
};
}  // namespace venture::quest_layer
