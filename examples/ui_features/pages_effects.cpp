// The pages of effects.

#include "examples/ui_features/pages_effects.h"

#include "pr/count_of.h"
#include "pr/string.h"

#include "examples/ui_features/theme.h"

namespace ui_features {

namespace {

// A call that styles a sample's element at a strength from 0 to 1.
struct Filter {
    const char* name;
    void (*apply)(UiElement& e, float strength);
};

// A star, filled, in a view box of 24 units.
constexpr UiPathPart kStar[] = {{"M12 2l2.9 6.9 7.1.6-5.4 4.7 1.7 7.3L12 17.8 5.7 21.5l1.7-7.3L2 9.5l7.1-.6z", 0}};

// A scene to filter: a picture of tones, a star and a line of text.
void scene(UiBuilder& ui, UiElement& e) {
    e.w(160).h(96).flexCol().itemsCenter().justifyCenter().gap(2).rounded(8).bgLinear(135, kTones[4][1], kTones[1][1])
        .textColor(kPanel);
    UiPath star{.parts = kStar, .viewBox = PrVec2{24, 24}, .color = kTones[3][1]};
    ui.path(e, star).size(40);
    ui.div(e).textSm().bold().text("Picture");
}

// A backdrop to show a filter over: stripes of every tone, with text across them.
UiElement backdrop(UiBuilder& ui, PrLayoutNode parent) {
    UiElement b = ui.div(parent).relative().w(176).h(112).rounded(8).overflowHidden().flexRow();
    for (uint32_t i = 0; i < 6; ++i)
        ui.div(b).flex1().bg(kTones[i][1]);
    ui.div(b).absolute().insetX(0).top(28).textCenter().text3xl().black().textColor(kText).text("Behind");
    return b;
}

// The strengths of the filters' segments, from none to full.
constexpr float kStrengths[] = {0, 0.25f, 0.5f, 0.75f, 1};
constexpr PrStringView kStrengthNames[] = {"0", "0.25", "0.5", "0.75", "1"};

} // namespace

void pageShadows(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Shadows", "Shadows cast by a box, and inset into it.");

    struct Shadow {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Shadow kScale[] = {
        {".shadow2xs()", [](UiElement& e) { e.shadow2xs(); }}, {".shadowXs()", [](UiElement& e) { e.shadowXs(); }},
        {".shadowSm()", [](UiElement& e) { e.shadowSm(); }},   {".shadowMd()", [](UiElement& e) { e.shadowMd(); }},
        {".shadowLg()", [](UiElement& e) { e.shadowLg(); }},   {".shadowXl()", [](UiElement& e) { e.shadowXl(); }},
        {".shadow2xl()", [](UiElement& e) { e.shadow2xl(); }},
    };
    UiElement scale = samples(ui, section(ui, page, "Elevation"));
    for (const Shadow& sh : kScale) {
        UiElement s = sample(ui, scale, sh.code, 160, 120).bg(kPanel);
        UiElement e = ui.div(s).w(96).h(64).rounded(8).bg(kPanel);
        sh.apply(e);
    }

    static const Shadow kInset[] = {
        {".insetShadow2xs()", [](UiElement& e) { e.insetShadow2xs(); }},
        {".insetShadowXs()", [](UiElement& e) { e.insetShadowXs(); }},
        {".insetShadowSm()", [](UiElement& e) { e.insetShadowSm(); }},
        {".shadow(0, 2, 8, 0, c, true)", [](UiElement& e) { e.shadow(0, 2, 8, 0, prColorFromHexAlpha(0x00000040), true); }},
    };
    UiElement inset = samples(ui, section(ui, page, "Inset"));
    for (const Shadow& sh : kInset) {
        UiElement s = sample(ui, inset, sh.code, 200, 120).bg(kPanel);
        UiElement e = ui.div(s).w(96).h(64).rounded(8).bg(kStage);
        sh.apply(e);
    }

    static const Shadow kCustom[] = {
        {".shadowLg(c)", [](UiElement& e) { e.shadowLg(prColorFromHexAlpha(0x4f46e580)); }},
        {".shadowXl(c)", [](UiElement& e) { e.shadowXl(prColorFromHexAlpha(0xdb277766)); }},
        {".shadow(8, 8, 0, 0, c)", [](UiElement& e) { e.shadow(8, 8, 0, 0, kTones[0][3]); }},
        {".shadow(0, 0, 0, 4, c)", [](UiElement& e) { e.shadow(0, 0, 0, 4, kTones[2][1]); }},
        {
            "two .shadow() calls",
            [](UiElement& e) {
                e.shadow(-6, -6, 0, 0, kTones[1][1]).shadow(6, 6, 0, 0, kTones[4][1]);
            },
        },
        {".shadowMd().insetShadowSm()", [](UiElement& e) { e.shadowMd().insetShadowSm(); }},
    };
    UiElement custom = samples(ui, section(ui, page, "Colored and combined"));
    for (const Shadow& sh : kCustom) {
        UiElement s = sample(ui, custom, sh.code, 200, 120).bg(kPanel);
        UiElement e = ui.div(s).w(96).h(64).rounded(8).bg(kPanel).border(1).borderColor(kBorder);
        sh.apply(e);
    }
}

void pageBlending(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Opacity, blending and masks",
        "How much of an element shows, how it mixes with what is behind it, and masks of its alpha.");

    UiElement opacity = samples(ui, section(ui, page, "Opacity"));
    static const float kOpacities[] = {1, 0.75f, 0.5f, 0.25f, 0.1f};
    for (float o : kOpacities) {
        UiElement s = sample(ui, opacity, format(".opacity({})", o), 140, 96);
        box(ui, s, 0, "Text").w(80).h(56).opacity(o);
    }

    static const PrDrawBlendMode kModes[] = {
        PrDrawBlendMode_Normal,   PrDrawBlendMode_Multiply,   PrDrawBlendMode_Screen,     PrDrawBlendMode_Overlay,
        PrDrawBlendMode_Darken,   PrDrawBlendMode_Lighten,    PrDrawBlendMode_Difference, PrDrawBlendMode_Exclusion,
        PrDrawBlendMode_Hue,      PrDrawBlendMode_Saturation, PrDrawBlendMode_Color,      PrDrawBlendMode_Luminosity,
    };
    static const PrStringView kNames[] = {
        "Normal",     "Multiply",  "Screen", "Overlay",   "Darken",     "Lighten",
        "Difference", "Exclusion", "Hue",    "Saturation", "Color", "Luminosity",
    };
    UiElement blends = samples(ui, section(ui, page, "Blend mode"));
    for (uint32_t i = 0; i < countOf(kModes); ++i) {
        UiElement s = sample(ui, blends, format(".mixBlend({})", kNames[i]), 160, 112);
        UiElement under = ui.div(s).relative().w(120).h(80).rounded(6).bgLinear(90, kTones[4][1], kTones[3][1]);
        ui.div(under).absolute().top(12).start(28).size(56).roundedFull().bg(kTones[1][2]).mixBlend(kModes[i]);
    }
    UiElement s = sample(ui, blends, ".plusLighter()", 160, 112);
    UiElement under = ui.div(s).relative().w(120).h(80).rounded(6).bg(kTones[0][3]);
    ui.div(under).absolute().top(12).start(16).size(56).roundedFull().bg(kTones[5][2]).plusLighter();
    ui.div(under).absolute().top(12).start(48).size(56).roundedFull().bg(kTones[2][2]).plusLighter();

    UiElement isolation = samples(ui, section(ui, page, "Isolation"));
    for (uint32_t isolated = 0; isolated < 2; ++isolated) {
        s = sample(ui, isolation, isolated ? ".isolate()" : ".isolationAuto()", 220, 120);
        under = ui.div(s).w(180).h(88).rounded(6).bgLinear(90, kTones[4][1], kTones[3][1]).flexRow().itemsCenter()
            .justifyCenter();
        UiElement group = ui.div(under).flexRow().p(8).rounded(6).bg(prColorFromHexAlpha(0xffffff33));
        if (isolated)
            group.isolate();
        else
            group.isolationAuto();
        ui.div(group).size(40).roundedFull().bg(kTones[1][2]).mixBlend(PrDrawBlendMode_Multiply);
        ui.div(group).size(40).roundedFull().bg(kTones[0][2]).mixBlend(PrDrawBlendMode_Multiply).ms(-12);
    }

    static const UiColorStop kFade[] = {{prColorFromHex(0x000000), 0}, {prColorFromHexAlpha(0x00000000), 1}};
    static const UiColorStop kSpot[] = {
        {prColorFromHex(0x000000), 0}, {prColorFromHex(0x000000), 0.4f},
        {prColorFromHexAlpha(0x00000000), 0.7f},
    };
    static const UiColorStop kSweep[] = {{prColorFromHexAlpha(0x00000000), 0}, {prColorFromHex(0x000000), 1}};
    static const UiColorStop kLuma[] = {{prColorFromHex(0xffffff), 0}, {prColorFromHex(0x000000), 1}};
    struct Mask {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Mask kMasks[] = {
        {".maskLinear(90, fade)", [](UiElement& e) { e.maskLinear(90, kFade); }},
        {".maskLinear(180, fade)", [](UiElement& e) { e.maskLinear(180, kFade); }},
        {".maskRadial(spot)", [](UiElement& e) { e.maskRadial(kSpot); }},
        {".maskConic(0, sweep)", [](UiElement& e) { e.maskConic(0, kSweep); }},
        {".maskLuminance()", [](UiElement& e) { e.maskLinear(90, kLuma).maskLuminance(); }},
        {".maskAlpha()", [](UiElement& e) { e.maskLinear(90, kLuma).maskAlpha(); }},
        {
            ".maskSize(32, 32).maskRepeat()",
            [](UiElement& e) {
                e.maskRadial(kSpot).maskSize(32, 32).maskRepeat(PrLayoutBackgroundRepeat_Repeat,
                    PrLayoutBackgroundRepeat_Repeat);
            },
        },
        {
            ".maskNoRepeat().maskPosition()",
            [](UiElement& e) { e.maskRadial(kSpot).maskSize(64, 64).maskNoRepeat().maskPosition(uiPct(80), uiPct(50)); },
        },
        {".maskCover()", [](UiElement& e) { e.maskRadial(kSpot).maskCover().maskNoRepeat(); }},
        {".maskContain()", [](UiElement& e) { e.maskRadial(kSpot).maskContain().maskNoRepeat(); }},
        {".maskLayer()", [](UiElement& e) { e.maskLinear(90, kFade).maskLayer().maskRadial(kSpot); }},
        {
            ".maskComposite(Xor)",
            [](UiElement& e) { e.maskLinear(90, kFade).maskComposite(PrDrawComposite_Xor).maskLayer().maskRadial(kSpot); },
        },
        {
            ".maskComposite(DestinationIn)",
            [](UiElement& e) {
                e.maskLinear(90, kFade).maskComposite(PrDrawComposite_DestinationIn).maskLayer().maskRadial(kSpot);
            },
        },
    };
    static const Mask kGradientMasks[] = {
        {
            ".maskLinearTo(BottomRight, fade)",
            [](UiElement& e) { e.maskLinearTo(PrLayoutGradientCorner_BottomRight, kFade); },
        },
        {
            ".maskInterpolation(Oklab)",
            [](UiElement& e) { e.maskLinear(90, kFade).maskInterpolation(PrColorSpace_Oklab); },
        },
        {
            ".maskRadialShape(Circle, ClosestSide)",
            [](UiElement& e) {
                e.maskRadial(kSpot).maskRadialShape(PrLayoutRadialShape_Circle, PrLayoutRadialExtent_ClosestSide);
            },
        },
        {".maskRadialRadii(80, 24)", [](UiElement& e) { e.maskRadial(kSpot).maskRadialRadii(80, 24); }},
        {
            ".maskGradientCenter(25%, 50%)",
            [](UiElement& e) { e.maskRadial(kSpot).maskGradientCenter(uiPct(25), uiPct(50)); },
        },
        {".maskMatch()", [](UiElement& e) { e.maskLinear(90, kLuma).maskLuminance().maskMatch(); }},
        {
            ".maskOrigin(ContentBox).maskClip(ContentBox)",
            [](UiElement& e) {
                e.p(16).maskRadial(kSpot).maskOrigin(PrLayoutVisualBox_ContentBox)
                    .maskClip(PrLayoutVisualBox_ContentBox);
            },
        },
        {
            ".maskSize(48, 48).maskNoClip()",
            [](UiElement& e) { e.maskRadial(kSpot).maskSize(48, 48).maskNoRepeat().maskNoClip(); },
        },
    };
    UiElement masks = samples(ui, section(ui, page, "Mask"));
    for (const Mask& m : kMasks) {
        s = sample(ui, masks, m.code, 220, 112);
        UiElement e = ui.div(s).w(176).h(80);
        scene(ui, e);
        e.w(176).h(80);
        m.apply(e);
    }
    UiElement gradientMasks = samples(ui, section(ui, page, "Mask layers' gradients, boxes and images"));
    for (const Mask& m : kGradientMasks) {
        s = sample(ui, gradientMasks, m.code, 220, 112);
        UiElement e = ui.div(s).w(176).h(80);
        scene(ui, e);
        e.w(176).h(80);
        m.apply(e);
    }
    if (f.picture != nullptr) {
        s = sample(ui, gradientMasks, ".maskImage(picture).maskLuminance()", 220, 112);
        UiElement e = ui.div(s).w(176).h(80);
        scene(ui, e);
        e.w(176).h(80).maskImage(f.picture).maskLuminance().maskCover();
    }
}

void pageFilters(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Filters",
        "The filter functions over an element and what it holds, as one picture. Each sets its own amount, and they "
            "apply in a fixed order.");

    UiElement controls = section(ui, page, "Strength");
    segmented(ui, row(ui, controls), kStrengthNames, countOf(kStrengthNames), &f.strength);
    float t = kStrengths[f.strength];

    static const Filter kFilters[] = {
        {"blur", [](UiElement& e, float t) { e.blur(8 * t); }},
        {"brightness", [](UiElement& e, float t) { e.brightness(1 + t); }},
        {"contrast", [](UiElement& e, float t) { e.contrast(1 + 2 * t); }},
        {"grayscale", [](UiElement& e, float t) { e.grayscale(t); }},
        {"hueRotate", [](UiElement& e, float t) { e.hueRotate(180 * t); }},
        {"invert", [](UiElement& e, float t) { e.invert(t); }},
        {"saturate", [](UiElement& e, float t) { e.saturate(1 - t); }},
        {"sepia", [](UiElement& e, float t) { e.sepia(t); }},
        {"dropShadow", [](UiElement& e, float t) { e.dropShadow(0, 6 * t, 4 * t, prColorFromHexAlpha(0x000000a0)); }},
    };
    static const char* const kAmounts[] = {
        "8 * t", "1 + t", "1 + 2 * t", "t", "180 * t", "t", "1 - t", "t",
        "0, 6 * t, 4 * t, c",
    };
    UiElement functions = samples(ui, section(ui, page, "Functions"));
    for (uint32_t i = 0; i < countOf(kFilters); ++i) {
        UiElement s = sample(ui, functions, format(".{}({})", kFilters[i].name, kAmounts[i]), 200, 128);
        UiElement e = ui.div(s);
        kFilters[i].apply(e, t);
        scene(ui, e);
    }

    UiElement combined = samples(ui, section(ui, page, "Combined"));
    UiElement s = sample(ui, combined, ".sepia().hueRotate(90).saturate(2)", 260, 128);
    UiElement e = ui.div(s).sepia().hueRotate(90).saturate(2);
    scene(ui, e);
    s = sample(ui, combined, ".saturate(2).hueRotate(90).sepia()", 260, 128);
    e = ui.div(s).saturate(2).hueRotate(90).sepia();
    scene(ui, e);
    note(ui, combined, "The same three calls in another order give the same picture.");

    struct Drop {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Drop kDrops[] = {
        {".dropShadowXs()", [](UiElement& e) { e.dropShadowXs(); }},
        {".dropShadowSm()", [](UiElement& e) { e.dropShadowSm(); }},
        {".dropShadowMd()", [](UiElement& e) { e.dropShadowMd(); }},
        {".dropShadowLg()", [](UiElement& e) { e.dropShadowLg(); }},
        {".dropShadowXl()", [](UiElement& e) { e.dropShadowXl(); }},
        {".dropShadow2xl()", [](UiElement& e) { e.dropShadow2xl(); }},
        {".dropShadowLg(c)", [](UiElement& e) { e.dropShadowLg(prColorFromHexAlpha(0xdb2777a0)); }},
        {".dropShadow(4, 4, 0)", [](UiElement& e) { e.dropShadow(4, 4, 0).textColor(kTones[0][3]); }},
    };
    UiElement drops = samples(ui, section(ui, page, "Drop shadow"));
    for (const Drop& d : kDrops) {
        s = sample(ui, drops, d.code, 160, 112).bg(kPanel);
        UiPath star{.parts = kStar, .viewBox = PrVec2{24, 24}, .color = kTones[3][1]};
        UiElement p = ui.path(s, star).size(64);
        d.apply(p);
    }
}

void pageBackdrop(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Backdrop filters",
        "The filter functions over what shows behind an element, as frosted glass. Each sets its own amount, and "
            "they apply in a fixed order.");

    UiElement controls = section(ui, page, "Strength");
    segmented(ui, row(ui, controls), kStrengthNames, countOf(kStrengthNames), &f.strength);
    float t = kStrengths[f.strength];

    static const Filter kFilters[] = {
        {"backdropBlur", [](UiElement& e, float t) { e.backdropBlur(12 * t); }},
        {"backdropBrightness", [](UiElement& e, float t) { e.backdropBrightness(1 + t); }},
        {"backdropContrast", [](UiElement& e, float t) { e.backdropContrast(1 - 0.75f * t); }},
        {"backdropGrayscale", [](UiElement& e, float t) { e.backdropGrayscale(t); }},
        {"backdropHueRotate", [](UiElement& e, float t) { e.backdropHueRotate(180 * t); }},
        {"backdropInvert", [](UiElement& e, float t) { e.backdropInvert(t); }},
        {"backdropBlur(8).backdropOpacity", [](UiElement& e, float t) { e.backdropBlur(8).backdropOpacity(1 - t); }},
        {"backdropSaturate", [](UiElement& e, float t) { e.backdropSaturate(1 - t); }},
        {"backdropSepia", [](UiElement& e, float t) { e.backdropSepia(t); }},
    };
    static const char* const kAmounts[] = {
        "12 * t", "1 + t", "1 - 0.75 * t", "t", "180 * t", "t", "1 - t",
        "1 - t", "t",
    };
    UiElement functions = samples(ui, section(ui, page, "Functions"));
    for (uint32_t i = 0; i < countOf(kFilters); ++i) {
        UiElement s = sample(ui, functions, format(".{}({})", kFilters[i].name, kAmounts[i]), 220, 144);
        UiElement b = backdrop(ui, s);
        UiElement glass = ui.div(b).absolute().insetX(20).top(44).bottom(16).rounded(6).border(1)
            .borderColor(prColorFromHexAlpha(0xffffff80)).bg(prColorFromHexAlpha(0xffffff1a));
        kFilters[i].apply(glass, t);
    }
}

} // namespace ui_features
