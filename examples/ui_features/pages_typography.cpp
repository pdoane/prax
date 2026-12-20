// The pages of typography.

#include "examples/ui_features/pages_typography.h"

#include "pr/count_of.h"
#include "pr/font_set.h"
#include "pr/locale.h"
#include "pr/string.h"

#include "examples/ui_features/theme.h"

namespace ui_features {

namespace {

// A call that styles a sample's text.
struct Styled {
    const char* code;
    void (*apply)(UiElement& e);
};

// A line of the type specimen: its call in a narrow column, and text set as it says.
UiElement specimen(UiBuilder& ui, PrLayoutNode parent, PrStringView code) {
    UiElement line = ui.div(parent).flexRow().itemsBaseline().gap(16);
    ui_features::code(ui, line, code).w(200).shrink0();
    return ui.div(line).flex1().minW(0).truncate();
}

// Samples of text set as each call says, each on its own stage of `width` and `height`, with `text`.
void styled(UiBuilder& ui, PrLayoutNode parent, const Styled* calls, uint32_t count, PrStringView text,
        float width = 240, float height = 112) {
    for (uint32_t i = 0; i < count; ++i) {
        UiElement s = sample(ui, parent, calls[i].code, width, height);
        UiElement e = ui.div(s).wFull().textSm();
        calls[i].apply(e);
        e.text(text);
    }
}

} // namespace

void pageFonts(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Fonts",
        "The families that text is set in, its sizes, weights, widths and slants, the features that shaping applies, "
            "and its language.");

    UiElement families = section(ui, page, "Families");
    specimen(ui, families, ".fontSans()").fontSans().textXl().text(kSentence);
    specimen(ui, families, ".fontSerif()").fontSerif().textXl().text(kSentence);
    specimen(ui, families, ".fontMono()").fontMono().textXl().text(kSentence);

    struct Size {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Size kSizes[] = {
        {".textXs()", [](UiElement& e) { e.textXs(); }},     {".textSm()", [](UiElement& e) { e.textSm(); }},
        {".textBase()", [](UiElement& e) { e.textBase(); }}, {".textLg()", [](UiElement& e) { e.textLg(); }},
        {".textXl()", [](UiElement& e) { e.textXl(); }},     {".text2xl()", [](UiElement& e) { e.text2xl(); }},
        {".text3xl()", [](UiElement& e) { e.text3xl(); }},   {".text4xl()", [](UiElement& e) { e.text4xl(); }},
        {".text5xl()", [](UiElement& e) { e.text5xl(); }},   {".text6xl()", [](UiElement& e) { e.text6xl(); }},
        {".text7xl()", [](UiElement& e) { e.text7xl(); }},   {".text8xl()", [](UiElement& e) { e.text8xl(); }},
        {".text9xl()", [](UiElement& e) { e.text9xl(); }},
    };
    UiElement sizes = section(ui, page, "Sizes");
    for (const Size& size : kSizes) {
        UiElement e = specimen(ui, sizes, size.code);
        size.apply(e);
        e.text(kSentence);
    }

    static const Styled kWeights[] = {
        {".thin()", [](UiElement& e) { e.thin(); }},         {".extralight()", [](UiElement& e) { e.extralight(); }},
        {".light()", [](UiElement& e) { e.light(); }},       {".normal()", [](UiElement& e) { e.normal(); }},
        {".medium()", [](UiElement& e) { e.medium(); }},     {".semibold()", [](UiElement& e) { e.semibold(); }},
        {".bold()", [](UiElement& e) { e.bold(); }},         {".extrabold()", [](UiElement& e) { e.extrabold(); }},
        {".black()", [](UiElement& e) { e.black(); }},
    };
    UiElement weights = section(ui, page, "Weights");
    for (const Styled& w : kWeights) {
        UiElement e = specimen(ui, weights, w.code).text2xl();
        w.apply(e);
        e.text(kSentence);
    }

    static const Styled kSlants[] = {
        {".italic()", [](UiElement& e) { e.italic(); }},
        {".notItalic()", [](UiElement& e) { e.italic().notItalic(); }},
        {".fontSerif().italic()", [](UiElement& e) { e.fontSerif().italic(); }},
        {".fontStretch(75)", [](UiElement& e) { e.fontStretch(75); }},
        {".fontStretch(125)", [](UiElement& e) { e.fontStretch(125); }},
    };
    UiElement slants = section(ui, page, "Slant and width");
    for (const Styled& w : kSlants) {
        UiElement e = specimen(ui, slants, w.code).text2xl();
        w.apply(e);
        e.text(kSentence);
    }

