// The pages of decoration.

#include "examples/ui_features/pages_decoration.h"

#include "pr/count_of.h"
#include "pr/string.h"

#include "examples/ui_features/theme.h"

namespace ui_features {

namespace {

// Styles a clip sample: a fill under a dashed border, with padding between them.
UiElement& clipped(UiElement& e) {
    return e.bg(kTones[2][1]).p(12).border(8).borderDashed().borderColor(kTones[2][3]);
}

// A call that styles a sample's element.
struct Styled {
    const char* code;
    void (*apply)(UiElement& e);
};

// Samples of a box `width` by `height` px styled as each call says, on stages of `stageWidth`.
void styled(UiBuilder& ui, PrLayoutNode parent, const Styled* calls, uint32_t count, float width, float height,
        float stageWidth = 200) {
    for (uint32_t i = 0; i < count; ++i) {
        UiElement s = sample(ui, parent, calls[i].code, stageWidth, height + 32);
        UiElement e = ui.div(s).w(width).h(height);
        calls[i].apply(e);
    }
}

// The stops of a rainbow.
constexpr UiColorStop kRainbow[] = {
    {prColorFromHex(0xef4444)}, {prColorFromHex(0xf59e0b)}, {prColorFromHex(0x22c55e)},
    {prColorFromHex(0x3b82f6)}, {prColorFromHex(0xa855f7)},
};

// A layer that shows where it is placed and how it repeats: a small radial dot.
void dots(UiElement& e) {
    const UiColorStop stops[] = {{kTones[0][2], 0}, {kTones[0][2], 0.3f}, {kTones[0][0], 0.35f}};
    e.bgRadial(stops).bg(kTones[0][0]);
}

} // namespace

void pageBackgrounds(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Backgrounds",
        "A color under one layer, an image or a gradient, sized, placed, repeated and clipped.");

    static const Styled kColors[] = {
        {".bg(c)", [](UiElement& e) { e.bg(kTones[0][1]); }},
        {".bg(c with alpha)", [](UiElement& e) { e.bg(prColorFromHexAlpha(0x4f46e566)); }},
        {".bgLinear(135, a, b)", [](UiElement& e) { e.bgLinear(135, kTones[1][1], kTones[3][1]); }},
    };
    UiElement colors = samples(ui, section(ui, page, "Color"));
    styled(ui, colors, kColors, countOf(kColors), 120, 72);

    static const Styled kSizes[] = {
        {".bgSize(24, 24).bgRepeat()", [](UiElement& e) { dots(e); e.bgSize(24, 24).bgRepeat(); }},
        {".bgRepeatX()", [](UiElement& e) { dots(e); e.bgSize(24, 24).bgRepeatX(); }},
        {".bgRepeatY()", [](UiElement& e) { dots(e); e.bgSize(24, 24).bgRepeatY(); }},
        {".bgNoRepeat().bgCenter()", [](UiElement& e) { dots(e); e.bgSize(24, 24).bgNoRepeat().bgCenter(); }},
        {".bgRepeatRound()", [](UiElement& e) { dots(e); e.bgSize(28, 28).bgRepeatRound(); }},
        {".bgRepeatSpace()", [](UiElement& e) { dots(e); e.bgSize(28, 28).bgRepeatSpace(); }},
        {".bgCover()", [](UiElement& e) { dots(e); e.bgCover().bgNoRepeat(); }},
        {".bgContain()", [](UiElement& e) { dots(e); e.bgContain().bgNoRepeat().bgCenter(); }},
        {".bgAuto()", [](UiElement& e) { dots(e); e.bgAuto(); }},
    };
    if (f.picture != nullptr) {
        UiElement images = samples(ui, section(ui, page, "Image, of 160 by 100"));
        UiElement s = sample(ui, images, ".bgImage(picture)", 200, 120);
        ui.div(s).w(160).h(88).rounded(4).bgImage(f.picture);
        s = sample(ui, images, ".bgImage(picture).bgCover()", 200, 120);
        ui.div(s).w(88).h(88).rounded(4).bgImage(f.picture).bgCover().bgCenter();
        s = sample(ui, images, ".bgImage(picture).bgContain()", 200, 120);
        ui.div(s).w(160).h(88).rounded(4).bg(kTones[0][0]).bgImage(f.picture).bgContain().bgNoRepeat().bgCenter();
        s = sample(ui, images, ".bgImage(picture).bgSize(40, 25)", 200, 120);
        ui.div(s).w(160).h(88).rounded(4).bgImage(f.picture).bgSize(40, 25).bgRepeat();
    }

