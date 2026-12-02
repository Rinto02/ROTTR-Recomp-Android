#include "rottr/dxvk_caps_shim.h"

#include <cstdio>

#if defined(__ANDROID__)
#include <android/log.h>
#define ROTTR_DXVK_LOG(msg) \
  __android_log_print(ANDROID_LOG_INFO, "rottr.dxvk", "%s", msg)
#else
#define ROTTR_DXVK_LOG(msg) std::fprintf(stderr, "[rottr.dxvk] %s\n", msg)
#endif

namespace rottr {

void dxvk_caps_shim_apply(DxvkCaps& caps) {
  if (!caps.robustness2) {
    caps.nullDescriptor = false;
    ROTTR_DXVK_LOG("fallback: robustness2 unsupported -> nullDescriptor disabled");
  }
  if (!caps.transformFeedback)
    ROTTR_DXVK_LOG("fallback: transformFeedback unsupported -> DXVK transform feedback disabled");
  if (!caps.depthClipEnable)
    ROTTR_DXVK_LOG("fallback: depthClipEnable unsupported -> depth clip disabled");
  if (!caps.d24s8)
    ROTTR_DXVK_LOG("fallback: D24S8 unsupported -> D32S8 depth format used");
  if (!caps.textureCompressionBC)
    ROTTR_DXVK_LOG("fallback: textureCompressionBC unsupported -> runtime/src/graphics/bc_decode.cpp compute decode");
}

void dxvk_caps_shim_check_bc_support(const DxvkCaps& caps) {
    // S37: Check if BC6H/BC7 decode fallback is needed and log capability
    if (caps.textureCompressionBC) {
        ROTTR_DXVK_LOG("BC texture compression supported by GPU");
    } else {
        ROTTR_DXVK_LOG("BC texture compression NOT supported - BC6H/BC7 fallback will be used");
    }
    
    // Check for specific BC format support
    if (!caps.textureCompressionBC) {
        ROTTR_DXVK_LOG("WARNING: GPU does not support BC compression; BC6H/BC7 textures will use CPU fallback");
    }
}

}  // namespace rottr
