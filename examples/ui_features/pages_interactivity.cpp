// The pages of interactivity.

#include "examples/ui_features/pages_interactivity.h"

#include "pr/count_of.h"
#include "pr/string.h"

#include "examples/ui_features/theme.h"

namespace ui_features {

namespace {

// Items across a scroll container, each `width` px wide and as tall as the container, which snap at their start.
void items(UiBuilder& ui, PrLayoutNode scroller, uint32_t count, float width) {
    for (uint32_t i = 0; i < count; ++i)
        box(ui, scroller, i % 6, format("{}", i + 1)).shrink0().w(width).h(uiFull()).snapStart();
}

} // namespace

void pageSelection(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Pointer and selection",
        "Elements that the pointer passes through, the text that the user may select and its colors, and elements that "
            "paint as layers of their own.");

    UiElement pointer = samples(ui, section(ui, page, "Pointer events"));
    UiElement p = sample(ui, pointer, ".pointerEventsNone()", 240, 104);
    UiElement under = card(ui, p, "Hover through the overlay", f.disabled)
        .hover([](UiElement& e) { e.bg(kTones[0][0]); }).relative();
    ui.div(under).absolute().inset(0).rounded(8).bg(prColorFromHexAlpha(0x4f46e522)).pointerEventsNone();
    p = sample(ui, pointer, ".pointerEventsAuto()", 240, 104);
    under = card(ui, p, "The overlay takes the pointer", f.disabled).hover([](UiElement& e) { e.bg(kTones[0][0]); })
        .relative();
    ui.div(under).absolute().inset(0).rounded(8).bg(prColorFromHexAlpha(0x4f46e522)).pointerEventsAuto();

    // Text is selectable where an element allows it. Press and drag, press twice for a word and three times for a
    // paragraph, or press with no focus and select all.
    UiElement selection = samples(ui, section(ui, page, "Selection"));
    UiElement s = sample(ui, selection, ".selectText()", 300, 140);
    UiElement prose = ui.div(s).selectText().textSm();
    ui.span(prose).text("Selectable text runs across ");
    ui.span(prose).bold().text("elements");
    ui.span(prose).text(" of a paragraph. ");
    ui.span(prose).selectNone().textColor(kTextFaint).text("(Not this.)");
    s = sample(ui, selection, ".selectAll()", 300, 140);
    ui.div(s).selectAll().fontMono().textSm().px(8).py(4).rounded(4).bg(kPanel).text("npm install prax");
    s = sample(ui, selection, ".selectText().selectionColor(c)", 300, 140);
    ui.div(s).selectText().selectionColor(prColorWithAlpha(kTones[5][1], 0.5f)).textSm().text(kSentence);
    s = sample(ui, selection, ".selectAuto()", 300, 140);
    ui.div(s).textSm().text("Text that no element allows to be selected.");
    s = sample(ui, selection, ".caretColor(c)", 300, 140);
    PrStringView typed{};
    UiElement field = ui.div(s).wFull().px(8).py(4).rounded(4).bg(kPanel).border(1).borderColor(kBorder).textSm()
        .caretColor(kTones[5][2]);
    if (field.edit({.value = f.caret}, &typed))
        f.caret = String(typed);

    UiElement layers = samples(ui, section(ui, page, "Layers"));
    s = sample(ui, layers, ".willChange()", 240, 104);
    box(ui, s, 2, "A layer").px(12).willChange().hoverScale(1.1f).transition();
    s = sample(ui, layers, ".willChange().willChangeAuto()", 240, 104);
    box(ui, s, 3, "Not a layer").px(12).willChange().willChangeAuto().hoverScale(1.1f).transition();
    note(ui, layers, "A layer paints once and moves as a whole as its transform or opacity changes.");
}

