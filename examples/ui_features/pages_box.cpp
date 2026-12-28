// The pages of the box.

#include "examples/ui_features/pages_box.h"

#include "pr/count_of.h"
#include "pr/string.h"

#include "examples/ui_features/theme.h"

namespace ui_features {

namespace {

// A call that styles a sample's element.
struct Styled {
    const char* code;
    void (*apply)(UiElement& e);
};

} // namespace

void pageSpacing(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Spacing",
        "Padding inside the border, margins outside it, and space between a container's children. Start and end "
            "follow the direction in the bar above.");

    static const Styled kPadding[] = {
        {".p(16)", [](UiElement& e) { e.p(16); }},
        {".px(24)", [](UiElement& e) { e.px(24); }},
        {".py(16)", [](UiElement& e) { e.py(16); }},
        {".ps(32)", [](UiElement& e) { e.ps(32); }},
        {".pe(32)", [](UiElement& e) { e.pe(32); }},
        {".pt(24)", [](UiElement& e) { e.pt(24); }},
        {".pl(32)", [](UiElement& e) { e.pl(32); }},
        {".pr(32)", [](UiElement& e) { e.pr(32); }},
    };
    UiElement padding = samples(ui, section(ui, page, "Padding"));
    for (const Styled& p : kPadding) {
        UiElement s = sample(ui, padding, p.code);
        UiElement outer = ui.div(s).bg(kTones[0][0]).border(1).borderDashed().borderColor(kTones[0][2]).rounded(4);
        p.apply(outer);
        box(ui, outer, 0, "content").px(6);
    }

    static const Styled kMargins[] = {
        {".m(12)", [](UiElement& e) { e.m(12); }},
        {".mx(24)", [](UiElement& e) { e.mx(24); }},
        {".my(12)", [](UiElement& e) { e.my(12); }},
        {".ms(32)", [](UiElement& e) { e.ms(32); }},
        {".me(32)", [](UiElement& e) { e.me(32); }},
        {".mt(-12)", [](UiElement& e) { e.mt(-12); }},
        {".ml(32)", [](UiElement& e) { e.ml(32); }},
        {".mxAuto()", [](UiElement& e) { e.mxAuto(); }},
    };
    UiElement margins = samples(ui, section(ui, page, "Margin"));
    for (const Styled& m : kMargins) {
        UiElement s = sample(ui, margins, m.code);
        UiElement outer = ui.div(s).wFull().flexCol().bg(kTones[3][0]).border(1).borderDashed()
            .borderColor(kTones[3][2]).rounded(4);
        UiElement b = box(ui, outer, 3, "box").w(64).selfStart();
        m.apply(b);
    }

    static const Styled kAutos[] = {
        {".mAuto()", [](UiElement& e) { e.mAuto(); }},
        {".myAuto()", [](UiElement& e) { e.myAuto(); }},
        {".msAuto()", [](UiElement& e) { e.msAuto(); }},
        {".meAuto()", [](UiElement& e) { e.meAuto(); }},
        {".mtAuto()", [](UiElement& e) { e.mtAuto(); }},
        {".mbAuto()", [](UiElement& e) { e.mbAuto(); }},
        {".mlAuto()", [](UiElement& e) { e.mlAuto(); }},
        {".mrAuto()", [](UiElement& e) { e.mrAuto(); }},
    };
    UiElement autos = samples(ui, section(ui, page, "Auto margins, in a flex row"));
    for (const Styled& m : kAutos) {
        UiElement s = sample(ui, autos, m.code);
        UiElement outer = ui.div(s).wFull().h(80).flexRow().bg(kTones[2][0]).border(1).borderDashed()
            .borderColor(kTones[2][2]).rounded(4);
        UiElement b = box(ui, outer, 2, "box").w(64);
        m.apply(b);
    }

