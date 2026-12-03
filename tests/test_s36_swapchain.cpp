// S36: swapchain sizing, Present outcome and frame-statistics test.
//
// The live Android renderer asks these functions what to do when a Surface is
// destroyed (pause), replaced (resume) or resized (rotation, split-screen). The
// test pins the decisions so the renderer cannot silently stop presenting or
// keep a stale swapchain.
#include "rottr/swapchain_policy.h"

#include "graphics/graphics_types.h"

#include <cmath>
#include <cstdio>
#include <limits>

using rottr::Extent;
using rottr::PresentAction;
using rottr::PresentStatus;
using rottr::RecreateReason;
using rottr::SwapchainLimits;
using rottr::SwapchainPlan;

namespace {

int g_failures = 0;

bool expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
    return condition;
}

SwapchainLimits androidLimits() {
    SwapchainLimits limits;
    limits.minExtent = {1, 1};
    limits.maxExtent = {4096, 4096};
    limits.currentExtent = {1080, 2400};
    limits.minImageCount = 2;
    limits.maxImageCount = 0;
    limits.supportedCompositeAlpha = rottr::kCompositeOpaque;
    return limits;
}

}  // namespace

int main() {
    // ---- 1. The surface's own extent always wins. ----
    {
        const SwapchainPlan plan = rottr::planSwapchain(androidLimits(), {1280, 720});
        expect(plan.valid, "a normal Android surface yields a valid plan");
        expect(plan.extent.width == 1080 && plan.extent.height == 2400,
               "a rotated surface extent overrides the requested 1280x720");
        expect(plan.imageCount == 3, "image count is minImageCount + 1");
        expect(plan.compositeAlpha == rottr::kCompositeOpaque,
               "opaque is chosen when the surface supports it");
    }

    // ---- 2. Without a driver-provided extent the request is clamped. ----
    {
        SwapchainLimits limits = androidLimits();
        limits.currentExtent = {std::numeric_limits<uint32_t>::max(),
                                std::numeric_limits<uint32_t>::max()};
        limits.minExtent = {640, 480};
        limits.maxExtent = {1920, 1080};

        SwapchainPlan plan = rottr::planSwapchain(limits, {1280, 720});
        expect(plan.valid && plan.extent.width == 1280 && plan.extent.height == 720,
               "a request inside the limits is used unchanged");

        plan = rottr::planSwapchain(limits, {320, 200});
        expect(plan.extent.width == 640 && plan.extent.height == 480,
               "a request below minImageExtent is clamped up");

        plan = rottr::planSwapchain(limits, {3840, 2160});
        expect(plan.extent.width == 1920 && plan.extent.height == 1080,
               "a request above maxImageExtent is clamped down");
    }

    // ---- 3. Image count bounds and composite alpha selection. ----
    {
        SwapchainLimits limits = androidLimits();
        limits.maxImageCount = 4;
        expect(rottr::planSwapchain(limits, {1280, 720}).imageCount == 3,
               "minImageCount + 1 stays below a larger maxImageCount");

        limits.minImageCount = 4;
        expect(rottr::planSwapchain(limits, {1280, 720}).imageCount == 4,
               "the image count is capped at maxImageCount");

        limits.maxImageCount = 0;
        expect(rottr::planSwapchain(limits, {1280, 720}).imageCount == 5,
               "maxImageCount 0 leaves the image count unbounded");

        limits.supportedCompositeAlpha = rottr::kCompositeInherit;
        expect(rottr::planSwapchain(limits, {1280, 720}).compositeAlpha ==
                       rottr::kCompositeInherit,
               "INHERIT is used when it is the only supported mode");

        limits.supportedCompositeAlpha = 0;
        expect(!rottr::planSwapchain(limits, {1280, 720}).valid,
               "a surface without a composite-alpha mode is rejected");
    }

    // ---- 4. A destroyed or zero-sized surface never yields a swapchain. ----
    {
        SwapchainLimits limits = androidLimits();
        limits.currentExtent = {0, 0};
        const SwapchainPlan plan = rottr::planSwapchain(limits, {1280, 720});
        expect(!plan.valid, "a paused Surface (0x0) is not a valid swapchain extent");
        expect(plan.extent.width == 0 && plan.extent.height == 0,
               "the invalid extent is reported as zero");
    }

    // ---- 5. Present decisions. ----
    const Extent size{1080, 2400};
    const Extent sameSize{1080, 2400};
    const Extent oldSize{1280, 720};
    {
        PresentAction action = rottr::decidePresent(PresentStatus::Success,
                                                    PresentStatus::Success, size, sameSize);
        expect(!action.recreate && !action.skipFrame && !action.stop,
               "a presented frame needs no recovery");

        action = rottr::decidePresent(PresentStatus::Success, PresentStatus::Success,
                                      size, oldSize);
        expect(!action.recreate && !action.stop,
               "a stale surface extent does not disturb a successful Present");

        action = rottr::decidePresent(PresentStatus::Timeout, PresentStatus::Success,
                                      size, sameSize);
        expect(action.skipFrame && !action.recreate && !action.stop,
               "an acquire timeout skips the frame and keeps the renderer alive");
    }
    {
        PresentAction action = rottr::decidePresent(PresentStatus::SurfaceLost,
                                                    PresentStatus::Success, size, sameSize);
        expect(action.recreate && !action.stop,
               "a lost surface rebuilds the swapchain instead of stopping");

        action = rottr::decidePresent(PresentStatus::Success, PresentStatus::SurfaceLost,
                                      size, sameSize);
        expect(action.recreate && !action.stop,
               "a Present that loses the surface rebuilds it");

        action = rottr::decidePresent(PresentStatus::OutOfDate, PresentStatus::Success,
                                      size, sameSize);
        expect(action.recreate && action.reason == RecreateReason::OutOfDate,
               "an out-of-date acquire rebuilds the swapchain");

        action = rottr::decidePresent(PresentStatus::Success, PresentStatus::OutOfDate,
                                      size, sameSize);
        expect(action.recreate, "an out-of-date Present rebuilds the swapchain");
    }
    {
        PresentAction action = rottr::decidePresent(PresentStatus::Suboptimal,
                                                    PresentStatus::Success, size, oldSize);
        expect(action.recreate && action.reason == RecreateReason::Resized,
               "SUBOPTIMAL with a changed surface extent rebuilds at the new size");

        action = rottr::decidePresent(PresentStatus::Success, PresentStatus::Suboptimal,
                                      size, sameSize);
        expect(!action.recreate && !action.stop,
               "SUBOPTIMAL at an unchanged extent keeps presenting");

        action = rottr::decidePresent(PresentStatus::Suboptimal, PresentStatus::Success,
                                      {0, 0}, sameSize);
        expect(!action.recreate && !action.stop,
               "an unknown surface extent keeps presenting");

        action = rottr::decidePresent(PresentStatus::DeviceLost, PresentStatus::Success,
                                      size, sameSize);
        expect(action.stop && !action.recreate,
               "a lost device stops the renderer and is reported");

        action = rottr::decidePresent(PresentStatus::Success, PresentStatus::Error,
                                      size, sameSize);
        expect(action.stop && !action.recreate, "a Present error stops the renderer");
    }

    // ---- 6. Present statistics come from real recorded frames. ----
    {
        double fps = -1.0, avg = -1.0, min = -1.0, max = -1.0;
        graphics_get_perf_stats(&fps, &avg, &min, &max);
        expect(fps == 0.0 && avg == 0.0 && min == 0.0 && max == 0.0,
               "statistics start at zero before any frame is presented");

        expect(graphics_init(1280, 720, nullptr), "graphics_init accepts the render size");
        for (int i = 0; i < 99; ++i) graphics_record_presented_frame(10.0);
        graphics_record_presented_frame(40.0);

        graphics_get_perf_stats(&fps, &avg, &min, &max);
        expect(std::fabs(avg - 10.3) < 1e-9, "average frame time is the mean of measured frames");
        expect(min == 10.0, "the minimum frame time is the fastest measured frame");
        expect(max == 40.0, "the maximum frame time is the slowest measured frame");
        expect(std::fabs(fps - (100.0 * 1000.0 / 1030.0)) < 1e-9,
               "FPS is computed over a full one-second window of measured frames");

        graphics_reset_frame_stats();
        graphics_get_perf_stats(&fps, &avg, &min, &max);
        expect(fps == 0.0 && avg == 0.0 && min == 0.0 && max == 0.0,
               "reset clears the measured statistics");

        expect(!graphics_present(),
               "graphics_present never claims a frame the live renderer did not present");
    }

    if (g_failures == 0) std::printf("S36 swapchain policy: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