void pageCursors(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Cursors", "The cursor over an element. Hover over each to see it.");

    struct Cursor {
        const char* name;
        void (*apply)(UiElement& e);
    };
    static const Cursor kCursors[] = {
        {"cursorAuto", [](UiElement& e) { e.cursorAuto(); }},
        {"cursorDefault", [](UiElement& e) { e.cursorDefault(); }},
        {"cursorPointer", [](UiElement& e) { e.cursorPointer(); }},
        {"cursorWait", [](UiElement& e) { e.cursorWait(); }},
        {"cursorText", [](UiElement& e) { e.cursorText(); }},
        {"cursorMove", [](UiElement& e) { e.cursorMove(); }},
        {"cursorHelp", [](UiElement& e) { e.cursorHelp(); }},
        {"cursorNotAllowed", [](UiElement& e) { e.cursorNotAllowed(); }},
        {"cursorNone", [](UiElement& e) { e.cursorNone(); }},
        {"cursorContextMenu", [](UiElement& e) { e.cursorContextMenu(); }},
        {"cursorProgress", [](UiElement& e) { e.cursorProgress(); }},
        {"cursorCell", [](UiElement& e) { e.cursorCell(); }},
        {"cursorCrosshair", [](UiElement& e) { e.cursorCrosshair(); }},
        {"cursorVerticalText", [](UiElement& e) { e.cursorVerticalText(); }},
        {"cursorAlias", [](UiElement& e) { e.cursorAlias(); }},
        {"cursorCopy", [](UiElement& e) { e.cursorCopy(); }},
        {"cursorNoDrop", [](UiElement& e) { e.cursorNoDrop(); }},
        {"cursorGrab", [](UiElement& e) { e.cursorGrab(); }},
        {"cursorGrabbing", [](UiElement& e) { e.cursorGrabbing(); }},
        {"cursorAllScroll", [](UiElement& e) { e.cursorAllScroll(); }},
        {"cursorColResize", [](UiElement& e) { e.cursorColResize(); }},
        {"cursorRowResize", [](UiElement& e) { e.cursorRowResize(); }},
        {"cursorNResize", [](UiElement& e) { e.cursorNResize(); }},
        {"cursorEResize", [](UiElement& e) { e.cursorEResize(); }},
        {"cursorSResize", [](UiElement& e) { e.cursorSResize(); }},
        {"cursorWResize", [](UiElement& e) { e.cursorWResize(); }},
        {"cursorNeResize", [](UiElement& e) { e.cursorNeResize(); }},
        {"cursorNwResize", [](UiElement& e) { e.cursorNwResize(); }},
        {"cursorSeResize", [](UiElement& e) { e.cursorSeResize(); }},
        {"cursorSwResize", [](UiElement& e) { e.cursorSwResize(); }},
        {"cursorEwResize", [](UiElement& e) { e.cursorEwResize(); }},
        {"cursorNsResize", [](UiElement& e) { e.cursorNsResize(); }},
        {"cursorNeswResize", [](UiElement& e) { e.cursorNeswResize(); }},
        {"cursorNwseResize", [](UiElement& e) { e.cursorNwseResize(); }},
        {"cursorZoomIn", [](UiElement& e) { e.cursorZoomIn(); }},
        {"cursorZoomOut", [](UiElement& e) { e.cursorZoomOut(); }},
    };
    UiElement grid = ui.div(section(ui, page, "Cursors")).grid().gridCols(4).gap(8);
    for (const Cursor& c : kCursors) {
        UiElement cell = ui.div(grid).h(56).flexRow().itemsCenter().justifyCenter().rounded(6).bg(kStage).border(1)
            .borderColor(kBorder).ltr().fontMono().textXs().textColor(kCode).hoverBg(kTones[0][0]);
        c.apply(cell);
        cell.text(format(".{}()", c.name));
    }
    UiElement cell = ui.div(grid).h(56).flexRow().itemsCenter().justifyCenter().rounded(6).bg(kStage).border(1)
        .borderColor(kBorder).ltr().fontMono().textXs().textColor(kCode).hoverBg(kTones[0][0]);
    cell.cursor(PrAppCursor_Crosshair).text(".cursor(PrAppCursor_Crosshair)");
}