    UiElement sizes = section(ui, page, "Size and repeat");
    styled(ui, samples(ui, sizes), kSizes, countOf(kSizes), 160, 88);
    note(ui, sizes, "A gradient has no size of its own, so that cover, contain and auto each fill the box with it.");

    static const Styled kPositions[] = {
        {".bgTop()", [](UiElement& e) { dots(e); e.bgSize(32, 32).bgNoRepeat().bgTop(); }},
        {".bgBottom()", [](UiElement& e) { dots(e); e.bgSize(32, 32).bgNoRepeat().bgBottom(); }},
        {".bgLeft()", [](UiElement& e) { dots(e); e.bgSize(32, 32).bgNoRepeat().bgLeft(); }},
        {".bgRight()", [](UiElement& e) { dots(e); e.bgSize(32, 32).bgNoRepeat().bgRight(); }},
        {
            ".bgPosition(uiPct(25), 8)",
            [](UiElement& e) { dots(e); e.bgSize(32, 32).bgNoRepeat().bgPosition(uiPct(25), 8); },
        },
    };
    UiElement positions = samples(ui, section(ui, page, "Position"));
    styled(ui, positions, kPositions, countOf(kPositions), 160, 88);

    static const Styled kClips[] = {
        {
            ".bgClipBorder()",
            [](UiElement& e) { clipped(e).bgClipBorder(); },
        },
        {
            ".bgClipPadding()",
            [](UiElement& e) { clipped(e).bgClipPadding(); },
        },
        {
            ".bgClipContent()",
            [](UiElement& e) { clipped(e).bgClipContent(); },
        },
        {
            ".bgOriginBorder()",
            [](UiElement& e) {
                dots(e);
                e.bgSize(24, 24).p(12).border(8).borderDashed().borderColor(kTones[0][3]).bgOriginBorder();
            },
        },
        {
            ".bgOriginPadding()",
            [](UiElement& e) {
                dots(e);
                e.bgSize(24, 24).p(12).border(8).borderDashed().borderColor(kTones[0][3]).bgOriginPadding();
            },
        },
        {
            ".bgOriginContent()",
            [](UiElement& e) {
                dots(e);
                e.bgSize(24, 24).p(12).border(8).borderDashed().borderColor(kTones[0][3]).bgOriginContent();
            },
        },
    };
    UiElement clips = samples(ui, section(ui, page, "Clip and origin"));
    styled(ui, clips, kClips, countOf(kClips), 160, 88);

    UiElement attachment = samples(ui, section(ui, page, "Attachment"));
    static const char* const kAttachments[] = {".bgScroll()", ".bgLocal()", ".bgFixed()"};
    for (uint32_t i = 0; i < 3; ++i) {
        UiElement s = sample(ui, attachment, kAttachments[i], 200, 140);
        UiElement scroller = ui.div(s).w(uiFull()).h(116).overflowYScroll().rounded(4).p(8).textXs();
        dots(scroller);
        scroller.bgSize(24, 24);
        if (i == 0)
            scroller.bgScroll();
        else if (i == 1)
            scroller.bgLocal();
        else
            scroller.bgFixed();
        for (uint32_t para = 0; para < 2; ++para)
            ui.div(scroller).bg(prColorFromHexAlpha(0xffffffcc)).p(4).mb(8).text(kParagraph);
    }

    static const PrDrawBlendMode kBlends[] = {
        PrDrawBlendMode_Multiply, PrDrawBlendMode_Screen,
        PrDrawBlendMode_Overlay, PrDrawBlendMode_Difference,
        PrDrawBlendMode_Luminosity,
    };
    static const PrStringView kBlendNames[] = {"Multiply", "Screen", "Overlay", "Difference", "Luminosity"};
    UiElement blends = samples(ui, section(ui, page, "Blending of the layer with the color"));
    for (uint32_t i = 0; i < countOf(kBlends); ++i) {
        UiElement s = sample(ui, blends, format(".bgBlend({})", kBlendNames[i]), 200, 120);
        ui.div(s).w(160).h(88).bg(kTones[3][1]).bgLinear(90, kRainbow).bgBlend(kBlends[i]);
    }
}

