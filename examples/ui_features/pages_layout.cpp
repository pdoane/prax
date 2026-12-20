// The pages of layout.

#include "examples/ui_features/pages_layout.h"

#include "pr/count_of.h"
#include "pr/string.h"

#include "examples/ui_features/theme.h"

namespace ui_features {

namespace {

// A box that fills the stage's width, in which a sample lays its boxes out as it says, outlined by dashes.
UiElement frame(UiBuilder& ui, PrLayoutNode stage) {
    return ui.div(stage).wFull().border(1).borderDashed().borderColor(kGuide).rounded(4).p(4);
}

// Three boxes, A to C, in the tones of each.
void three(UiBuilder& ui, PrLayoutNode parent) {
    box(ui, parent, 0, "A");
    box(ui, parent, 1, "B");
    box(ui, parent, 2, "C");
}

// A table of three rows of `columns` cells, the first a row of heads, each cell a little padded and bordered.
void cells(UiBuilder& ui, PrLayoutNode table, uint32_t columns) {
    static const PrStringView kHeads[] = {"Name", "Kind", "Size", "Changed"};
    static const PrStringView kRows[][4] = {
        {"index.html", "Page", "4 KB", "Today"},
        {"photograph of the harbor at dusk.jpg", "Image", "2.1 MB", "Yesterday"},
    };
    UiElement head = ui.div(table).tableHeaderGroup();
    UiElement top = ui.div(head).tableRow();
    for (uint32_t c = 0; c < columns; ++c)
        ui.div(top).tableCell().px(8).py(4).border(1).borderColor(kTones[0][2]).bg(kTones[0][0]).semibold()
            .text(kHeads[c]);
    UiElement body = ui.div(table).tableRowGroup();
    for (const PrStringView(&line)[4] : kRows) {
        UiElement tr = ui.div(body).tableRow();
        for (uint32_t c = 0; c < columns; ++c)
            ui.div(tr).tableCell().px(8).py(4).border(1).borderColor(kTones[0][1]).text(line[c]);
    }
}

} // namespace

void pageDisplay(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Display",
        "The box that an element makes, inside and out, what its sizes include, its ratio, and how a replaced element "
            "fits its content.");

    UiElement outer = samples(ui, section(ui, page, "Outer display"));
    UiElement s = frame(ui, sample(ui, outer, ".block()", 200, 140)).textSm();
    for (uint32_t i = 0; i < 3; ++i)
        tint(ui, s, i, "Block").block().px(6).py(2).mb(2);
    s = frame(ui, sample(ui, outer, ".inlineBlock()", 200, 140)).textSm();
    ui.span(s).text("Text before ");
    tint(ui, s, 1, "inline-block").inlineBlock().px(6).py(4);
    ui.span(s).text(" and after it, wrapping.");
    s = frame(ui, sample(ui, outer, ".inlineBox()", 200, 140)).textSm();
    ui.span(s).text("Text before ");
    tint(ui, s, 2, "an inline box that wraps across lines").inlineBox().px(4);
    ui.span(s).text(" after.");
    s = frame(ui, sample(ui, outer, ".flowRoot()", 200, 140)).textSm();
    UiElement root = ui.div(s).flowRoot().bg(kTones[4][0]).rounded(4);
    box(ui, root, 4).floatStart().size(48).m(4);
    ui.div(root).px(4).text("Holds its float.");
    s = frame(ui, sample(ui, outer, ".hidden()", 200, 140)).flexRow().gap(4);
    box(ui, s, 0, "A").flex1();
    box(ui, s, 1, "B").flex1().hidden();
    box(ui, s, 2, "C").flex1();
    s = frame(ui, sample(ui, outer, ".contents()", 200, 140)).flexRow().gap(4);
    box(ui, s, 0, "A").flex1();
    UiElement wrapper = ui.div(s).contents().p(8).bg(kTones[5][0]);
    box(ui, wrapper, 1, "B").flex1();
    box(ui, wrapper, 2, "C").flex1();
    s = frame(ui, sample(ui, outer, ".display(PrLayoutDisplay_Block)", 200, 140)).textSm();
    ui.span(s).display(PrLayoutDisplay_Block).text("A span made a block,");
    ui.span(s).text(" then inline text.");

    UiElement inner = samples(ui, section(ui, page, "Inner display"));
    s = frame(ui, sample(ui, inner, ".flex()")).flex().gap(4);
    three(ui, s);
    s = frame(ui, sample(ui, inner, ".inlineFlex()")).textSm();
    ui.span(s).text("Before ");
    UiElement in = ui.div(s).inlineFlex().gap(2);
    box(ui, in, 0, "A");
    box(ui, in, 1, "B");
    ui.span(s).text(" after.");
    s = frame(ui, sample(ui, inner, ".grid().gridCols(3)")).grid().gridCols(3).gap(4);
    for (uint32_t i = 0; i < 6; ++i)
        box(ui, s, i);
    s = frame(ui, sample(ui, inner, ".inlineGrid()")).textSm();
    ui.span(s).text("Before ");
    in = ui.div(s).inlineGrid().gridCols(2).gap(2);
    for (uint32_t i = 0; i < 4; ++i)
        box(ui, in, i).size(14).minW(0).minH(0);
    ui.span(s).text(" after.");

    UiElement sizing = samples(ui, section(ui, page, "Box sizing"));
    s = sample(ui, sizing, ".w(120).p(12).border(6).boxBorder()");
    tint(ui, s, 0, "120 px").boxBorder().w(120).p(12).border(6).borderColor(kTones[0][2]);
    s = sample(ui, sizing, ".w(120).p(12).border(6).boxContent()");
    tint(ui, s, 1, "156 px").boxContent().w(120).p(12).border(6).borderColor(kTones[1][2]);

    UiElement ratio = samples(ui, section(ui, page, "Aspect ratio"));
    s = sample(ui, ratio, ".aspectSquare()", 200, 140);
    box(ui, s, 0, "1 / 1").h(96).aspectSquare();
    s = sample(ui, ratio, ".aspectVideo()", 200, 140);
    box(ui, s, 1, "16 / 9").w(160).aspectVideo();
    s = sample(ui, ratio, ".aspectRatio(0.75f)", 200, 140);
    box(ui, s, 2, "3 / 4").h(112).aspectRatio(0.75f);
    s = sample(ui, ratio, ".aspectAuto()", 200, 140);
    box(ui, s, 3, "auto").px(12).py(8).aspectAuto();
    note(ui, ratio, ".contents() makes no box of its own, so its children are the flex items; its padding and "
        "background do not show.");