    static const Styled kValues[] = {
        {
            ".font(prFontFamilyGeneric(Monospace))",
            [](UiElement& e) { e.font(prFontFamilyGeneric(PrFontGeneric_Monospace)); },
        },
        {".fontWeight(450)", [](UiElement& e) { e.fontWeight(450); }},
        {".fontWeight(720)", [](UiElement& e) { e.fontWeight(720); }},
        {".fontVariation(wght, 300)", [](UiElement& e) { e.fontVariation(PR_FONT_TAG('w', 'g', 'h', 't'), 300); }},
    };
    UiElement values = section(ui, page, "By value");
    for (const Styled& v : kValues) {
        UiElement e = specimen(ui, values, v.code).text2xl();
        v.apply(e);
        e.text(kSentence);
    }

    static const Styled kFeatures[] = {
        {".fontFeature(liga, 1)", [](UiElement& e) { e.fontFeature(PR_FONT_TAG('l', 'i', 'g', 'a'), 1); }},
        {".fontFeature(liga, 0)", [](UiElement& e) { e.fontFeature(PR_FONT_TAG('l', 'i', 'g', 'a'), 0); }},
        {".smallCaps()", [](UiElement& e) { e.smallCaps(); }},
        {".allSmallCaps()", [](UiElement& e) { e.allSmallCaps(); }},
        {".smallCaps().normalCaps()", [](UiElement& e) { e.smallCaps().normalCaps(); }},
        {".fontCaps(Titling)", [](UiElement& e) { e.fontCaps(PrTextCaps_Titling); }},
        {".fontPosition(Superscript)", [](UiElement& e) { e.fontPosition(PrTextVariantPosition_Superscript); }},
        {".fontPosition(Subscript)", [](UiElement& e) { e.fontPosition(PrTextVariantPosition_Subscript); }},
        {".kerning(Normal)", [](UiElement& e) { e.kerning(PrTextKerning_Normal); }},
        {".kerning(None)", [](UiElement& e) { e.kerning(PrTextKerning_None); }},
        {".fontSynthesis(SmallCaps)", [](UiElement& e) { e.smallCaps().fontSynthesis(PrTextSynthesisFlag_SmallCaps); }},
        {".fontSynthesis(0)", [](UiElement& e) { e.smallCaps().fontSynthesis(0); }},
    };
    UiElement features = section(ui, page, "Features");
    for (const Styled& v : kFeatures) {
        UiElement e = specimen(ui, features, v.code).text2xl().fontSerif();
        v.apply(e);
        e.text("Office affinity, AVATAR Wa To 2024");
    }