void pageGradients(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Gradients", "Linear, radial and conic gradients, their stops, and how their colors mix.");

    static const UiColorStop kPlaced[] = {
        {kTones[0][1], 0}, {kTones[1][1], 0.2f}, {kTones[3][1], 0.8f},
        {kTones[2][1], 1},
    };
    static const UiColorStop kHard[] = {
        {kTones[0][1], 0}, {kTones[0][1], 0.5f}, {kTones[2][1], 0.5f},
        {kTones[2][1], 1},
    };
    static const Styled kLinear[] = {
        {".bgLinear(90, a, b)", [](UiElement& e) { e.bgLinear(90, kTones[0][1], kTones[1][1]); }},
        {".bgLinear(180, a, b)", [](UiElement& e) { e.bgLinear(180, kTones[0][1], kTones[1][1]); }},
        {".bgLinear(45, stops)", [](UiElement& e) { e.bgLinear(45, kRainbow); }},
        {".bgLinear(90, placed stops)", [](UiElement& e) { e.bgLinear(90, kPlaced); }},
        {".bgLinear(90, hard stops)", [](UiElement& e) { e.bgLinear(90, kHard); }},
    };
    UiElement linear = samples(ui, section(ui, page, "Linear"));
    styled(ui, linear, kLinear, countOf(kLinear), 160, 88);

    static const Styled kRadial[] = {
        {".bgRadial(inner, outer)", [](UiElement& e) { e.bgRadial(kTones[3][1], kTones[1][2]); }},
        {".bgRadial(stops)", [](UiElement& e) { e.bgRadial(kRainbow); }},
        {".bgConic(0, stops)", [](UiElement& e) { e.bgConic(0, kRainbow).roundedFull(); }},
        {".bgConic(90, hard stops)", [](UiElement& e) { e.bgConic(90, kHard).roundedFull(); }},
    };
    UiElement radial = samples(ui, section(ui, page, "Radial and conic"));
    styled(ui, radial, kRadial, countOf(kRadial), 88, 88);

    static const UiColorStop kHinted[] = {{kTones[0][1]}, uiHint(0.2f), {kTones[2][1]}};
    static const UiColorStop kStripes[] = {
        {kTones[1][1], 0}, {kTones[1][1], 0.05f}, {kTones[1][0], 0.05f},
        {kTones[1][0], 0.1f},
    };
    static const UiColorStop kGlow[] = {{prColorFromHexAlpha(0xffffffcc)}, {prColorFromHexAlpha(0xffffff00)}};
    static const Styled kShapes[] = {
        {".bgLinearTo(TopRight, stops)", [](UiElement& e) { e.bgLinearTo(PrLayoutGradientCorner_TopRight, kRainbow); }},
        {".bgLinear(90, hinted)", [](UiElement& e) { e.bgLinear(90, kHinted); }},
        {".bgLinear(45, stripes, true)", [](UiElement& e) { e.bgLinear(45, kStripes, true); }},
        {
            ".bgRadialShape(Circle, ClosestSide)",
            [](UiElement& e) {
                e.bgRadial(kRainbow).bgRadialShape(PrLayoutRadialShape_Circle, PrLayoutRadialExtent_ClosestSide);
            },
        },
        {
            ".bgRadialRadii(64, 24)",
            [](UiElement& e) { e.bgRadial(kRainbow).bgRadialRadii(64, 24); },
        },
        {
            ".bgGradientCenter(25%, 25%)",
            [](UiElement& e) { e.bgRadial(kRainbow).bgGradientCenter(uiPct(25), uiPct(25)); },
        },
        {
            ".bgLayer()",
            [](UiElement& e) {
                e.bgRadial(kGlow).bgGradientCenter(uiPct(30), uiPct(30)).bgLayer().bgLinear(135, kRainbow);
            },
        },
    };
    UiElement shapes = samples(ui, section(ui, page, "Corners, hints, repetition, shapes and layers"));
    styled(ui, shapes, kShapes, countOf(kShapes), 160, 88);

    struct Space {
        const char* name;
        PrColorSpace space;
        PrColorHueMethod hue;
    };
    static const Space kSpaces[] = {
        {"Srgb", PrColorSpace_Srgb, PrColorHueMethod_Shorter},
        {"SrgbLinear", PrColorSpace_SrgbLinear, PrColorHueMethod_Shorter},
        {"Oklab", PrColorSpace_Oklab, PrColorHueMethod_Shorter},
        {"Lab", PrColorSpace_Lab, PrColorHueMethod_Shorter},
        {"Oklch", PrColorSpace_Oklch, PrColorHueMethod_Shorter},
        {"Oklch, Longer", PrColorSpace_Oklch, PrColorHueMethod_Longer},
        {"Hsl", PrColorSpace_Hsl, PrColorHueMethod_Shorter},
        {"Hsl, Increasing", PrColorSpace_Hsl, PrColorHueMethod_Increasing},
    };
    UiElement spaces = section(ui, page, "Interpolation");
    note(ui, spaces, "Blue to yellow, mixed in each space.");
    for (const Space& sp : kSpaces) {
        UiElement line = ui.div(spaces).flexRow().itemsCenter().gap(16);
        code(ui, line, format(".bgInterpolation({})", sp.name)).w(260).shrink0();
        ui.div(line).flex1().h(32).rounded(4).bgLinear(90, prColorFromHex(0x0000ff), prColorFromHex(0xffff00))
            .bgInterpolation(sp.space, sp.hue);
    }
}

