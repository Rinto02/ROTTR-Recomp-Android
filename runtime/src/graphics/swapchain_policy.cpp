// S36: swapchain sizing and Present outcome policy. See the header for why this
// is separate from the Vulkan renderer.
#include "rottr/swapchain_policy.h"

#include <algorithm>
#include <limits>

namespace rottr {
namespace {

uint32_t clamp(uint32_t value, uint32_t low, uint32_t high) {
    if (low > high) return low;
    return std::max(low, std::min(high, value));
}

bool sameExtent(Extent a, Extent b) {
    return a.width == b.width && a.height == b.height;
}

bool extentKnown(Extent e) {
    return e.width != 0 && e.height != 0;
}

}  // namespace

SwapchainPlan planSwapchain(const SwapchainLimits& limits, Extent requested) {
    SwapchainPlan plan;

    if (limits.currentExtent.width != std::numeric_limits<uint32_t>::max()) {
        // The surface knows its size; rotating or replacing the Surface changes
        // this value, so a fixed requested size must never override it.
        plan.extent = limits.currentExtent;
    } else {
        plan.extent.width = clamp(requested.width, limits.minExtent.width,
                                  limits.maxExtent.width);
        plan.extent.height = clamp(requested.height, limits.minExtent.height,
                                   limits.maxExtent.height);
    }

    uint32_t images = limits.minImageCount + 1;
    if (images < 2) images = 2;
    if (limits.maxImageCount != 0 && images > limits.maxImageCount)
        images = limits.maxImageCount;
    plan.imageCount = images;

    for (uint32_t mode : {kCompositeOpaque, kCompositeInherit,
                          kCompositePreMultiplied, kCompositePostMultiplied}) {
        if (limits.supportedCompositeAlpha & mode) {
            plan.compositeAlpha = mode;
            break;
        }
    }

    plan.valid = plan.extent.width != 0 && plan.extent.height != 0 &&
                 plan.imageCount != 0 && limits.supportedCompositeAlpha != 0;
    if (plan.extent.width == 0) plan.extent.height = 0;
    if (plan.extent.height == 0) plan.extent.width = 0;
    return plan;
}

PresentAction decidePresent(PresentStatus acquire, PresentStatus present,
                            Extent surfaceExtent, Extent swapchainExtent) {
    PresentAction action;

    // A lost device cannot be recovered by rebuilding the swapchain, and any
    // other error is a real failure. Report it instead of pretending to render.
    if (acquire == PresentStatus::DeviceLost || present == PresentStatus::DeviceLost ||
        acquire == PresentStatus::Error || present == PresentStatus::Error) {
        action.stop = true;
        return action;
    }

    if (acquire == PresentStatus::SurfaceLost || present == PresentStatus::SurfaceLost) {
        action.recreate = true;
        action.reason = RecreateReason::SurfaceLost;
        return action;
    }

    if (acquire == PresentStatus::OutOfDate || present == PresentStatus::OutOfDate) {
        action.recreate = true;
        action.reason = RecreateReason::OutOfDate;
        return action;
    }

    if (acquire == PresentStatus::Timeout) {
        // No image became available; keep the renderer alive and try later.
        action.skipFrame = true;
        return action;
    }

    // SUBOPTIMAL is normal on Android (rotated/inset surfaces). Rebuild only
    // when the surface really changed size, otherwise keep presenting.
    const bool suboptimal = acquire == PresentStatus::Suboptimal ||
                            present == PresentStatus::Suboptimal;
    if (suboptimal && extentKnown(surfaceExtent) && extentKnown(swapchainExtent) &&
        !sameExtent(surfaceExtent, swapchainExtent)) {
        action.recreate = true;
        action.reason = RecreateReason::Resized;
    }
    return action;
}

}  // namespace rottr
