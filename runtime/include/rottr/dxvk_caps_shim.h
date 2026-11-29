// F1 fallback: Vulkan feature/extension capability shim.
//
// DXVK expects a desktop-class Vulkan device. Android devices frequently lack
// optional features (robustness2, nullDescriptor, transformFeedback,
// depthClipEnable, D24S8, textureCompressionBC). The caller queries the real
// device and fills a DxvkCaps; dxvk_caps_shim_apply() disables the unsupported
// ones (so DXVK never enables them) and logs which fallback is active. The
// BC decode fallback (bc_decode.cpp) is selected when textureCompressionBC is
// cleared here.
#pragma once

namespace rottr {

struct DxvkCaps {
  bool robustness2 = true;
  bool nullDescriptor = true;
  bool transformFeedback = true;
  bool depthClipEnable = true;
  bool textureCompressionBC = true;
  bool d24s8 = true;
};

// Disables unsupported capabilities in \p caps and logs each active fallback.
void dxvk_caps_shim_apply(DxvkCaps& caps);

}  // namespace rottr