void pageBorders(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Borders",
        "Widths on every side, an axis or one side, and their colors and styles. Start and end follow the direction "
            "in the bar above.");

    static const Styled kWidths[] = {
        {".border()", [](UiElement& e) { e.border(); }},
        {".border(4)", [](UiElement& e) { e.border(4); }},
        {".borderX(4)", [](UiElement& e) { e.borderX(4); }},
        {".borderY(4)", [](UiElement& e) { e.borderY(4); }},
        {".borderS(6)", [](UiElement& e) { e.borderS(6); }},
        {".borderE(6)", [](UiElement& e) { e.borderE(6); }},
        {".borderT(6)", [](UiElement& e) { e.borderT(6); }},
        {".borderB(6)", [](UiElement& e) { e.borderB(6); }},
        {".borderL(6)", [](UiElement& e) { e.borderL(6); }},
        {".borderR(6)", [](UiElement& e) { e.borderR(6); }},
    };
    UiElement widths = samples(ui, section(ui, page, "Width"));
    for (const Styled& w : kWidths) {
        UiElement s = sample(ui, widths, w.code, 160, 104);
        UiElement e = ui.div(s).size(72).bg(kTones[0][0]).borderColor(kTones[0][2]);
        w.apply(e);
    }

    static const Styled kColors[] = {
        {".borderColor(c)", [](UiElement& e) { e.border(6).borderColor(kTones[1][2]); }},
        {
            ".borderColor(c, sides)",
            [](UiElement& e) {
                e.border(6).borderColor(kTones[0][2], PrUiSideFlag_Top).borderColor(kTones[1][2], PrUiSideFlag_End)
                    .borderColor(kTones[2][2], PrUiSideFlag_Bottom).borderColor(kTones[3][2], PrUiSideFlag_Start);
            },
        },
        {".borderWidth(sides, w)", [](UiElement& e) { e.borderWidth(PrUiSideFlag_Y, 8).borderColor(kTones[4][2]); }},
    };
    UiElement colors = samples(ui, section(ui, page, "Color"));
    for (const Styled& c : kColors) {
        UiElement s = sample(ui, colors, c.code, 200, 104);
        UiElement e = ui.div(s).size(72).bg(kStage);
        c.apply(e);
    }

    static const Styled kStyles[] = {
        {".borderSolid()", [](UiElement& e) { e.borderSolid(); }},
        {".borderDashed()", [](UiElement& e) { e.borderDashed(); }},
        {".borderDotted()", [](UiElement& e) { e.borderDotted(); }},
        {".borderDouble()", [](UiElement& e) { e.borderDouble(); }},
        {".borderHidden()", [](UiElement& e) { e.borderHidden(); }},
        {".borderNone()", [](UiElement& e) { e.borderNone(); }},
        {".borderStyle(Groove)", [](UiElement& e) { e.borderStyle(PrDrawBorderStyle_Groove); }},
        {".borderStyle(Ridge)", [](UiElement& e) { e.borderStyle(PrDrawBorderStyle_Ridge); }},
        {".borderStyle(Inset)", [](UiElement& e) { e.borderStyle(PrDrawBorderStyle_Inset); }},
        {".borderStyle(Outset)", [](UiElement& e) { e.borderStyle(PrDrawBorderStyle_Outset); }},
        {
            ".borderStyle(Dashed, Top)",
            [](UiElement& e) { e.borderStyle(PrDrawBorderStyle_Dashed, PrUiSideFlag_Top); },
        },
    };
    UiElement styles = samples(ui, section(ui, page, "Style"));
    for (const Styled& st : kStyles) {
        UiElement s = sample(ui, styles, st.code, 160, 104);
        UiElement e = ui.div(s).size(72).border(6).borderColor(kTones[2][2]).bg(kTones[2][0]);
        st.apply(e);
    }
}