    if (f.picture == nullptr)
        return;
    struct Fitted {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Fitted kFits[] = {
        {".objectFill()", [](UiElement& e) { e.objectFill(); }},
        {".objectContain()", [](UiElement& e) { e.objectContain(); }},
        {".objectCover()", [](UiElement& e) { e.objectCover(); }},
        {".objectNone()", [](UiElement& e) { e.objectNone(); }},
        {".objectScaleDown()", [](UiElement& e) { e.objectScaleDown(); }},
    };
    UiElement fits = samples(ui, section(ui, page, "Object fit, of a picture of 160 by 100"));
    for (const Fitted& fit : kFits) {
        s = sample(ui, fits, fit.code, 160, 120);
        UiElement image = ui.image(s, UiImage{.source = f.picture}).size(96).bg(kTones[0][0]).rounded(4);
        fit.apply(image);
    }
    static const Fitted kPositions[] = {
        {".objectCover().objectCenter()", [](UiElement& e) { e.objectCover().objectCenter(); }},
        {".objectCover().objectLeft()", [](UiElement& e) { e.objectCover().objectLeft(); }},
        {".objectCover().objectRight()", [](UiElement& e) { e.objectCover().objectRight(); }},
        {".objectContain().objectTop()", [](UiElement& e) { e.objectContain().objectTop(); }},
        {".objectContain().objectBottom()", [](UiElement& e) { e.objectContain().objectBottom(); }},
        {".objectNone().objectPosition(0, 0)", [](UiElement& e) { e.objectNone().objectPosition(0, 0); }},
    };
    UiElement positions = samples(ui, section(ui, page, "Object position"));
    for (const Fitted& at : kPositions) {
        s = sample(ui, positions, at.code, 220, 120);
        UiElement image = ui.image(s, UiImage{.source = f.picture}).w(64).h(96).bg(kTones[0][0]).rounded(4);
        at.apply(image);
    }
}

void pagePosition(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Position",
        "Boxes offset from where they would be, placed against their container, or stuck while their scroller moves. "
            "Start and end follow the direction in the bar above.");

    struct Placed {
        const char* code;
        void (*place)(UiElement& e);
    };
    static const Placed kPlaced[] = {
        {".absolute().top(8).start(8)", [](UiElement& e) { e.top(8).start(8); }},
        {".absolute().top(8).end(8)", [](UiElement& e) { e.top(8).end(8); }},
        {".absolute().bottom(8).left(8)", [](UiElement& e) { e.bottom(8).left(8); }},
        {".absolute().bottom(8).right(8)", [](UiElement& e) { e.bottom(8).right(8); }},
        {".absolute().insetX(0).bottom(0)", [](UiElement& e) { e.insetX(0).bottom(0).h(24); }},
        {".absolute().insetY(8).start(8)", [](UiElement& e) { e.insetY(8).start(8).w(24); }},
        {".absolute().inset(20)", [](UiElement& e) { e.inset(20); }},
    };
    UiElement placed = samples(ui, section(ui, page, "Absolute, in a relative container"));
    uint32_t tone = 0;
    for (const Placed& p : kPlaced) {
        UiElement s = sample(ui, placed, p.code);
        UiElement c = ui.div(s).relative().w(uiFull()).h(88).rounded(4).bg(kTones[tone][0]);
        UiElement e = box(ui, c, tone).absolute();
        p.place(e);
        tone = (tone + 1) % 6;
    }

    UiElement offsets = samples(ui, section(ui, page, "Relative and static"));
    UiElement s = sample(ui, offsets, ".relative().top(12).start(24)");
    UiElement l = ui.div(s).flexRow().gap(4);
    box(ui, l, 0, "A");
    box(ui, l, 1, "B").relative().top(12).start(24);
    box(ui, l, 2, "C");
    s = sample(ui, offsets, ".positionStatic().top(12)");
    l = ui.div(s).flexRow().gap(4);
    box(ui, l, 0, "A");
    box(ui, l, 1, "B").positionStatic().top(12);
    box(ui, l, 2, "C");

    UiElement stacking = samples(ui, section(ui, page, "Stacking"));
    s = sample(ui, stacking, ".z(n)", 200, 120);
    UiElement c = ui.div(s).relative().w(120).h(80);
    static const int32_t kLevels[] = {3, 1, 2};
    for (uint32_t i = 0; i < 3; ++i)
        box(ui, c, i, format("z {}", kLevels[i])).absolute().size(56).top(float(i * 12)).start(float(i * 28))
            .z(kLevels[i]).border(2).borderColor(kPanel);

    UiElement sticky = samples(ui, section(ui, page, "Sticky"));
    s = sample(ui, sticky, ".sticky().top(0)", 240, 180);
    UiElement scroller = ui.div(s).w(uiFull()).h(156).overflowYScroll().rounded(4).bg(kPanel).textSm();
    for (uint32_t group = 0; group < 4; ++group) {
        ui.div(scroller).sticky().top(0).px(8).py(4).bg(kTones[group][1]).textColor(kPanel).semibold()
            .text(format("Group {}", group + 1));
        for (uint32_t item = 0; item < 4; ++item)
            ui.div(scroller).px(8).py(4).text(format("Item {}", item + 1));
    }
    note(ui, sticky, "Fixed boxes (.fixed()) place against the viewport, and so are not shown on a stage.");
}

