// Studio Kit's title bar: its band drags the window, its controls take presses, and its window buttons are the
// system's. Also the window root that holds the title bar, and the palette that follows the user's color scheme.

#include "pr/app_backend.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_theme.h"
#include "pr/kit_title_bar.h"
#include "pr/kit_window.h"
#include "pr/mem.h"
#include "pr/span.h"
#include "pr/ui.h"

#include "tools/harness/kit_fixture.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// The title bar regions of the fixture's last frame.
Span<const PrAppTitleBarRegion> regionsOf(KitFixture& f) {
    PrAppOutput output = prUiOutput(f.ui);
    return Span<const PrAppTitleBarRegion>(output.titleBarRegions, output.titleBarRegionCount);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a title bar drags the window, a control within it takes presses, and the window buttons come last") {
    KitFixture f;
    PrLayoutNode button = kPrLayoutNodeNone;
    PrKitTitleBar titleBar{.bar = {.height = 32, .flags = PrAppTitleBarFlag_ProgramButtons}};
    f.build = [&](PrLayoutNode root) {
        PrLayoutNode row = prKitTitleBar(f.kit, root, titleBar);
        button = prKitButton(f.kit, row, {.text = "Menu"}, {});
    };
    f.frame();
    f.frame();
    Span<const PrAppTitleBarRegion> regions = regionsOf(f);
    REQUIRE(regions.count() == 5);
    CHECK(regions[0].kind == PrAppTitleBarRegionKind_Drag);
    CHECK(regions[0].rect.top == 0);
    CHECK(regions[0].rect.bottom == 32);
    CHECK(regions[0].rect.right == 800);
    CHECK(regions[1].kind == PrAppTitleBarRegionKind_Client);
    PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(f.tree, button, PrLayoutCoordinates_Viewport));
    CHECK(regions[1].rect.left == bounds.left);
    CHECK(regions[2].kind == PrAppTitleBarRegionKind_Minimize);
    CHECK(regions[3].kind == PrAppTitleBarRegionKind_Maximize);
    CHECK(regions[4].kind == PrAppTitleBarRegionKind_Close);
    // The window buttons are flush with the band's end, the close button last.
    CHECK(regions[4].rect.right == 800);
    CHECK(regions[4].rect.bottom == 32);
}

TEST_CASE("a title bar keeps its content out of the system's insets, and a window without one gets a plain row") {
    KitFixture f;
    PrLayoutNode row = kPrLayoutNodeNone;
    PrKitTitleBar titleBar{.bar = {.height = 28, .leading = 70}};
    f.build = [&](PrLayoutNode root) { row = prKitTitleBar(f.kit, root, titleBar); };
    f.frame();
    f.frame();
    Span<const PrAppTitleBarRegion> regions = regionsOf(f);
    REQUIRE(regions.count() == 1);
    CHECK(regions[0].kind == PrAppTitleBarRegionKind_Drag);
    CHECK(prLayoutRectToPx(prLayoutNodeBounds(f.tree, row, PrLayoutCoordinates_Viewport)).left == 70);
    titleBar.bar = PrAppTitleBar{};
    f.frame();
    f.frame();
    CHECK(regionsOf(f).isEmpty());
}

TEST_CASE("a window's root pads its content to the safe area, below its own title bar, where keys start") {
    KitFixture f;
    PrKitWindow window{};
    f.window = &window;
    f.safeArea = PrAppInsets{.top = 20, .right = 40, .bottom = 10, .left = 30};
    PrLayoutNode inner = kPrLayoutNodeNone;
    PrKitBoxStyle fill{.place = {.flex = PrKitFlex_Fill}};
    f.build = [&](PrLayoutNode root) { inner = prKitBox(f.kit, root, PrKitBox{}, fill); };
    f.frame();
    f.frame();
    CHECK(f.parts.titleBar == kPrLayoutNodeNone);
    PrRect content = f.bounds(inner);
    CHECK(content.left == 30);
    CHECK(content.top == 20);
    CHECK(content.right == float(f.kRenderWidth) - 40);
    CHECK(content.bottom == float(f.kRenderHeight) - 10);
    CHECK(regionsOf(f).isEmpty());

    // A custom title bar is at the top, and drags the window. The content fills the rest.
    window = PrKitWindow{.titleBar = {.height = 28}, .decoration = PrAppWindowDecoration_Custom};
    f.frame();
    f.frame();
    REQUIRE(f.parts.titleBar != kPrLayoutNodeNone);
    CHECK(f.parts.content != f.parts.titleBar);
    CHECK(f.bounds(inner).top >= 28);
    CHECK(f.bounds(inner).right == float(f.kRenderWidth) - 40);
    CHECK(f.bounds(inner).bottom == float(f.kRenderHeight) - 10);
    REQUIRE(!regionsOf(f).isEmpty());
    CHECK(regionsOf(f)[0].kind == PrAppTitleBarRegionKind_Drag);
}

TEST_CASE("over a backdrop, a window's root leaves the canvas to the backdrop") {
    KitFixture f;
    PrKitWindow window{};
    f.window = &window;
    f.frame();
    PrColor opaque = prColorFromColor16(prLayoutSceneCanvasColor(prLayoutTreeScene(f.tree)));
    CHECK(opaque.a == 1);
    f.backdrop = PrAppWindowBackdrop_Blur;
    f.frame();
    PrColor shown = prColorFromColor16(prLayoutSceneCanvasColor(prLayoutTreeScene(f.tree)));
    CHECK(shown.a == 0);
}

TEST_CASE("a kit's palette follows the color scheme, and the same palette changes nothing") {
    KitFixture f;
    PrKitPalette light = prKitPaletteStudio(prKitThemeVariantFromColorScheme(PrAppColorScheme_Light));
    PrKitPalette dark = prKitPaletteStudio(prKitThemeVariantFromColorScheme(PrAppColorScheme_Dark));
    CHECK_FALSE(prMemEquals(&light, &dark, sizeof light));
    prKitSetPalette(f.kit, &dark);
    CHECK(prMemEquals(&f.kit->theme.palette, &dark, sizeof dark));
    PrKitLook look = f.kit->looks[PrKitLookId_Count - 1];
    prKitSetPalette(f.kit, &light);
    CHECK(prMemEquals(&f.kit->theme.palette, &light, sizeof light));
    CHECK_FALSE(prMemEquals(&f.kit->looks[PrKitLookId_Count - 1], &look, sizeof look));
    // Studio's palette for a scheme is the palette of the scheme's variant.
    prKitSetStudioPalette(f.kit, PrAppColorScheme_Dark);
    CHECK(prMemEquals(&f.kit->theme.palette, &dark, sizeof dark));
}

TEST_CASE("a kit window takes its title bar and decoration from the window's frame") {
    PrAppFrame frame{
        .titleBar = {.height = 28},
        .backdrop = PrAppWindowBackdrop_Blur,
        .safeArea = {.top = 4, .left = 6},
    };
    struct StateWindow : PrAppWindow {};
    StateWindow window{};
    window.stateFn = [](const PrAppWindow*) -> PrAppWindowState { return PrAppWindowState_Maximized; };
    PrKitWindow kitWindow = prKitWindowFromAppFrame(&frame, &window, PrAppWindowDecoration_Custom);
    CHECK(kitWindow.titleBar.height == 28);
    CHECK(kitWindow.decoration == PrAppWindowDecoration_Custom);
    CHECK(kitWindow.maximized);
}