    UiElement languages = section(ui, page, "Language");
    specimen(ui, languages, ".lang(en).uppercase()").lang(prLocaleFromTag("en")).uppercase().text2xl()
        .text("istanbul, diyarbakır");
    specimen(ui, languages, ".lang(tr).uppercase()").lang(prLocaleFromTag("tr")).uppercase().text2xl()
        .text("istanbul, diyarbakır");
    note(ui, languages, "The language decides how case maps, here the dotted and dotless i of Turkish, as well as font "
        "fallback, shaping and hyphenation.");
}

void pageNumbers(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Numbers", "The glyphs that a font has for numbers, each choice independent of the others.");

    static const Styled kFigures[] = {
        {".normalNums()", [](UiElement& e) { e.normalNums(); }},
        {".liningNums()", [](UiElement& e) { e.liningNums(); }},
        {".oldstyleNums()", [](UiElement& e) { e.oldstyleNums(); }},
        {".proportionalNums()", [](UiElement& e) { e.proportionalNums(); }},
        {".tabularNums()", [](UiElement& e) { e.tabularNums(); }},
        {".slashedZero()", [](UiElement& e) { e.slashedZero(); }},
        {".ordinal()", [](UiElement& e) { e.ordinal(); }},
        {".diagonalFractions()", [](UiElement& e) { e.diagonalFractions(); }},
        {".stackedFractions()", [](UiElement& e) { e.stackedFractions(); }},
        {".tabularNums().slashedZero()", [](UiElement& e) { e.tabularNums().slashedZero(); }},
    };
    UiElement figures = section(ui, page, "Figures, spacing, fractions and ordinals");
    for (const Styled& n : kFigures) {
        UiElement e = specimen(ui, figures, n.code).text2xl().fontSerif();
        n.apply(e);
        e.text("1st 2nd 1/2 3/4 0123456789 $1,110.00");
    }

    UiElement table = section(ui, page, "Columns of figures");
    UiElement cols = row(ui, table).itemsStart().gap(32);
    static const PrStringView kAmounts[] = {"1,111.11", "8,000.00", "41.10", "777,777.77"};
    for (uint32_t tabular = 0; tabular < 2; ++tabular) {
        UiElement col = ui.div(cols).flexCol().gap(2).textLg();
        code(ui, col, tabular ? ".tabularNums()" : ".proportionalNums()");
        for (PrStringView amount : kAmounts) {
            UiElement e = ui.div(col).textEnd();
            if (tabular)
                e.tabularNums();
            else
                e.proportionalNums();
            e.text(amount);
        }
    }
}

void pageText(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Text", "The spacing of letters and lines, alignment, decoration, case and shadows.");

    static const Styled kTracking[] = {
        {".trackingTighter()", [](UiElement& e) { e.trackingTighter(); }},
        {".trackingTight()", [](UiElement& e) { e.trackingTight(); }},
        {".trackingNormal()", [](UiElement& e) { e.trackingNormal(); }},
        {".trackingWide()", [](UiElement& e) { e.trackingWide(); }},
        {".trackingWider()", [](UiElement& e) { e.trackingWider(); }},
        {".trackingWidest()", [](UiElement& e) { e.trackingWidest(); }},
        {".tracking(4)", [](UiElement& e) { e.tracking(4); }},
        {".trackingEm(-0.1f)", [](UiElement& e) { e.trackingEm(-0.1f); }},
    };
    UiElement tracking = section(ui, page, "Letter spacing");
    for (const Styled& t : kTracking) {
        UiElement e = specimen(ui, tracking, t.code).textXl();
        t.apply(e);
        e.text(kSentence);
    }

    static const Styled kLeading[] = {
        {".leadingNone()", [](UiElement& e) { e.leadingNone(); }},
        {".leadingTight()", [](UiElement& e) { e.leadingTight(); }},
        {".leadingSnug()", [](UiElement& e) { e.leadingSnug(); }},
        {".leadingNormal()", [](UiElement& e) { e.leadingNormal(); }},
        {".leadingRelaxed()", [](UiElement& e) { e.leadingRelaxed(); }},
        {".leadingLoose()", [](UiElement& e) { e.leadingLoose(); }},
        {".leading(28)", [](UiElement& e) { e.leading(28); }},
        {".leadingRelative(1.1f)", [](UiElement& e) { e.leadingRelative(1.1f); }},
    };
    static const Styled kWords[] = {
        {".wordSpacing(0)", [](UiElement& e) { e.wordSpacing(0); }},
        {".wordSpacing(12)", [](UiElement& e) { e.wordSpacing(12); }},
        {".wordSpacingEm(0.5f)", [](UiElement& e) { e.wordSpacingEm(0.5f); }},
        {".wordSpacing(-2)", [](UiElement& e) { e.wordSpacing(-2); }},
    };
    UiElement words = section(ui, page, "Word spacing");
    for (const Styled& w : kWords) {
        UiElement e = specimen(ui, words, w.code).textXl();
        w.apply(e);
        e.text(kSentence);
    }

    UiElement leading = samples(ui, section(ui, page, "Line height"));
    styled(ui, leading, kLeading, countOf(kLeading), kParagraph, 240, 200);

    static const Styled kAligns[] = {
        {".textStart()", [](UiElement& e) { e.textStart(); }},   {".textCenter()", [](UiElement& e) { e.textCenter(); }},
        {".textEnd()", [](UiElement& e) { e.textEnd(); }},       {".textJustify()", [](UiElement& e) { e.textJustify(); }},
        {".textLeft()", [](UiElement& e) { e.textLeft(); }},     {".textRight()", [](UiElement& e) { e.textRight(); }},
    };
    UiElement aligns = samples(ui, section(ui, page, "Alignment"));
    styled(ui, aligns, kAligns, countOf(kAligns), kParagraph, 240, 180);
    static const Styled kJustified[] = {
        {
            ".textJustify().textAlignLast(Center)",
            [](UiElement& e) { e.textJustify().textAlignLast(PrLayoutTextAlign_Center); },
        },
        {
            ".textJustify().textAlignLast(Justify)",
            [](UiElement& e) { e.textJustify().textAlignLast(PrLayoutTextAlign_Justify); },
        },
        {
            ".textJustify().textJustifyBy(InterCharacter)",
            [](UiElement& e) { e.textJustify().textJustifyBy(PrLayoutTextJustify_InterCharacter); },
        },
        {
            ".textJustify().textJustifyBy(None)",
            [](UiElement& e) { e.textJustify().textJustifyBy(PrLayoutTextJustify_None); },
        },
    };
    styled(ui, aligns, kJustified, countOf(kJustified), kParagraph, 240, 180);

    static const Styled kDecorations[] = {
        {".underline()", [](UiElement& e) { e.underline(); }},
        {".overline()", [](UiElement& e) { e.overline(); }},
        {".lineThrough()", [](UiElement& e) { e.lineThrough(); }},
        {".underline().noUnderline()", [](UiElement& e) { e.underline().noUnderline(); }},
        {".decorationDouble()", [](UiElement& e) { e.underline().decorationDouble(); }},
        {".decorationDotted()", [](UiElement& e) { e.underline().decorationDotted(); }},
        {".decorationDashed()", [](UiElement& e) { e.underline().decorationDashed(); }},
        {".decorationWavy()", [](UiElement& e) { e.underline().decorationWavy().decorationColor(kTones[5][2]); }},
        {
            ".decorationColor(c).decorationThickness(3)",
            [](UiElement& e) { e.underline().decorationColor(kTones[0][1]).decorationThickness(3); },
        },
        {".underlineOffset(6)", [](UiElement& e) { e.underline().underlineOffset(6); }},
        {
            ".decorationLine(Underline | Overline)",
            [](UiElement& e) {
                e.decorationLine(PrLayoutTextDecorationLine_Underline | PrLayoutTextDecorationLine_Overline);
            },
        },
        {".decorationWavy().decorationSolid()", [](UiElement& e) { e.underline().decorationWavy().decorationSolid(); }},
        {".decorationInset(8, 8)", [](UiElement& e) { e.underline().decorationThickness(2).decorationInset(8, 8); }},
    };
    UiElement decorations = samples(ui, section(ui, page, "Decoration"));
    styled(ui, decorations, kDecorations, countOf(kDecorations), "Decorated text", 240, 80);

    static const Styled kCases[] = {
        {".uppercase()", [](UiElement& e) { e.uppercase(); }},
        {".lowercase()", [](UiElement& e) { e.lowercase(); }},
        {".capitalize()", [](UiElement& e) { e.capitalize(); }},
        {".normalCase()", [](UiElement& e) { e.uppercase().normalCase(); }},
    };
    UiElement cases = samples(ui, section(ui, page, "Case"));
    styled(ui, cases, kCases, countOf(kCases), "The quick brown fox", 240, 80);

    UiElement indent = samples(ui, section(ui, page, "Indentation"));
    UiElement s = sample(ui, indent, ".indent(32)", 300, 140);
    ui.div(s).indent(32).textSm().text(kParagraph);
    s = sample(ui, indent, ".indent(-24).ps(24)", 300, 140);
    ui.div(s).indent(-24).ps(24).textSm().text(kParagraph);

    static const Styled kVertical[] = {
        {".alignBaseline()", [](UiElement& e) { e.alignBaseline(); }},
        {".alignTop()", [](UiElement& e) { e.alignTop(); }},
        {".alignMiddle()", [](UiElement& e) { e.alignMiddle(); }},
        {".alignBottom()", [](UiElement& e) { e.alignBottom(); }},
        {".alignTextTop()", [](UiElement& e) { e.alignTextTop(); }},
        {".alignTextBottom()", [](UiElement& e) { e.alignTextBottom(); }},
        {".alignSub()", [](UiElement& e) { e.alignSub(); }},
        {".alignSuper()", [](UiElement& e) { e.alignSuper(); }},
    };
    UiElement vertical = samples(ui, section(ui, page, "Vertical alignment"));
    for (const Styled& v : kVertical) {
        s = sample(ui, vertical, v.code, 200, 80);
        UiElement line = ui.div(s).text2xl();
        ui.span(line).text("Hx ");
        UiElement e = ui.span(line).textSm().bg(kTones[0][0]).textColor(kTones[0][3]).px(2);
        v.apply(e);
        e.text("aligned");
    }

    static const Styled kShadows[] = {
        {".textShadow2xs()", [](UiElement& e) { e.textShadow2xs(); }},
        {".textShadowXs()", [](UiElement& e) { e.textShadowXs(); }},
        {".textShadowSm()", [](UiElement& e) { e.textShadowSm(); }},
        {".textShadowMd()", [](UiElement& e) { e.textShadowMd(); }},
        {".textShadowLg()", [](UiElement& e) { e.textShadowLg(); }},
        {".textShadow(2, 2, 0, c)", [](UiElement& e) { e.textShadow(2, 2, 0, kTones[1][1]); }},
        {".textShadowLg(c)", [](UiElement& e) { e.textShadowLg(kTones[0][1]); }},
    };
    UiElement baselines = samples(ui, section(ui, page, "Baselines"));
    static const Styled kSources[] = {
        {".inlineBlock().baselineFirst()", [](UiElement& e) { e.baselineFirst(); }},
        {".inlineBlock().baselineLast()", [](UiElement& e) { e.baselineLast(); }},
    };
    for (const Styled& b : kSources) {
        s = sample(ui, baselines, b.code, 240, 112);
        UiElement line = ui.div(s).textLg();
        ui.span(line).text("Hx ");
        UiElement e = ui.div(line).inlineBlock().w(80).textXs().bg(kTones[0][0]).textColor(kTones[0][3]).px(2);
        b.apply(e);
        e.text("A block of three short lines");
    }
    static const Styled kDominant[] = {
        {".dominantBaseline(Alphabetic)", [](UiElement& e) { e.dominantBaseline(PrLayoutDominantBaseline_Alphabetic); }},
        {".dominantBaseline(Central)", [](UiElement& e) { e.dominantBaseline(PrLayoutDominantBaseline_Central); }},
        {".dominantBaseline(Hanging)", [](UiElement& e) { e.dominantBaseline(PrLayoutDominantBaseline_Hanging); }},
    };
    for (const Styled& b : kDominant) {
        s = sample(ui, baselines, b.code, 240, 112);
        UiElement line = ui.div(s).text2xl();
        b.apply(line);
        ui.span(line).text("Hx ");
        ui.span(line).textSm().bg(kTones[1][0]).text("small");
    }

    UiElement shadows = samples(ui, section(ui, page, "Shadow"));
    for (const Styled& t : kShadows) {
        s = sample(ui, shadows, t.code, 200, 80);
        UiElement e = ui.div(s).text3xl().bold();
        t.apply(e);
        e.text("Shadow");
    }

    static const Styled kColors[] = {
        {".textColor(c)", [](UiElement& e) { e.textColor(kTones[0][2]); }},
        {".textColor(c).bg(c)", [](UiElement& e) { e.textColor(kTones[1][3]).bg(kTones[1][0]).px(4); }},
        {
            ".bgClipText()",
            [](UiElement& e) {
                e.bgLinear(90, kTones[0][1], kTones[1][1]).bgClipText().textColor(prColorFromHexAlpha(0x00000000));
            },
        },
    };
    UiElement colors = samples(ui, section(ui, page, "Color"));
    for (const Styled& c : kColors) {
        s = sample(ui, colors, c.code, 240, 80);
        UiElement e = ui.div(s).text3xl().black();
        c.apply(e);
        e.text("Colored");
    }
}

void pageWrapping(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Wrapping", "How white space collapses, where lines break, and what shows of text that does not fit.");

    UiElement controls = section(ui, page, "Box");
    UiElement r = row(ui, controls);
    label(ui, r, "The width of each sample's text");
    static const PrStringView kWidths[] = {"120", "180", "240"};
    static const float kBoxes[] = {120, 180, 240};
    segmented(ui, r, kWidths, countOf(kWidths), &f.textWidth);
    float width = kBoxes[f.textWidth];

    // Each sample sets its text in a box of the chosen width, tinted so that what overflows shows.
    auto wrapped = [&](PrLayoutNode parent, const Styled* calls, uint32_t count, PrStringView text, float height) {
        for (uint32_t i = 0; i < count; ++i) {
            UiElement s = sample(ui, parent, calls[i].code, 280, height).itemsStart();
            UiElement e = ui.div(s).w(width).textSm().bg(kTones[4][0]).rounded(2);
            calls[i].apply(e);
            e.text(text);
        }
    };

    static const PrStringView kSpaces = "Text   with  runs   of spaces,\nand a line break, and a long line that goes on.";
    static const Styled kWhitespace[] = {
        {".whitespaceNormal()", [](UiElement& e) { e.whitespaceNormal(); }},
        {".whitespaceNowrap()", [](UiElement& e) { e.whitespaceNowrap(); }},
        {".whitespacePre()", [](UiElement& e) { e.whitespacePre(); }},
        {".whitespacePreLine()", [](UiElement& e) { e.whitespacePreLine(); }},
        {".whitespacePreWrap()", [](UiElement& e) { e.whitespacePreWrap(); }},
        {".whitespaceBreakSpaces()", [](UiElement& e) { e.whitespaceBreakSpaces(); }},
    };
    wrapped(samples(ui, section(ui, page, "White space")), kWhitespace, countOf(kWhitespace), kSpaces, 140);

    static const PrStringView kLong = "Supercalifragilisticexpialidocious, Donaudampfschifffahrtsgesellschaft, "
        "and https://example.com/a/very/long/path/to/a/resource.";
    static const Styled kBreaks[] = {
        {".breakNormal()", [](UiElement& e) { e.breakNormal(); }},
        {".breakAll()", [](UiElement& e) { e.breakAll(); }},
        {".breakKeep()", [](UiElement& e) { e.breakKeep(); }},
        {".wrapBreakWord()", [](UiElement& e) { e.wrapBreakWord(); }},
        {".wrapAnywhere()", [](UiElement& e) { e.wrapAnywhere(); }},
        {".wrapNormal()", [](UiElement& e) { e.wrapNormal(); }},
    };
    wrapped(samples(ui, section(ui, page, "Breaks within words")), kBreaks, countOf(kBreaks), kLong, 140);

    // A compound too long for its line, with soft hyphens (U+00AD) where it may break.
    static const PrStringView kHyphens = "The Donau\u00addampf\u00adschiff\u00adfahrts\u00adgesellschaft sails.";
    static const Styled kHyphenCalls[] = {
        {".hyphensNone()", [](UiElement& e) { e.hyphensNone(); }},
        {".hyphensManual()", [](UiElement& e) { e.hyphensManual(); }},
        {".hyphensAuto()", [](UiElement& e) { e.hyphensAuto(); }},
    };
    wrapped(samples(ui, section(ui, page, "Hyphens")), kHyphenCalls, countOf(kHyphenCalls), kHyphens, 120);

    static const Styled kBalance[] = {
        {".textWrap()", [](UiElement& e) { e.textWrap(); }},
        {".textNowrap()", [](UiElement& e) { e.textNowrap(); }},
        {".textBalance()", [](UiElement& e) { e.textBalance().textLg().semibold(); }},
        {".textPretty()", [](UiElement& e) { e.textPretty(); }},
    };
    // A sentence whose last line, as lines wrap greedily, holds one word.
    static const PrStringView kRiver = "The quick brown fox jumps over the lazy dog by the river.";
    wrapped(samples(ui, section(ui, page, "Balanced and pretty lines")), kBalance, countOf(kBalance), kRiver, 140);

    static const Styled kOverflow[] = {
        {".truncate()", [](UiElement& e) { e.truncate(); }},
        {".textEllipsis().overflowHidden()", [](UiElement& e) { e.textEllipsis().overflowHidden().whitespaceNowrap(); }},
        {".textClip().overflowHidden()", [](UiElement& e) { e.textClip().overflowHidden().whitespaceNowrap(); }},
        {".lineClamp(2)", [](UiElement& e) { e.lineClamp(2); }},
        {".lineClamp(3)", [](UiElement& e) { e.lineClamp(3); }},
        {".lineClampNone()", [](UiElement& e) { e.lineClamp(2).lineClampNone(); }},
    };
    wrapped(samples(ui, section(ui, page, "Truncation and clamping")), kOverflow, countOf(kOverflow), kParagraph, 180);

    static const Styled kFragments[] = {
        {".orphans(1).widows(1)", [](UiElement& e) { e.orphans(1).widows(1); }},
        {".orphans(3)", [](UiElement& e) { e.orphans(3); }},
        {".widows(3)", [](UiElement& e) { e.widows(3); }},
    };
    UiElement fragments = samples(ui, section(ui, page, "Lines at a column's break"));
    for (const Styled& c : kFragments) {
        UiElement s = sample(ui, fragments, c.code, 300, 160).itemsStart();
        // The paragraph runs past the second column into columns that overflow the container, which it clips.
        UiElement cols =
            ui.div(s).columns(2).gapX(16).h(120).columnFill(PrLayoutColumnFill_Auto).overflowClip().textXs();
        ui.div(cols).mb(8).text(kShort);
        UiElement e = ui.div(cols).bg(kTones[4][0]);
        c.apply(e);
        e.text(kParagraph);
    }
    note(ui, fragments, "Orphans are the fewest lines of a paragraph left at the end of a column, and widows the fewest "
        "carried to the start of the next.");
}

void pageWritingModes(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Writing modes",
        "Lines that run down the page, the orientation of the characters in them, and text whose direction differs "
            "from its paragraph's.");