void pageRadii(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Radii",
        "The scale of corner radii, and radii on sides and on corners. Start and end follow the direction in the bar above.");

    static const Styled kScale[] = {
        {".roundedNone()", [](UiElement& e) { e.roundedNone(); }},
        {".roundedXs()", [](UiElement& e) { e.roundedXs(); }},
        {".roundedSm()", [](UiElement& e) { e.roundedSm(); }},
        {".roundedMd()", [](UiElement& e) { e.roundedMd(); }},
        {".roundedLg()", [](UiElement& e) { e.roundedLg(); }},
        {".roundedXl()", [](UiElement& e) { e.roundedXl(); }},
        {".rounded2xl()", [](UiElement& e) { e.rounded2xl(); }},
        {".rounded3xl()", [](UiElement& e) { e.rounded3xl(); }},
        {".rounded4xl()", [](UiElement& e) { e.rounded4xl(); }},
        {".roundedFull()", [](UiElement& e) { e.roundedFull(); }},
    };
    UiElement scale = samples(ui, section(ui, page, "Scale"));
    for (const Styled& r : kScale) {
        UiElement s = sample(ui, scale, r.code, 140, 112);
        UiElement e = ui.div(s).w(96).h(72).bg(kTones[0][1]);
        r.apply(e);
    }

    static const Styled kSides[] = {
        {".roundedS(24)", [](UiElement& e) { e.roundedS(24); }},
        {".roundedE(24)", [](UiElement& e) { e.roundedE(24); }},
        {".roundedT(24)", [](UiElement& e) { e.roundedT(24); }},
        {".roundedB(24)", [](UiElement& e) { e.roundedB(24); }},
        {".roundedL(24)", [](UiElement& e) { e.roundedL(24); }},
        {".roundedR(24)", [](UiElement& e) { e.roundedR(24); }},
        {".roundedSs(24)", [](UiElement& e) { e.roundedSs(24); }},
        {".roundedSe(24)", [](UiElement& e) { e.roundedSe(24); }},
        {".roundedEe(24)", [](UiElement& e) { e.roundedEe(24); }},
        {".roundedEs(24)", [](UiElement& e) { e.roundedEs(24); }},
        {".roundedTl(24)", [](UiElement& e) { e.roundedTl(24); }},
        {".roundedTr(24)", [](UiElement& e) { e.roundedTr(24); }},
        {".roundedBr(24)", [](UiElement& e) { e.roundedBr(24); }},
        {".roundedBl(24)", [](UiElement& e) { e.roundedBl(24); }},
        {
            ".roundedOn(corners, 24)",
            [](UiElement& e) { e.roundedOn(PrUiCornerFlag_TopLeft | PrUiCornerFlag_BottomRight, 24); },
        },
    };
    UiElement sides = samples(ui, section(ui, page, "Sides and corners"));
    for (const Styled& r : kSides) {
        UiElement s = sample(ui, sides, r.code, 140, 112);
        UiElement e = ui.div(s).w(96).h(72).bg(kTones[1][1]);
        r.apply(e);
    }

    static const Styled kShapes[] = {
        {".cornerShape(1)", [](UiElement& e) { e.cornerShape(1); }},
        {".cornerSquircle()", [](UiElement& e) { e.cornerSquircle(); }},
        {".cornerBevel()", [](UiElement& e) { e.cornerBevel(); }},
        {".cornerShape(-1)", [](UiElement& e) { e.cornerShape(-1); }},
        {".cornerShape(0, Top)", [](UiElement& e) { e.cornerShape(0, PrUiCornerFlag_Top); }},
    };
    UiElement shapes = samples(ui, section(ui, page, "Corner shape, within rounded(24)"));
    for (const Styled& r : kShapes) {
        UiElement s = sample(ui, shapes, r.code, 140, 112);
        UiElement e = ui.div(s).w(96).h(72).bg(kTones[3][1]).rounded(24);
        r.apply(e);
    }
}

