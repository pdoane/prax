#include "apps/browser/frame_state.h"

#include "tools/harness/test.h"

using namespace browser;

namespace {

// The state of a window of 1280 by 800 px at a pixel ratio of 2 that shows a page below 80 px of chrome.
FrameState pageState() {
    FrameState state{
        .extent = {1280, 800},
        .textureGeneration = 1,
        .compositor = reinterpret_cast<const PrLayoutCompositor*>(uintptr_t(0x1000)),
        .showsPage = true,
        .pageOrigin = {0, 160},
        .pageExtent = {2560, 1440},
    };
    state.display.pixelRatio = 2;
    return state;
}

} // namespace

TEST_CASE("a frame keeps what the window shows if nothing that it draws changed") {
    FrameState shown = pageState();
    CHECK(frameShowsSame(&shown, pageState(), 0));
}

TEST_CASE("a frame renders if the window shows no rendering that it can keep") {
    CHECK_FALSE(frameShowsSame(nullptr, pageState(), 0));
}

TEST_CASE("a frame renders if what its compositor shows or an image changed") {
    FrameState shown = pageState();
    const FrameChangeFlags each[] = {FrameChangeFlag_Compositor, FrameChangeFlag_Image};
    for (FrameChangeFlags change : each) {
        CAPTURE(int(change));
        CHECK_FALSE(frameShowsSame(&shown, pageState(), change));
    }
}

TEST_CASE("a frame renders if the window's extent, display or preferences changed") {
    FrameState shown = pageState();
    FrameState next = pageState();
    next.extent.x = 1281;
    CHECK_FALSE(frameShowsSame(&shown, next, 0));
    next = pageState();
    next.display.pixelRatio = 1;
    CHECK_FALSE(frameShowsSame(&shown, next, 0));
    // The display's headroom and gamut decide how the frame maps to the display.
    next = pageState();
    next.display.color.headroom = 2;
    CHECK_FALSE(frameShowsSame(&shown, next, 0));
    next = pageState();
    next.display.color.gamut = PrColorSpace_DisplayP3;
    CHECK_FALSE(frameShowsSame(&shown, next, 0));
    next = pageState();
    next.preferences.colorScheme = PrAppColorScheme_Dark;
    CHECK_FALSE(frameShowsSame(&shown, next, 0));
    next = pageState();
    next.preferences.contrast = PrAppContrast_More;
    CHECK_FALSE(frameShowsSame(&shown, next, 0));
}

TEST_CASE("the first frame in which the window is visible again renders") {
    FrameState shown = pageState();
    shown.occluded = true;
    CHECK_FALSE(frameShowsSame(&shown, pageState(), 0));
}

TEST_CASE("a frame of an occluded window renders only if something changed") {
    FrameState shown = pageState();
    FrameState next = pageState();
    next.occluded = true;
    CHECK(frameShowsSame(&shown, next, 0));
    shown.occluded = true;
    CHECK(frameShowsSame(&shown, next, 0));
    CHECK_FALSE(frameShowsSame(&shown, next, FrameChangeFlag_Compositor));
}

TEST_CASE("a frame renders if the texture cache moved to another device") {
    FrameState shown = pageState();
    FrameState next = pageState();
    next.textureGeneration = 2;
    CHECK_FALSE(frameShowsSame(&shown, next, 0));
}

TEST_CASE("a frame renders if another compositor presents, or the page's box or zoom changed") {
    FrameState shown = pageState();
    FrameState next = pageState();
    next.compositor = reinterpret_cast<const PrLayoutCompositor*>(uintptr_t(0x2000));
    CHECK_FALSE(frameShowsSame(&shown, next, 0));
    next = pageState();
    next.showsPage = false;
    CHECK_FALSE(frameShowsSame(&shown, next, 0));
    next = pageState();
    next.pageOrigin.y = 162;
    CHECK_FALSE(frameShowsSame(&shown, next, 0));
    next = pageState();
    next.pageExtent.y = 1438;
    CHECK_FALSE(frameShowsSame(&shown, next, 0));
    next = pageState();
    next.zoom = 1.25f;
    CHECK_FALSE(frameShowsSame(&shown, next, 0));
}

TEST_CASE("the zoom of a tab that shows no page does not change the frame") {
    FrameState shown = pageState();
    shown.showsPage = false;
    FrameState next = shown;
    next.zoom = 1.25f;
    CHECK(frameShowsSame(&shown, next, 0));
}