void pageOverflow(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Overflow and visibility", "What shows of content larger than its box, and boxes that do not.");

    struct Mode {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Mode kModes[] = {
        {".overflowVisible()", [](UiElement& e) { e.overflowVisible(); }},
        {".overflowHidden()", [](UiElement& e) { e.overflowHidden(); }},
        {".overflowClip()", [](UiElement& e) { e.overflowClip(); }},
        {".overflowScroll()", [](UiElement& e) { e.overflowScroll(); }},
        {".overflowAuto()", [](UiElement& e) { e.overflowAuto(); }},
        {".overflowYScroll()", [](UiElement& e) { e.overflowYScroll(); }},
        {".overflowXAuto()", [](UiElement& e) { e.overflowXAuto().whitespaceNowrap(); }},
        {".overflow(Clip, Scroll)", [](UiElement& e) { e.overflow(PrLayoutOverflow_Clip, PrLayoutOverflow_Scroll); }},
    };
    UiElement modes = samples(ui, section(ui, page, "Overflow"));
    for (const Mode& m : kModes) {
        UiElement s = sample(ui, modes, m.code, 200, 140).itemsStart();
        UiElement e = tint(ui, s, 4, kShort).w(150).h(48).p(6).textXs();
        m.apply(e);
    }

    UiElement over = samples(ui, section(ui, page, "Overscroll"));
    static const PrStringView kOverscrolls[] = {"Auto", "Contain", "None"};
    for (uint32_t i = 0; i < countOf(kOverscrolls); ++i) {
        UiElement s = sample(ui, over, format(".overscroll({})", kOverscrolls[i]), 200, 140);
        UiElement outer = ui.div(s).w(uiFull()).h(116).overflowYAuto().rounded(4).bg(kTones[i][0]).p(6).textXs();
        UiElement inner = ui.div(outer).h(60).overflowYAuto().overscroll(PrLayoutOverscroll(i)).bg(kPanel).rounded(4) .p(4);
        ui.div(inner).text(kParagraph);
        ui.div(outer).pt(6).text(kParagraph);
    }
    UiElement s = sample(ui, over, ".overscrollX(Contain)", 200, 140);
    UiElement outer = ui.div(s).w(uiFull()).h(116).overflowXAuto().rounded(4).bg(kTones[3][0]).p(6).textXs()
        .whitespaceNowrap();
    UiElement inner = ui.div(outer).w(120).overflowXAuto().overscrollX(PrLayoutOverscroll_Contain).bg(kPanel)
        .rounded(4).p(4);
    ui.div(inner).text(kSentence);
    ui.div(outer).pt(6).text(kParagraph);
    s = sample(ui, over, ".overscrollY(None)", 200, 140);
    outer = ui.div(s).w(uiFull()).h(116).overflowYAuto().rounded(4).bg(kTones[4][0]).p(6).textXs();
    inner = ui.div(outer).h(60).overflowYAuto().overscrollY(PrLayoutOverscroll_None).bg(kPanel).rounded(4).p(4);
    ui.div(inner).text(kParagraph);
    ui.div(outer).pt(6).text(kParagraph);

    UiElement clipping = samples(ui, section(ui, page, "Clipping"));
    s = sample(ui, clipping, ".overflowClip().overflowClipMargin(12)", 200, 140);
    UiElement clipped = ui.div(s).size(72).rounded(4).bg(kTones[0][0]).overflowClip().overflowClipMargin(12);
    box(ui, clipped, 0, "wide").w(112).h(40).ms(-20);
    PrLayoutShape circle = prLayoutShapeDefault();
    circle.kind = PrLayoutShapeKind_Circle;
    circle.extentX = PrLayoutRadialExtent_ClosestSide;
    circle.centerX = prLayoutLengthPercent(50);
    circle.centerY = prLayoutLengthPercent(50);
    s = sample(ui, clipping, ".clipPath(circle)", 200, 140);
    box(ui, s, 1, "circle").size(96).clipPath(circle);
    PrLayoutShape inset = prLayoutShapeDefault();
    for (PrLayoutLength& side : inset.inset)
        side = prLayoutLengthPx(12);
    for (PrLayoutLength& radius : inset.radii)
        radius = prLayoutLengthPx(16);
    s = sample(ui, clipping, ".clipPath(inset, ContentBox)", 200, 140);
    box(ui, s, 2, "inset").size(96).p(8).clipPath(inset, PrLayoutGeometryBox_ContentBox);
    s = sample(ui, clipping, ".clipPathBox(PaddingBox)", 200, 140);
    box(ui, s, 3, "box").size(96).border(12).borderColor(kTones[3][2]).rounded(24)
        .clipPathBox(PrLayoutGeometryBox_PaddingBox);
    s = sample(ui, clipping, ".clipPath(circle).clipPathNone()", 200, 140);
    box(ui, s, 4, "none").size(96).clipPath(circle).clipPathNone();

    UiElement visibility = samples(ui, section(ui, page, "Visibility"));
    struct Shown {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Shown kShown[] = {
        {".visible()", [](UiElement& e) { e.visible(); }},
        {".invisible()", [](UiElement& e) { e.invisible(); }},
        {".collapse()", [](UiElement& e) { e.collapse(); }},
    };
    for (const Shown& v : kShown) {
        UiElement shown = frame(ui, sample(ui, visibility, v.code)).flexRow().gap(4);
        box(ui, shown, 0, "A").flex1();
        UiElement b = box(ui, shown, 1, "B").flex1();
        v.apply(b);
        box(ui, shown, 2, "C").flex1();
    }
}

void pageFlow(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Floats and columns",
        "Boxes that text flows around, text in columns, and the decoration of a box that breaks across lines.");

    struct Floated {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Floated kFloats[] = {
        {".floatStart()", [](UiElement& e) { e.floatStart().me(6); }},
        {".floatEnd()", [](UiElement& e) { e.floatEnd().ms(6); }},
        {".floatLeft()", [](UiElement& e) { e.floatLeft().mr(6); }},
        {".floatRight()", [](UiElement& e) { e.floatRight().ml(6); }},
        {".floatNone()", [](UiElement& e) { e.floatNone(); }},
    };
    UiElement floats = samples(ui, section(ui, page, "Floats"));
    uint32_t tone = 0;
    for (const Floated& fl : kFloats) {
        UiElement s = sample(ui, floats, fl.code, 240, 150).itemsStart();
        UiElement text = ui.div(s).textXs().textColor(kTextDim);
        UiElement b = box(ui, text, tone++).size(44).mb(2);
        fl.apply(b);
        ui.span(text).text(kParagraph);
    }
    UiElement clears = samples(ui, section(ui, page, "Clear"));
    struct Cleared {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Cleared kClears[] = {
        {".clearStart()", [](UiElement& e) { e.clearStart(); }},
        {".clearEnd()", [](UiElement& e) { e.clearEnd(); }},
        {".clearLeft()", [](UiElement& e) { e.clearLeft(); }},
        {".clearRight()", [](UiElement& e) { e.clearRight(); }},
        {".clearBoth()", [](UiElement& e) { e.clearBoth(); }},
        {".clearNone()", [](UiElement& e) { e.clearNone(); }},
    };
    for (const Cleared& c : kClears) {
        UiElement s = sample(ui, clears, c.code, 240, 150).itemsStart();
        UiElement text = ui.div(s).wFull().textXs();
        box(ui, text, 0, "start").floatStart().w(40).h(56).me(4);
        box(ui, text, 1, "end").floatEnd().w(40).h(32).ms(4);
        UiElement cleared = tint(ui, text, 2, "This paragraph clears.").p(4);
        c.apply(cleared);
    }
    ui.div(clears).hidden();

    UiElement columns = samples(ui, section(ui, page, "Columns"));
    UiElement s = sample(ui, columns, ".columns(2)", 300, 180).itemsStart();
    ui.div(s).columns(2).gapX(16).textXs().text(kParagraph);
    s = sample(ui, columns, ".columns(3)", 300, 180).itemsStart();
    ui.div(s).columns(3).gapX(12).textXs().text(kParagraph);
    s = sample(ui, columns, ".columnsWidth(80)", 300, 180).itemsStart();
    ui.div(s).columnsWidth(80).gapX(12).textXs().text(kParagraph);
    s = sample(ui, columns, ".breakBefore(Column)", 300, 180).itemsStart();
    UiElement cols = ui.div(s).columns(2).gapX(16).textXs();
    ui.div(cols).text("The first part, short.");
    ui.div(cols).breakBefore(PrLayoutBreak_Column).text("The second part, which starts its own column.");
    s = sample(ui, columns, ".breakAfter(Column)", 300, 180).itemsStart();
    cols = ui.div(s).columns(2).gapX(16).textXs();
    ui.div(cols).breakAfter(PrLayoutBreak_Column).text("The first part, which ends its column.");
    ui.div(cols).text("The second part.");
    s = sample(ui, columns, ".h(64).columnFill(Auto)", 300, 180).itemsStart();
    ui.div(s).h(64).columns(3).gapX(12).columnFill(PrLayoutColumnFill_Auto).textXs().text(kShort);
    s = sample(ui, columns, ".h(64).columnFill(Balance)", 300, 180).itemsStart();
    ui.div(s).h(64).columns(3).gapX(12).columnFill(PrLayoutColumnFill_Balance).textXs().text(kShort);
    s = sample(ui, columns, ".breakInside(Avoid)", 300, 180).itemsStart();
    cols = ui.div(s).columns(2).gapX(16).textXs();
    for (uint32_t i = 0; i < 3; ++i)
        tint(ui, cols, i, kSentence).breakInside(PrLayoutBreakInside_Avoid).p(4).mb(4);
    s = sample(ui, columns, ".columnRule(1, color)", 300, 180).itemsStart();
    ui.div(s).columns(3).gapX(16).columnRule(1, kTones[0][2]).textXs().text(kParagraph);
    s = sample(ui, columns, ".columnRuleStyle(Dashed)", 300, 180).itemsStart();
    ui.div(s).columns(2).gapX(16).columnRule(2).columnRuleStyle(PrDrawBorderStyle_Dashed).textXs().text(kParagraph);
    s = sample(ui, columns, ".columnSpanAll()", 300, 180).itemsStart();
    cols = ui.div(s).columns(2).gapX(16).textXs();
    ui.div(cols).text(kSentence);
    tint(ui, cols, 1, "A heading across both columns").columnSpanAll().p(4).my(4);
    ui.div(cols).text(kSentence);
    s = sample(ui, columns, ".columnSpanAll().columnSpanNone()", 300, 180).itemsStart();
    cols = ui.div(s).columns(2).gapX(16).textXs();
    ui.div(cols).text(kSentence);
    tint(ui, cols, 1, "A heading in its column").columnSpanAll().columnSpanNone().p(4).my(4);
    ui.div(cols).text(kSentence);
    s = sample(ui, columns, ".columnRule(2).columnRuleColor(c)", 300, 180).itemsStart();
    ui.div(s).columns(3).gapX(16).columnRule(2).columnRuleColor(kTones[1][1]).textXs().text(kParagraph);

    UiElement decoration = samples(ui, section(ui, page, "Box decoration break"));
    s = sample(ui, decoration, ".boxDecorationSlice()", 260, 120);
    UiElement para = ui.div(s).textSm().leadingRelaxed();
    ui.span(para).text("A span ");
    ui.span(para).boxDecorationSlice().px(6).rounded(6).bg(kTones[1][0]).border(1).borderColor(kTones[1][2])
        .text("that breaks across lines, its padding and radii sliced");
    ui.span(para).text(" at the break.");
    s = sample(ui, decoration, ".boxDecorationClone()", 260, 120);
    para = ui.div(s).textSm().leadingRelaxed();
    ui.span(para).text("A span ");
    ui.span(para).boxDecorationClone().px(6).rounded(6).bg(kTones[2][0]).border(1).borderColor(kTones[2][2])
        .text("that breaks across lines, its padding and radii on each");
    ui.span(para).text(" fragment.");
}

void pageContainment(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Containment",
        "What of an element is independent of the rest of the tree, so that a change inside it changes nothing outside, "
            "and the containers that queries of size read.");

    struct Contained {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Contained kContains[] = {
        {".containNone()", [](UiElement& e) { e.containNone(); }},
        {".containLayout()", [](UiElement& e) { e.containLayout(); }},
        {".containPaint()", [](UiElement& e) { e.containPaint(); }},
        {".containContent()", [](UiElement& e) { e.containContent(); }},
        {".containInlineSize()", [](UiElement& e) { e.containInlineSize(); }},
        {".containSize()", [](UiElement& e) { e.containSize(); }},
        {".containStrict()", [](UiElement& e) { e.containStrict(); }},
        {".contain(Size | Paint)", [](UiElement& e) { e.contain(PrUiContainFlag_Size | PrUiContainFlag_Paint); }},
    };
    UiElement contains = samples(ui, section(ui, page, "Contain"));
    for (const Contained& c : kContains) {
        UiElement s = sample(ui, contains, c.code, 200, 140).itemsStart();
        UiElement e = ui.div(s).rounded(4).bg(kTones[0][0]).border(1).borderDashed().borderColor(kTones[0][2]);
        c.apply(e);
        box(ui, e, 0, "content").w(120).h(40).ms(24).mt(8);
    }
    note(ui, contains, "Paint containment clips what overflows the box. Size containment sizes the box as if it were "
        "empty, which the dashed border shows; inline-size containment does so across alone.");

    UiElement intrinsic = samples(ui, section(ui, page, "The size of a box that size contains"));
    UiElement s = sample(ui, intrinsic, ".containSize().containIntrinsicSize(120, 48)", 300, 112);
    UiElement e = ui.div(s).containSize().containIntrinsicSize(120, 48).rounded(4).bg(kTones[1][0]).border(1)
        .borderDashed().borderColor(kTones[1][2]);
    box(ui, e, 1, "content").w(64).h(80);

    struct Container {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Container kContainers[] = {
        {".container()", [](UiElement& e) { e.container(); }},
        {".containerSize()", [](UiElement& e) { e.containerSize(); }},
        {".containerNormal()", [](UiElement& e) { e.containerNormal(); }},
        {".containerType(InlineSize)", [](UiElement& e) { e.containerType(PrLayoutContainerType_InlineSize); }},
    };
    UiElement containers = samples(ui, section(ui, page, "Containers"));
    for (const Container& c : kContainers) {
        s = sample(ui, containers, c.code, 200, 140).itemsStart();
        UiElement holder = ui.div(s).p(4).rounded(4).bg(kTones[2][0]).border(1).borderDashed()
            .borderColor(kTones[2][2]);
        c.apply(holder);
        tint(ui, holder, 2, kSentence).p(4).textXs();
    }
    note(ui, containers, "A container of its inline size is as wide as its parent gives it, whatever its content; a "
        "container of both sizes is also as tall as its own style says, so with none it has no height.");
}

void pageTables(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Tables", "The borders of cells, the space between them, how columns size, and captions.");

    UiElement borders = samples(ui, section(ui, page, "Borders and spacing"));
    UiElement s = sample(ui, borders, ".borderCollapse()", 380, 140);
    UiElement t = ui.div(s).table().borderCollapse().textXs();
    cells(ui, t, 3);
    s = sample(ui, borders, ".borderSeparate().borderSpacing(4, 4)", 380, 140);
    t = ui.div(s).table().borderSeparate().borderSpacing(4, 4).textXs();
    cells(ui, t, 3);

    UiElement layout = samples(ui, section(ui, page, "Layout"));
    s = sample(ui, layout, ".tableAuto()", 380, 140);
    t = ui.div(s).table().tableAuto().w(340).borderCollapse().textXs();
    cells(ui, t, 4);
    s = sample(ui, layout, ".tableFixed()", 380, 140);
    t = ui.div(s).table().tableFixed().w(340).borderCollapse().textXs();
    cells(ui, t, 4);

    UiElement parts = samples(ui, section(ui, page, "Columns, footers, spans and empty cells"));
    s = sample(ui, parts, ".tableColumnGroup() .tableColumn()", 380, 160);
    t = ui.div(s).table().borderCollapse().textXs();
    UiElement group = ui.div(t).tableColumnGroup();
    ui.div(group).tableColumn().bg(kTones[2][0]);
    ui.div(group).tableColumn();
    ui.div(group).tableColumn().bg(kTones[2][0]);
    cells(ui, t, 3);
    s = sample(ui, parts, ".tableFooterGroup()", 380, 160);
    t = ui.div(s).table().borderCollapse().textXs();
    cells(ui, t, 3);
    UiElement foot = ui.div(t).tableFooterGroup();
    UiElement total = ui.div(foot).tableRow();
    ui.div(total).tableCell().cellSpan(2).px(8).py(4).border(1).borderColor(kTones[0][1]).semibold().text("Total");
    ui.div(total).tableCell().px(8).py(4).border(1).borderColor(kTones[0][1]).semibold().text("2.1 MB");
    for (uint32_t show = 0; show < 2; ++show) {
        PrStringView call = show ? ".borderSeparate().emptyCellsShow()" : ".borderSeparate().emptyCellsHide()";
        s = sample(ui, parts, call, 380, 160);
        t = ui.div(s).table().borderSeparate().borderSpacing(4, 4).textXs();
        if (show)
            t.emptyCellsShow();
        else
            t.emptyCellsHide();
        for (uint32_t r = 0; r < 2; ++r) {
            UiElement tr = ui.div(t).tableRow();
            for (uint32_t c = 0; c < 3; ++c) {
                UiElement cell = ui.div(tr).tableCell().px(8).py(4).border(1).borderColor(kTones[1][1])
                    .bg(kTones[1][0]);
                if ((r + c) % 2 == 0)
                    cell.text(format("{}", r * 3 + c + 1));
            }
        }
    }
    s = sample(ui, parts, ".inlineTable()", 380, 160);
    UiElement para = ui.div(s).textSm();
    ui.span(para).text("Before ");
    t = ui.div(para).inlineTable().borderCollapse().textXs();
    UiElement tr = ui.div(t).tableRow();
    ui.div(tr).tableCell().px(4).border(1).borderColor(kTones[0][1]).text("a");
    ui.div(tr).tableCell().px(4).border(1).borderColor(kTones[0][1]).text("b");
    ui.span(para).text(" after, on one line.");

    UiElement captions = samples(ui, section(ui, page, "Captions"));
    s = sample(ui, captions, ".captionTop()", 380, 160);
    t = ui.div(s).table().borderCollapse().textXs();
    ui.div(t).tableCaption().captionTop().py(4).italic().textColor(kTextDim).text("Files changed this week");
    cells(ui, t, 3);
    s = sample(ui, captions, ".captionBottom()", 380, 160);
    t = ui.div(s).table().borderCollapse().textXs();
    ui.div(t).tableCaption().captionBottom().py(4).italic().textColor(kTextDim).text("Files changed this week");
    cells(ui, t, 3);
}

void pageFlex(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Flex", "Items in a row or a column, which grow and shrink to share its room.");

    UiElement controls = section(ui, page, "Container");
    UiElement r = row(ui, controls);
    static const PrStringView kDirections[] = {"Row", "Row reverse", "Column", "Column reverse"};
    static const PrStringView kWraps[] = {"No wrap", "Wrap", "Wrap reverse"};
    segmented(ui, r, kDirections, countOf(kDirections), &f.flexDirection);
    segmented(ui, r, kWraps, countOf(kWraps), &f.flexWrap);
    static const char* const kDirectionCalls[] = {".flexRow()", ".flexRowReverse()", ".flexCol()", ".flexColReverse()"};
    static const char* const kWrapCalls[] = {".flexNowrap()", ".flexWrap()", ".flexWrapReverse()"};
    UiElement s = sample(ui, controls, format("{}{}.gap(6)", kDirectionCalls[f.flexDirection], kWrapCalls[f.flexWrap]), 480, 200);
    UiElement c = frame(ui, s).hFull().gap(6);
    switch (f.flexDirection) {
        case 0: c.flexRow(); break;
        case 1: c.flexRowReverse(); break;
        case 2: c.flexCol(); break;
        default: c.flexColReverse(); break;
    }
    switch (f.flexWrap) {
        case 0: c.flexNowrap(); break;
        case 1: c.flexWrap(); break;
        default: c.flexWrapReverse(); break;
    }
    for (uint32_t i = 0; i < 9; ++i)
        box(ui, c, i % 6, format("{}", i + 1)).w(72).h(36);

    UiElement grow = samples(ui, section(ui, page, "Grow, shrink and basis"));
    struct Item {
        const char* code;
        float width;  // of B, before it grows or shrinks
        void (*apply)(UiElement& e);
    };
    static const Item kItems[] = {
        {".flex1()", 60, [](UiElement& e) { e.flex1(); }},
        {".flexAuto()", 60, [](UiElement& e) { e.flexAuto(); }},
        {".flexInitial()", 60, [](UiElement& e) { e.flexInitial(); }},
        {".flexNone()", 60, [](UiElement& e) { e.flexNone(); }},
        {".grow()", 60, [](UiElement& e) { e.grow(); }},
        {".basis(uiPct(50))", 60, [](UiElement& e) { e.basis(uiPct(50)); }},
        {".basis(0).basisAuto()", 60, [](UiElement& e) { e.basis(0).basisAuto().grow(); }},
        {".w(200).shrink()", 200, [](UiElement& e) { e.shrink(); }},
        {".w(200).shrink0()", 200, [](UiElement& e) { e.shrink0(); }},
        {".w(200).flexNone()", 200, [](UiElement& e) { e.flexNone(); }},
    };
    for (const Item& item : kItems) {
        s = sample(ui, grow, item.code, 240, 80);
        c = frame(ui, s).flexRow().gap(4);
        box(ui, c, 0, "A").w(48).shrink0();
        UiElement b = box(ui, c, 1, "B").w(item.width).minW(0);
        item.apply(b);
        box(ui, c, 2, "C").w(48).shrink0();
    }
    s = sample(ui, grow, ".grow(1) .grow(2)", 240, 80);
    c = frame(ui, s).flexRow().gap(4);
    box(ui, c, 0, "1").w(0).grow(1);
    box(ui, c, 1, "2").w(0).grow(2);

    UiElement order = samples(ui, section(ui, page, "Order"));
    struct Ordered {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Ordered kOrders[] = {
        {".orderFirst()", [](UiElement& e) { e.orderFirst(); }},
        {".orderLast()", [](UiElement& e) { e.orderLast(); }},
        {".order(2)", [](UiElement& e) { e.order(2); }},
        {".orderFirst().orderNone()", [](UiElement& e) { e.orderFirst().orderNone(); }},
    };
    for (const Ordered& o : kOrders) {
        s = sample(ui, order, format("C{}", o.code), 240, 80);
        c = frame(ui, s).flexRow().gap(4);
        box(ui, c, 0, "A").flex1();
        box(ui, c, 1, "B").flex1();
        UiElement b = box(ui, c, 2, "C").flex1();
        o.apply(b);
        box(ui, c, 3, "D").flex1();
    }
}

void pageGrid(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Grid", "Items in rows and columns of tracks, placed on the grid's lines or in the next free cell.");

    UiElement tracks = samples(ui, section(ui, page, "Tracks"));
    UiElement s = sample(ui, tracks, ".gridCols(4)", 280, 140);
    UiElement g = frame(ui, s).grid().gridCols(4).gap(4);
    for (uint32_t i = 0; i < 8; ++i)
        box(ui, g, i % 6, format("{}", i + 1));
    s = sample(ui, tracks, ".gridCols(3, Auto)", 280, 140);
    g = frame(ui, s).grid().gridCols(3, PrUiGridTrack_Auto).gap(4);
    static const PrStringView kWords[] = {"a", "wider", "b", "c", "the widest one", "d"};
    for (uint32_t i = 0; i < 6; ++i)
        box(ui, g, i, kWords[i]).px(6);
    s = sample(ui, tracks, ".gridRows(3).gridFlowCol()", 280, 140);
    g = frame(ui, s).hFull().grid().gridRows(3).gridFlowCol().gap(4);
    for (uint32_t i = 0; i < 7; ++i)
        box(ui, g, i % 6, format("{}", i + 1)).minH(0);
    s = sample(ui, tracks, ".gapX(16).gapY(4)", 280, 140);
    g = frame(ui, s).grid().gridCols(3).gapX(16).gapY(4);
    for (uint32_t i = 0; i < 6; ++i)
        box(ui, g, i);

    UiElement placement = samples(ui, section(ui, page, "Spans and lines"));
    s = sample(ui, placement, ".colSpan(2) .rowSpan(2)", 280, 160);
    g = frame(ui, s).grid().gridCols(4).gap(4);
    box(ui, g, 0, "colSpan 2").colSpan(2);
    box(ui, g, 1, "row 2").rowSpan(2);
    for (uint32_t i = 0; i < 5; ++i)
        box(ui, g, 2 + i % 4);
    s = sample(ui, placement, ".colSpanFull()", 280, 160);
    g = frame(ui, s).grid().gridCols(3).gap(4);
    box(ui, g, 3, "colSpanFull").colSpanFull();
    for (uint32_t i = 0; i < 3; ++i)
        box(ui, g, i);
    s = sample(ui, placement, ".colStart(2).colEnd(4)", 280, 160);
    g = frame(ui, s).grid().gridCols(4).gap(4);
    box(ui, g, 4, "2 to 4").colStart(2).colEnd(4);
    box(ui, g, 5, "row 2, col 1").rowStart(2).colStart(1).colSpan(2);
    s = sample(ui, placement, ".rowStart(1).rowEnd(3)", 280, 160);
    g = frame(ui, s).grid().gridCols(3).gridRows(3).gap(4).h(120);
    box(ui, g, 2, "1 to 3").colStart(2).rowStart(1).rowEnd(3);
    s = sample(ui, placement, ".rowStart(2).rowSpanFull()", 280, 160);
    g = frame(ui, s).grid().gridCols(3).gridRows(3).gap(4).h(120);
    box(ui, g, 0, "full").colStart(3).rowSpanFull();
    box(ui, g, 1, "auto").colAuto().rowAuto();

    // A header across the top, over a side column and a main column.
    PrLayoutTree* tree = ui.tree();
    PrLayoutName header = prLayoutNameIntern(tree, PR_SV("header"));
    PrLayoutName side = prLayoutNameIntern(tree, PR_SV("side"));
    PrLayoutName main = prLayoutNameIntern(tree, PR_SV("main"));
    const PrLayoutGridArea areas[] = {
        {.name = header, .rowStart = 0, .rowEnd = 1, .columnStart = 0, .columnEnd = 2},
        {.name = side, .rowStart = 1, .rowEnd = 2, .columnStart = 0, .columnEnd = 1},
        {.name = main, .rowStart = 1, .rowEnd = 2, .columnStart = 1, .columnEnd = 2},
    };
    s = sample(ui, placement, ".gridAreas(areas).gridArea(name)", 280, 160);
    g = frame(ui, s).grid().gridCols(2).gridRows(2).gap(4).h(120)
        .gridAreas({.rowCount = 2, .columnCount = 2, .areas = areas, .areaCount = countOf(areas)});
    box(ui, g, 2, "main").gridArea(main);
    box(ui, g, 1, "side").gridArea(side);
    box(ui, g, 0, "header").gridArea(header);

    UiElement flow = section(ui, page, "Automatic placement");
    UiElement r = row(ui, flow);
    static const PrStringView kFlows[] = {"Row", "Column", "Row dense", "Column dense"};
    segmented(ui, r, kFlows, countOf(kFlows), &f.gridFlow);
    static const char* const kFlowCalls[] = {
        ".gridFlowRow()", ".gridFlowCol()", ".gridFlowDense()",
        ".gridFlowColDense()",
    };
    s = sample(ui, flow, format(".gridCols(4).gridRows(3){}", kFlowCalls[f.gridFlow]), 360, 170);
    g = frame(ui, s).grid().gridCols(4).gridRows(3).gap(4);
    switch (f.gridFlow) {
        case 0: g.gridFlowRow(); break;
        case 1: g.gridFlowCol(); break;
        case 2: g.gridFlowDense(); break;
        default: g.gridFlowColDense(); break;
    }
    static const uint32_t kSpans[] = {1, 2, 1, 2, 1, 1, 1, 2};
    for (uint32_t i = 0; i < countOf(kSpans); ++i) {
        UiElement b = box(ui, g, i % 6, format("{}", i + 1));
        if (kSpans[i] == 2)
            b.colSpan(2);
    }

    UiElement implicit = samples(ui, section(ui, page, "Implicit tracks"));
    static const PrStringView kAutos[] = {"Auto", "Min", "Max", "Share"};
    for (uint32_t i = 0; i < countOf(kAutos); ++i) {
        s = sample(ui, implicit, format(".autoRows({})", kAutos[i]), 220, 160);
        g = frame(ui, s).hFull().grid().gridCols(2).autoRows(PrUiGridAuto(i)).gap(4);
        box(ui, g, 0, "short");
        tint(ui, g, 1, "a longer item that wraps").p(4).textXs();
        box(ui, g, 2, "c");
    }
    for (uint32_t i = 0; i < countOf(kAutos); ++i) {
        s = sample(ui, implicit, format(".gridFlowCol().autoCols({})", kAutos[i]), 220, 160);
        g = frame(ui, s).grid().gridRows(2).gridFlowCol().autoCols(PrUiGridAuto(i)).gap(4);
        box(ui, g, 0, "short").px(4);
        box(ui, g, 1, "a longer item").px(4);
        box(ui, g, 2, "c").px(4);
    }
}

void pageAlignment(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Alignment",
        "Where a flex container places its items along its main axis, across it, and its lines in its cross axis.");

    static const PrStringView kJustify[] = {"Start", "Center", "End", "Between", "Around", "Evenly", "Stretch"};
    static const PrStringView kItems[] = {"Stretch", "Start", "Center", "End", "Baseline", "Last baseline"};
    static const PrStringView kContent[] = {"Start", "Center", "End", "Between", "Around", "Evenly", "Stretch"};
    UiElement controls = section(ui, page, "Container");
    UiElement r = row(ui, controls);
    label(ui, r, "justify");
    segmented(ui, r, kJustify, countOf(kJustify), &f.justify);
    r = row(ui, controls);
    label(ui, r, "items");
    segmented(ui, r, kItems, countOf(kItems), &f.alignItems);
    r = row(ui, controls);
    label(ui, r, "content");
    segmented(ui, r, kContent, countOf(kContent), &f.alignContent);

    static const char* const kJustifyCalls[] = {
        "justifyStart", "justifyCenter", "justifyEnd", "justifyBetween",
        "justifyAround", "justifyEvenly", "justifyStretch",
    };
    static const char* const kItemsCalls[] = {
        "itemsStretch", "itemsStart", "itemsCenter", "itemsEnd",
        "itemsBaseline", "itemsBaselineLast",
    };
    static const char* const kContentCalls[] = {
        "contentStart", "contentCenter", "contentEnd", "contentBetween",
        "contentAround", "contentEvenly", "contentStretch",
    };
    UiElement s = sample(ui, controls,
        format(".flexRow().flexWrap().{}().{}().{}()", kJustifyCalls[f.justify], kItemsCalls[f.alignItems],
            kContentCalls[f.alignContent]), 560, 240);
    UiElement c = frame(ui, s).hFull().flexRow().flexWrap().gap(6);
    switch (f.justify) {
        case 0: c.justifyStart(); break;
        case 1: c.justifyCenter(); break;
        case 2: c.justifyEnd(); break;
        case 3: c.justifyBetween(); break;
        case 4: c.justifyAround(); break;
        case 5: c.justifyEvenly(); break;
        default: c.justifyStretch(); break;
    }
    switch (f.alignItems) {
        case 0: c.itemsStretch(); break;
        case 1: c.itemsStart(); break;
        case 2: c.itemsCenter(); break;
        case 3: c.itemsEnd(); break;
        case 4: c.itemsBaseline(); break;
        default: c.itemsBaselineLast(); break;
    }
    switch (f.alignContent) {
        case 0: c.contentStart(); break;
        case 1: c.contentCenter(); break;
        case 2: c.contentEnd(); break;
        case 3: c.contentBetween(); break;
        case 4: c.contentAround(); break;
        case 5: c.contentEvenly(); break;
        default: c.contentStretch(); break;
    }
    static const float kSizes[] = {14, 22, 11, 30, 16, 12, 18};
    for (uint32_t i = 0; i < countOf(kSizes); ++i) {
        UiElement b = tint(ui, c, i % 6).w(96).px(6).py(float(i % 3) * 4).textSize(kSizes[i]).leadingTight();
        b.text(i == 3 ? "Two\nlines" : "Text");
        b.whitespacePreLine();
    }

    UiElement self = samples(ui, section(ui, page, "One item"));
    struct Self {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Self kSelves[] = {
        {".selfStart()", [](UiElement& e) { e.selfStart(); }},
        {".selfCenter()", [](UiElement& e) { e.selfCenter(); }},
        {".selfEnd()", [](UiElement& e) { e.selfEnd(); }},
        {".selfStretch()", [](UiElement& e) { e.selfStretch(); }},
        {".selfAuto()", [](UiElement& e) { e.selfAuto(); }},
        {".mxAuto()", [](UiElement& e) { e.mxAuto(); }},
        {".selfBaseline()", [](UiElement& e) { e.selfBaseline().textXl(); }},
        {".alignSelf(FlexEnd)", [](UiElement& e) { e.alignSelf(PrLayoutAlignment_FlexEnd); }},
    };
    for (const Self& one : kSelves) {
        s = sample(ui, self, one.code, 200, 120);
        c = frame(ui, s).hFull().flexRow().itemsStart().gap(4);
        box(ui, c, 0, "A");
        UiElement b = box(ui, c, 1, "B");
        one.apply(b);
        box(ui, c, 2, "C");
    }

    UiElement grid = samples(ui, section(ui, page, "In a grid"));
    s = sample(ui, grid, ".justifyItemsCenter()", 240, 140);
    UiElement g = frame(ui, s).grid().gridCols(2).gap(4).justifyItemsCenter();
    for (uint32_t i = 0; i < 4; ++i)
        box(ui, g, i, "item").px(6);
    s = sample(ui, grid, ".justifyItemsEnd()", 240, 140);
    g = frame(ui, s).grid().gridCols(2).gap(4).justifyItemsEnd();
    for (uint32_t i = 0; i < 4; ++i)
        box(ui, g, i, "item").px(6);
    s = sample(ui, grid, ".justifySelfStart()", 240, 140);
    g = frame(ui, s).grid().gridCols(2).gap(4);
    box(ui, g, 0, "self").px(6).justifySelfStart();
    for (uint32_t i = 1; i < 4; ++i)
        box(ui, g, i);
    s = sample(ui, grid, ".placeItems(Center)", 240, 140);
    g = frame(ui, s).hFull().grid().gridCols(2).gridRows(2).gap(4).placeItems(PrLayoutAlignment_Center);
    for (uint32_t i = 0; i < 4; ++i)
        box(ui, g, i, "item").px(6);
    s = sample(ui, grid, ".itemsCenterSafe()", 240, 140);
    c = frame(ui, s).h(60).flexCol().itemsCenterSafe();
    box(ui, c, 3, "wider than its container").w(240);
    s = sample(ui, grid, ".itemsEndSafe()", 240, 140);
    c = frame(ui, s).h(60).flexCol().itemsEndSafe();
    box(ui, c, 4, "wider than its container").w(240);

    struct Placed {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Placed kGridContainer[] = {
        {".justifyItemsStart()", [](UiElement& e) { e.justifyItemsStart(); }},
        {".justifyItemsStretch()", [](UiElement& e) { e.justifyItemsStretch(); }},
        {".justifyItems(Center)", [](UiElement& e) { e.justifyItems(PrLayoutAlignment_Center); }},
        {".placeContent(Center)", [](UiElement& e) { e.placeContent(PrLayoutAlignment_Center); }},
        {".justify(SpaceBetween)", [](UiElement& e) { e.justify(PrLayoutAlignment_SpaceBetween); }},
        {".alignContent(End)", [](UiElement& e) { e.alignContent(PrLayoutAlignment_End); }},
    };
    UiElement tracks = samples(ui, section(ui, page, "Grid container"));
    for (const Placed& p : kGridContainer) {
        s = sample(ui, tracks, p.code, 240, 160);
        UiElement g2 = frame(ui, s).h(120).grid().gridCols(2, PrUiGridTrack_Auto).gap(4);
        p.apply(g2);
        for (uint32_t i = 0; i < 4; ++i)
            box(ui, g2, i, "item").px(6);
    }
    static const Placed kGridItems[] = {
        {".justifySelfAuto()", [](UiElement& e) { e.justifySelfAuto(); }},
        {".justifySelfEnd()", [](UiElement& e) { e.justifySelfEnd(); }},
        {".justifySelfCenter()", [](UiElement& e) { e.justifySelfCenter(); }},
        {".justifySelfStretch()", [](UiElement& e) { e.justifySelfStretch(); }},
        {".justifySelf(Start)", [](UiElement& e) { e.justifySelf(PrLayoutAlignment_Start); }},
        {".placeSelf(Center)", [](UiElement& e) { e.placeSelf(PrLayoutAlignment_Center); }},
    };
    UiElement items = samples(ui, section(ui, page, "Grid item, in .justifyItemsStart()"));
    for (const Placed& p : kGridItems) {
        s = sample(ui, items, p.code, 240, 140);
        UiElement g2 = frame(ui, s).h(100).grid().gridCols(2).gap(4).justifyItemsStart();
        UiElement b = box(ui, g2, 0, "self").px(6);
        p.apply(b);
        for (uint32_t i = 1; i < 4; ++i)
            box(ui, g2, i);
    }
    static const Placed kSafe[] = {
        {".justifyCenterSafe()", [](UiElement& e) { e.justifyCenterSafe(); }},
        {".justifyEndSafe()", [](UiElement& e) { e.justifyEndSafe(); }},
        {".justifyNormal()", [](UiElement& e) { e.justifyNormal(); }},
    };
    UiElement safe = samples(ui, section(ui, page, "Safe alignment, of items wider than their row"));
    for (const Placed& p : kSafe) {
        s = sample(ui, safe, p.code, 240, 100);
        c = frame(ui, s).flexRow().gap(4);
        p.apply(c);
        box(ui, c, 0, "a wide item").w(120).shrink0();
        box(ui, c, 1, "another").w(120).shrink0();
    }
    note(ui, safe, "Safe alignment falls back to the start where centering or ending would push the items out past the "
        "start of the container, where no scroll reaches them.");
}

} // namespace ui_features