    static const Styled kModes[] = {
        {".writingMode(HorizontalTb)", [](UiElement& e) { e.writingMode(PrLayoutWritingMode_HorizontalTb); }},
        {".writingMode(VerticalRl)", [](UiElement& e) { e.writingMode(PrLayoutWritingMode_VerticalRl); }},
        {".writingMode(VerticalLr)", [](UiElement& e) { e.writingMode(PrLayoutWritingMode_VerticalLr); }},
        {".writingMode(SidewaysRl)", [](UiElement& e) { e.writingMode(PrLayoutWritingMode_SidewaysRl); }},
        {".writingMode(SidewaysLr)", [](UiElement& e) { e.writingMode(PrLayoutWritingMode_SidewaysLr); }},
    };
    UiElement modes = samples(ui, section(ui, page, "Writing mode"));
    for (const Styled& m : kModes) {
        UiElement s = sample(ui, modes, m.code, 220, 180);
        UiElement e = ui.div(s).h(150).maxW(196).textSm().bg(kTones[4][0]).rounded(2).p(4);
        m.apply(e);
        e.text("Lines of text that run in the writing mode's direction.");
    }

    static const Styled kOrientations[] = {
        {".textOrientation(Mixed)", [](UiElement& e) { e.textOrientation(PrLayoutTextOrientation_Mixed); }},
        {".textOrientation(Upright)", [](UiElement& e) { e.textOrientation(PrLayoutTextOrientation_Upright); }},
        {".textOrientation(Sideways)", [](UiElement& e) { e.textOrientation(PrLayoutTextOrientation_Sideways); }},
    };
    UiElement orientations = samples(ui, section(ui, page, "Orientation, in .writingMode(VerticalRl)"));
    for (const Styled& o : kOrientations) {
        UiElement s = sample(ui, orientations, o.code, 220, 180);
        UiElement e = ui.div(s).h(150).writingMode(PrLayoutWritingMode_VerticalRl).textBase().bg(kTones[2][0])
            .rounded(2).p(4);
        o.apply(e);
        e.text("Text 2024");
    }

    // A Hebrew name inside English text, whose punctuation reorders with it unless it is isolated.
    static const Styled kBidi[] = {
        {".bidi(Normal)", [](UiElement& e) { e.bidi(PrTextBidi_Normal); }},
        {".bidiIsolate()", [](UiElement& e) { e.bidiIsolate(); }},
        {".bidi(BidiOverride).rtl()", [](UiElement& e) { e.bidi(PrTextBidi_BidiOverride).rtl(); }},
        {".bidi(Plaintext)", [](UiElement& e) { e.bidi(PrTextBidi_Plaintext); }},
    };
    UiElement bidi = samples(ui, section(ui, page, "Bidirectional text"));
    for (const Styled& b : kBidi) {
        UiElement s = sample(ui, bidi, b.code, 260, 96);
        UiElement line = ui.div(s).ltr().textBase();
        ui.span(line).text("The user ");
        UiElement e = ui.span(line).bg(kTones[3][0]);
        b.apply(e);
        e.text("\u05e9\u05dc\u05d5\u05dd 2");
        ui.span(line).text(" sent 3 files.");
    }
}

} // namespace ui_features