void pageOutlines(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Outlines, rings and dividers",
        "Lines around a box that take no room, and borders between a container's children.");

    static const Styled kOutlines[] = {
        {".outline(2, c)", [](UiElement& e) { e.outline(2, kTones[0][2]); }},
        {".outline(2, c, 4)", [](UiElement& e) { e.outline(2, kTones[0][2], 4); }},
        {
            ".outlineStyle(Dashed)",
            [](UiElement& e) { e.outline(2, kTones[1][2], 3).outlineStyle(PrDrawBorderStyle_Dashed); },
        },
        {
            ".outlineStyle(Dotted)",
            [](UiElement& e) { e.outline(3, kTones[2][2], 3).outlineStyle(PrDrawBorderStyle_Dotted); },
        },
        {
            ".outlineStyle(Double)",
            [](UiElement& e) { e.outline(6, kTones[3][2], 2).outlineStyle(PrDrawBorderStyle_Double); },
        },
        {".outlineNone()", [](UiElement& e) { e.outline(2, kTones[0][2]).outlineNone(); }},
    };
    UiElement outlines = samples(ui, section(ui, page, "Outline"));
    for (const Styled& o : kOutlines) {
        UiElement s = sample(ui, outlines, o.code, 180, 104);
        UiElement e = ui.div(s).w(96).h(56).rounded(6).bg(kTones[0][0]);
        o.apply(e);
    }

    static const Styled kRings[] = {
        {".ring(2, c)", [](UiElement& e) { e.ring(2, kTones[0][2]); }},
        {".ring(4, c)", [](UiElement& e) { e.ring(4, kTones[1][1]); }},
        {".ring(2, c, 2, white)", [](UiElement& e) { e.ring(2, kTones[2][2], 2, kPanel); }},
        {".ring(2, c, 4, tint)", [](UiElement& e) { e.ring(2, kTones[3][2], 4, kTones[3][0]); }},
        {".insetRing(2, c)", [](UiElement& e) { e.insetRing(2, kTones[4][2]); }},
    };
    UiElement rings = samples(ui, section(ui, page, "Ring"));
    for (const Styled& r : kRings) {
        UiElement s = sample(ui, rings, r.code, 180, 104);
        UiElement e = ui.div(s).w(96).h(56).rounded(8).bg(kTones[4][0]);
        r.apply(e);
    }

    UiElement divide = samples(ui, section(ui, page, "Between children"));
    UiElement s = sample(ui, divide, ".divideY().divideColor(c)", 240, 160);
    UiElement list = ui.div(s).w(200).flexCol().divideY().divideColor(kBorder).bg(kPanel).rounded(6).border(1)
        .borderColor(kBorder).textSm();
    static const PrStringView kMail[] = {"Inbox", "Drafts", "Sent"};
    for (PrStringView item : kMail)
        ui.div(list).px(10).py(6).text(item);
    s = sample(ui, divide, ".divideX(2)", 240, 160);
    UiElement r = ui.div(s).flexRow().divideX(2).divideColor(kTones[0][1]).textSm();
    static const PrStringView kSpans[] = {"Day", "Week", "Month"};
    for (PrStringView item : kSpans)
        ui.div(r).px(10).py(4).text(item);
    s = sample(ui, divide, ".divideY(2).divideStyle(Dashed)", 240, 160);
    list = ui.div(s).w(200).flexCol().divideY(2).divideStyle(PrDrawBorderStyle_Dashed).divideColor(kTones[1][1]) .textSm();
    static const PrStringView kCounts[] = {"One", "Two", "Three"};
    for (PrStringView item : kCounts)
        ui.div(list).px(10).py(6).text(item);
}

} // namespace ui_features
