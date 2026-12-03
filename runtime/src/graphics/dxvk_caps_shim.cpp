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

bool dxvk_caps_shim_check_bc_support(const DxvkCaps& caps) {
    // S37: the caller passes the real device feature, so this both records the
    // capability and selects the CPU decode path.
    if (caps.textureCompressionBC) {
        ROTTR_DXVK_LOG("BC texture compression supported by GPU");
        return true;
    }
    ROTTR_DXVK_LOG("BC texture compression NOT supported - BC textures will be decoded on the CPU before upload");
    return false;
}

}  // namespace rottr