    UiElement space = samples(ui, section(ui, page, "Space between children"));
    UiElement s = sample(ui, space, ".flexRow().spaceX(16)", 240);
    UiElement c = ui.div(s).flexRow().spaceX(16);
    for (uint32_t i = 0; i < 4; ++i)
        box(ui, c, i, format("{}", i + 1));
    s = sample(ui, space, ".spaceY(8)", 240, 160);
    c = ui.div(s).w(120).spaceY(8);
    for (uint32_t i = 0; i < 3; ++i)
        box(ui, c, i, format("{}", i + 1)).block().h(28);
    s = sample(ui, space, ".spaceX(-12)", 240);
    c = ui.div(s).flexRow().spaceX(-12);
    for (uint32_t i = 0; i < 5; ++i)
        box(ui, c, i, format("{}", i + 1)).size(40).roundedFull().border(3).borderColor(kPanel);
    note(ui, space, "Each child after the first takes the space as its margin on the start or the top; a child's own "
        "margin overrides it.");
}

void pageSizing(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Sizing", "Widths and heights: lengths, percentages, the sizes of content, and their limits.");

    UiElement controls = section(ui, page, "Container");
    UiElement r = row(ui, controls);
    label(ui, r, "The width of each sample's container");
    static const PrStringView kWidths[] = {"120", "200", "280"};
    static const float kContainers[] = {120, 200, 280};
    segmented(ui, r, kWidths, countOf(kWidths), &f.container);
    float width = kContainers[f.container];

    static const Styled kWidthCalls[] = {
        {".w(96)", [](UiElement& e) { e.w(96); }},
        {".w(uiPct(50))", [](UiElement& e) { e.w(uiPct(50)); }},
        {".wFull()", [](UiElement& e) { e.wFull(); }},
        {".wMin()", [](UiElement& e) { e.wMin(); }},
        {".wMax()", [](UiElement& e) { e.wMax(); }},
        {".wFit()", [](UiElement& e) { e.wFit(); }},
        {".minW(160)", [](UiElement& e) { e.w(48).minW(160); }},
        {".maxW(100)", [](UiElement& e) { e.wFull().maxW(100); }},
        {".w(48).wAuto()", [](UiElement& e) { e.w(48).wAuto(); }},
    };
    UiElement widths = samples(ui, section(ui, page, "Width"));
    for (const Styled& w : kWidthCalls) {
        UiElement s = sample(ui, widths, w.code, 300, 96);
        UiElement container = ui.div(s).w(width).py(4).border(1).borderDashed().borderColor(kGuide).rounded(4);
        UiElement b = tint(ui, container, 0, "Sized by its words").p(4).textXs();
        w.apply(b);
    }

    static const Styled kHeights[] = {
        {".h(48)", [](UiElement& e) { e.h(48); }},
        {".h(uiPct(50))", [](UiElement& e) { e.h(uiPct(50)); }},
        {".hFull()", [](UiElement& e) { e.hFull(); }},
        {".hFit()", [](UiElement& e) { e.hFit(); }},
        {".minH(64)", [](UiElement& e) { e.minH(64); }},
        {".maxH(32)", [](UiElement& e) { e.hFull().maxH(32); }},
        {".h(24).hAuto()", [](UiElement& e) { e.h(24).hAuto(); }},
        {".w(40).hMin()", [](UiElement& e) { e.w(40).hMin(); }},
        {".w(40).hMax()", [](UiElement& e) { e.w(40).hMax(); }},
    };
    UiElement heights = samples(ui, section(ui, page, "Height"));
    for (const Styled& h : kHeights) {
        UiElement s = sample(ui, heights, h.code, 160, 120);
        UiElement container = ui.div(s).h(88).w(96).border(1).borderDashed().borderColor(kGuide).rounded(4);
        UiElement b = tint(ui, container, 1, "box").p(4).textXs().overflowHidden();
        h.apply(b);
    }

    UiElement both = samples(ui, section(ui, page, "Both"));
    UiElement s = sample(ui, both, ".size(48)");
    box(ui, s, 2).size(48);
    s = sample(ui, both, ".sizeFull()");
    box(ui, s, 3).sizeFull();
    s = sample(ui, both, ".size(48).sizeAuto()");
    box(ui, s, 4, "auto").px(8).size(48).sizeAuto();
    s = sample(ui, both, ".intrinsicChars(12)", 300);
    ui.div(s).intrinsicChars(12).px(6).py(4).rounded(4).border(1).borderColor(kGuide).textSm().text("A field");
    s = sample(ui, both, ".maxW(uiContainer(UiSize_3xs))", 300);
    tint(ui, s, 4, kParagraph).p(4).textXs().maxW(uiContainer(UiSize_3xs));
}

} // namespace ui_features