void pageScrolling(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Scrolling",
        "Scroll containers that come to rest on their items, the margins of what is scrolled into view, and "
            "scrollbars.");

    UiElement controls = section(ui, page, "Strictness");
    static const PrStringView kStrictness[] = {"None", "Proximity", "Mandatory"};
    segmented(ui, row(ui, controls), kStrictness, countOf(kStrictness), &f.snap);
    PrUiSnapStrictness strictness = PrUiSnapStrictness(f.snap);

    struct Snapped {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Snapped kAligns[] = {
        {".snapStart()", [](UiElement& e) { e.snapStart(); }},
        {".snapCenter()", [](UiElement& e) { e.snapCenter(); }},
        {".snapEnd()", [](UiElement& e) { e.snapEnd(); }},
    };
    UiElement snapX = samples(ui, section(ui, page, "Snapping across, with .snapX(strictness)"));
    for (const Snapped& a : kAligns) {
        UiElement s = sample(ui, snapX, a.code, 260, 112);
        UiElement scroller =
            ui.div(s).w(uiFull()).h(88).flexRow().gap(8).overflowXScroll().snapX(strictness).rounded(4);
        for (uint32_t i = 0; i < 8; ++i) {
            UiElement e = box(ui, scroller, i % 6, format("{}", i + 1)).shrink0().w(140).h(uiFull());
            a.apply(e);
        }
    }
    UiElement snapY = samples(ui, section(ui, page, "Snapping down, with .snapY(strictness)"));
    static const Snapped kStops[] = {
        {".snapStart().snapAlways()", [](UiElement& e) { e.snapStart().snapAlways(); }},
        {".snapStart().snapNormal()", [](UiElement& e) { e.snapStart().snapNormal(); }},
        {".snapAlignNone()", [](UiElement& e) { e.snapAlignNone(); }},
    };
    for (const Snapped& a : kStops) {
        UiElement s = sample(ui, snapY, a.code, 260, 160);
        UiElement scroller =
            ui.div(s).w(uiFull()).h(128).flexCol().gap(8).overflowYScroll().snapY(strictness).rounded(4);
        for (uint32_t i = 0; i < 8; ++i) {
            UiElement e = box(ui, scroller, i % 6, format("{}", i + 1)).shrink0().h(100);
            a.apply(e);
        }
    }
    UiElement both = samples(ui, section(ui, page, "Snap margins and padding"));
    UiElement s = sample(ui, both, ".scrollP(24, Start)", 260, 112);
    UiElement scroller = ui.div(s).w(uiFull()).h(88).flexRow().gap(8).overflowXScroll().snapX(strictness)
        .scrollP(24, PrUiSideFlag_Start).rounded(4);
    items(ui, scroller, 8, 140);
    s = sample(ui, both, ".scrollM(16) on each item", 260, 112);
    scroller = ui.div(s).w(uiFull()).h(88).flexRow().gap(8).overflowXScroll().snapX(strictness).rounded(4);
    for (uint32_t i = 0; i < 8; ++i)
        box(ui, scroller, i % 6, format("{}", i + 1)).shrink0().w(140).h(uiFull()).snapStart().scrollM(16);
    s = sample(ui, both, ".snapBoth().snapNone()", 260, 112);
    scroller =
        ui.div(s).w(uiFull()).h(88).flexRow().gap(8).overflowXScroll().snapBoth(strictness).snapNone().rounded(4);
    items(ui, scroller, 8, 140);

    struct Bar {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Bar kBars[] = {
        {".scrollbarWidth(Auto)", [](UiElement& e) { e.scrollbarWidth(PrLayoutScrollbarWidth_Auto); }},
        {".scrollbarWidth(Thin)", [](UiElement& e) { e.scrollbarWidth(PrLayoutScrollbarWidth_Thin); }},
        {".scrollbarWidth(None)", [](UiElement& e) { e.scrollbarWidth(PrLayoutScrollbarWidth_None); }},
        {".scrollbarColor(thumb, track)", [](UiElement& e) { e.scrollbarColor(kTones[0][2], kTones[0][0]); }},
        {".scrollbarGutter(Stable)", [](UiElement& e) { e.scrollbarGutter(PrLayoutScrollbarGutter_Stable); }},
        {
            ".scrollbarGutter(StableBothEdges)",
            [](UiElement& e) { e.scrollbarGutter(PrLayoutScrollbarGutter_StableBothEdges); },
        },
    };
    UiElement anchors = samples(ui, section(ui, page, "Scroll anchoring"));
    static const Snapped kAnchors[] = {
        {".overflowAnchorAuto()", [](UiElement& e) { e.overflowAnchorAuto(); }},
        {".overflowAnchorNone()", [](UiElement& e) { e.overflowAnchorNone(); }},
        {".overflowAnchor(Auto)", [](UiElement& e) { e.overflowAnchor(PrLayoutOverflowAnchor_Auto); }},
    };
    for (const Snapped& a : kAnchors) {
        s = sample(ui, anchors, a.code, 240, 140);
        scroller = ui.div(s).w(uiFull()).h(108).overflowYAuto().rounded(4).bg(kPanel).textXs();
        a.apply(scroller);
        for (uint32_t i = 0; i < 6; ++i)
            ui.div(scroller).p(6).text(format("{}. {}", i + 1, kSentence));
    }
    note(ui, anchors, "While content above what a scroll container shows grows or shrinks, a container that anchors "
        "keeps what it shows in place; one that does not lets it move.");

    UiElement bars = samples(ui, section(ui, page, "Scrollbars"));
    for (const Bar& b : kBars) {
        s = sample(ui, bars, b.code, 240, 140);
        scroller = ui.div(s).w(uiFull()).h(108).overflowYAuto().rounded(4).bg(kPanel).textXs();
        b.apply(scroller);
        ui.div(scroller).p(6).text(kParagraph);
    }
}

void pageAccessibility(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Assistive technology",
        "What an element means to a screen reader, elements that only a screen reader reads, and decoration that it skips.");

    UiElement reading = samples(ui, section(ui, page, "Screen readers"));
    UiElement s = sample(ui, reading, ".srOnly()", 240, 104);
    UiElement line = ui.div(s).flexRow().itemsCenter().gap(6).textSm();
    ui.div(line).text("Visible");
    ui.div(line).srOnly().text("Read by a screen reader alone");
    s = sample(ui, reading, ".srOnly().notSrOnly()", 240, 104);
    ui.div(s).srOnly().notSrOnly().textSm().text("Shown again");
    s = sample(ui, reading, ".semantics({.role = Button, .name})", 240, 104);
    static constexpr PrStringView kGearPath = "M12 8a4 4 0 1 0 0 8 4 4 0 0 0 0-8zm9 4l-2.1-.7.4-2.2-2-1.2-1.5 1.6-2-.9"
        "L13 6h-2l-.8 2.6-2 .9-1.5-1.6-2 1.2.4 2.2L3 12l2.1.7-.4 2.2 2 1.2 1.5-1.6 2 .9L11 18h2l.8-2.6 2-.9 1.5 1.6 2-1.2"
        "-.4-2.2z";
    static constexpr UiPathPart kGear[] = {{kGearPath, 0}};
    UiElement settings = ui.div(s).p(8).rounded(6).bg(kPanel).border(1).borderColor(kBorder).cursorPointer()
        .pressable().focusable().semantics({.role = PrSemanticRole_Button, .name = "Settings"});
    ui.path(settings, UiPath{.parts = kGear, .viewBox = PrVec2{24, 24}, .color = kTextDim}).size(24);
    s = sample(ui, reading, ".hideSemantics()", 240, 104);
    line = ui.div(s).flexRow().itemsCenter().gap(6).textSm();
    ui.div(line).size(10).roundedFull().bg(kTones[2][1]).hideSemantics();
    ui.div(line).text("Online");
    note(ui, reading, "The settings button has no text, so its semantics name it. The dot beside Online is decoration, "
        "which the screen reader skips.");
}

