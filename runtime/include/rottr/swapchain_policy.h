// S36: portable swapchain and Present policy for the Android renderer.
//
// Android's window surface is not stable: pausing destroys it, resuming hands
// back a new Surface, rotation and split-screen change its size. Those events
// surface as VkResult codes (OUT_OF_DATE, SUBOPTIMAL, SURFACE_LOST) and the
// renderer has to decide between skipping a frame, rebuilding the swapchain or
// stopping. Keeping that decision here, away from Vulkan headers, lets the host
// test cover it; vk/vulkan_renderer.cpp only maps VkResult into these types and
// performs the calls.
#pragma once

#include <cstdint>

namespace rottr {

struct Extent {
    uint32_t width = 0;
    uint32_t height = 0;
};

// Mirrors the parts of VkSurfaceCapabilitiesKHR the renderer uses.
struct SwapchainLimits {
    Extent minExtent;
    Extent maxExtent;
    // width == UINT32_MAX means the driver leaves the extent to the application.
    Extent currentExtent;
    uint32_t minImageCount = 0;
    // 0 means the surface puts no upper bound on the image count.
    uint32_t maxImageCount = 0;
    // VkCompositeAlphaFlagBitsKHR values.
    uint32_t supportedCompositeAlpha = 0;
};

// Values match VkCompositeAlphaFlagBitsKHR.
enum CompositeAlpha : uint32_t {
    kCompositeOpaque = 0x1u,
    kCompositePreMultiplied = 0x2u,
    kCompositePostMultiplied = 0x4u,
    kCompositeInherit = 0x8u,
};

struct SwapchainPlan {
    Extent extent;
    uint32_t imageCount = 0;
    uint32_t compositeAlpha = kCompositeOpaque;
    // False when the surface cannot support a swapchain (zero extent or no
    // composite-alpha mode). The renderer must not create a swapchain then.
    bool valid = false;
};

// Chooses the swapchain extent, image count and composite-alpha mode.
// A surface-provided currentExtent always wins: Android owns the buffer size
// and the renderer must follow it after rotation or a Surface replacement.
SwapchainPlan planSwapchain(const SwapchainLimits& limits, Extent requested);

enum class PresentStatus {
    Success,
    // The frame reached the surface but the swapchain no longer matches it.
    Suboptimal,
    OutOfDate,
    // No image was available within the acquire timeout; the frame is skipped.
    Timeout,
    // The window surface went away (pause, Surface destroyed or replaced).
    SurfaceLost,
    DeviceLost,
    Error,
};

enum class RecreateReason {
    None,
    OutOfDate,
    SurfaceLost,
    Resized,
};

struct PresentAction {
    bool recreate = false;
    bool skipFrame = false;
    bool stop = false;
    RecreateReason reason = RecreateReason::None;
};

// Decides what one acquire/present round means. `acquire` and `present` are the
// statuses of the calls made this round; `present` is Success when the frame was
// never submitted. `surfaceExtent` is the surface's current extent, or {0,0}
// when it could not be queried. A device loss or any other error stops the
// renderer; a lost or out-of-date surface rebuilds the swapchain instead, so the
// game survives pause/resume.
PresentAction decidePresent(PresentStatus acquire, PresentStatus present,
                            Extent surfaceExtent, Extent swapchainExtent);

}  // namespace rottr