void pageStates(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "States and preferences",
        "Styles that apply under the pointer, while pressed, focused or disabled, and for the user's preferences.");

    UiElement controls = section(ui, page, "Disabled");
    check(ui, row(ui, controls), "Disable the samples", &f.disabled);

    UiElement states = samples(ui, section(ui, page, "States"));
    UiElement s = sample(ui, states, ".hover(...)", 200, 96);
    card(ui, s, "Hover", f.disabled).hover([](UiElement& e) { e.bg(kTones[0][0]).borderColor(kTones[0][2]); });
    s = sample(ui, states, ".active(...)", 200, 96);
    card(ui, s, "Press", f.disabled).active([](UiElement& e) { e.bg(kTones[1][0]).scale(0.95f); });
    s = sample(ui, states, ".focus(...)", 200, 96);
    card(ui, s, "Click to focus", f.disabled).focus([](UiElement& e) { e.ring(2, kAccent, 2, kStage); });
    s = sample(ui, states, ".focusVisible(...)", 200, 96);
    card(ui, s, "Tab to focus", f.disabled).focusVisible([](UiElement& e) { e.ring(2, kTones[2][2], 2, kStage); });
    s = sample(ui, states, ".focusWithin(...)", 200, 96);
    UiElement group = ui.div(s).flexRow().gap(6).p(6).rounded(8).border(1).borderColor(kBorder).transition();
    card(ui, group, "A", f.disabled).px(10).py(4);
    card(ui, group, "B", f.disabled).px(10).py(4);
    group.focusWithin([](UiElement& e) { e.bg(kTones[3][0]).borderColor(kTones[3][2]); });
    s = sample(ui, states, ".hover(group, ...)", 200, 96);
    UiElement hovered = ui.div(s).flexRow().gap(6).p(6).rounded(8).border(1).borderColor(kBorder);
    for (uint32_t i = 0; i < 3; ++i) {
        ui.div(hovered).size(24).rounded(4).bg(kTones[i][1]).transition().hover(hovered, [](UiElement& e) {
            e.translateY(-4);
        });
    }
    s = sample(ui, states, ".disabledStyle(...)", 200, 96);
    card(ui, s, "Disabled when checked", f.disabled).disabledStyle([](UiElement& e) {
        e.opacity(0.5f).cursorNotAllowed();
    });

    UiElement shorthands = samples(ui, section(ui, page, "Under the pointer and pressed"));
    struct Shorthand {
        const char* code;
        void (*apply)(UiElement& e);
    };
    static const Shorthand kShorthands[] = {
        {".hoverBg(c)", [](UiElement& e) { e.hoverBg(kTones[0][0]); }},
        {".hoverText(c)", [](UiElement& e) { e.hoverText(kTones[1][2]); }},
        {".hoverBorder(c)", [](UiElement& e) { e.hoverBorder(kTones[2][2]); }},
        {".hoverOpacity(0.6f)", [](UiElement& e) { e.hoverOpacity(0.6f); }},
        {".hoverScale(1.05f)", [](UiElement& e) { e.hoverScale(1.05f); }},
        {".activeBg(c)", [](UiElement& e) { e.activeBg(kTones[3][0]); }},
        {".activeScale(0.95f)", [](UiElement& e) { e.activeScale(0.95f); }},
    };
    for (const Shorthand& h : kShorthands) {
        s = sample(ui, shorthands, h.code, 200, 96);
        UiElement e = ui.div(s).px(16).py(10).rounded(8).bg(kPanel).border(1).borderColor(kBorder).textSm()
            .transition().cursorPointer().pressable();
        h.apply(e);
        e.text("Try me");
    }

    UiElement prefs = samples(ui, section(ui, page, "Preferences"));
    s = sample(ui, prefs, ".dark(...)", 240, 96);
    ui.div(s).px(16).py(10).rounded(8).bg(kPanel).border(1).borderColor(kBorder).textSm()
        .dark([](UiElement& e) { e.bg(kText).textColor(kPanel).borderColor(kText); }) .text("Dark in a dark scheme");
    s = sample(ui, prefs, ".contrastMore(...)", 240, 96);
    ui.div(s).px(16).py(10).rounded(8).bg(kPanel).border(1).borderColor(kBorder).textSm().textColor(kTextDim)
        .contrastMore([](UiElement& e) { e.border(2).borderColor(kText).textColor(kText); })
        .text("Stronger with more contrast");
    s = sample(ui, prefs, ".motionReduce(...)", 240, 96);
    ui.div(s).px(16).py(10).rounded(8).bg(kPanel).border(1).borderColor(kBorder).textSm()
        .motionReduce([](UiElement& e) { e.bg(kTones[2][0]); }) .text("Tinted with reduced motion");
    s = sample(ui, prefs, ".motionSafe(...)", 240, 96);
    ui.div(s).px(16).py(10).rounded(8).bg(kPanel).border(1).borderColor(kBorder).textSm()
        .motionSafe([](UiElement& e) { e.bg(kTones[4][0]); }) .text("Tinted unless motion is reduced");
    s = sample(ui, prefs, ".transparencyReduce(...)", 240, 96);
    ui.div(s).px(16).py(10).rounded(8).bg(prColorWithAlpha(kPanel, 0.5f)).border(1).borderColor(kBorder).textSm()
        .transparencyReduce([](UiElement& e) { e.bg(kPanel); }) .text("Opaque with reduced transparency");
    s = sample(ui, prefs, ".when(condition, ...)", 240, 96);
    ui.div(s).px(16).py(10).rounded(8).bg(kPanel).border(1).borderColor(kBorder).textSm()
        .when(f.disabled, [](UiElement& e) { e.bg(kTones[5][0]); }) .text("Tinted while disabled is checked");
}

} // namespace ui_features
