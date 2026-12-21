// The pages of elements and ops.

#include "examples/ui_features/pages_elements.h"

#include "pr/count_of.h"
#include "pr/draw.h"
#include "pr/draw_picture.h"
#include "pr/string.h"

#include "examples/ui_features/theme.h"

namespace ui_features {

namespace {

constexpr PrUVec2 kPictureSize{160, 100};

// Returns the value between `from` and `to` at `at`, from 0 to 1.
uint8_t blend(uint8_t from, uint8_t to, float at) {
    return uint8_t(float(from) + (float(to) - float(from)) * at + 0.5f);
}

// Writes the texels of the picture to a read's storage: a sky from blue to pale yellow, a sun in it, and two hills.
void readPicture(void* PR_NULLABLE, PrTextureRead* read) {
    constexpr uint8_t kHigh[3] = {56, 120, 200};
    constexpr uint8_t kLow[3] = {250, 236, 190};
    constexpr uint8_t kSun[3] = {255, 214, 90};
    constexpr uint8_t kFar[3] = {74, 150, 110};
    constexpr uint8_t kNear[3] = {30, 90, 64};
    uint8_t* texel = prTextureReadStorage(read);
    for (uint32_t y = 0; y < kPictureSize.y; ++y) {
        for (uint32_t x = 0; x < kPictureSize.x; ++x, texel += 4) {
            float fx = float(x) + 0.5f;
            float fy = float(y) + 0.5f;
            float dx = fx - 112;
            float dy = fy - 38;
            bool sun = dx * dx + dy * dy < 16 * 16;
            float far = 62 + (fx - 110) * (fx - 110) / 420;
            float near = 76 + (fx - 36) * (fx - 36) / 300;
            for (uint32_t channel = 0; channel < 3; ++channel) {
                uint8_t value = blend(kHigh[channel], kLow[channel], fy / float(kPictureSize.y));
                if (sun)
                    value = kSun[channel];
                if (fy > far)
                    value = kFar[channel];
                if (fy > near)
                    value = kNear[channel];
                texel[channel] = value;
            }
            texel[3] = 255;
        }
    }
    prTextureReadComplete(read, PrStatus_Ok);
}

// The key of the movable element across the whole tree.
constexpr PrUiKey kMovableKey = 0x6d6f7661626c65;

// A trigger of an overlay: a bordered button.
UiElement trigger(UiBuilder& ui, PrLayoutNode parent, PrStringView label) {
    return ui.div(parent).h(30).px(14).flexRow().itemsCenter().rounded(6).bg(kPanel).border(1).borderColor(kBorder)
        .textSm().medium().cursorPointer().hoverBg(kStage).text(label);
}

} // namespace

const PrTextureSource* createPicture() {
    PrTextureSourceDesc desc{
        .texture = prTextureDesc2d(PrGpuFormat_Rgba8, kPictureSize, PrTextureAlpha_None),
        .read = readPicture,
    };
    return prTextureSourceCreate(&desc);
}

void pageElements(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Kinds of element",
        "The elements that a builder creates: blocks and inline spans, an element that keeps its state as it moves, "
            "and replaced elements, whose content is a picture of some kind.");

    UiElement flow = samples(ui, section(ui, page, "Block and inline"));
    UiElement s = sample(ui, flow, "ui.div(parent)", 240, 112);
    UiElement column = ui.div(s).wFull().textSm();
    for (uint32_t i = 0; i < 3; ++i)
        tint(ui, column, i, format("A block, row {}", i + 1)).px(6).py(2).mb(2);
    s = sample(ui, flow, "ui.span(parent)", 240, 112);
    UiElement para = ui.div(s).textSm();
    ui.span(para).text("Text with ");
    ui.span(para).semibold().textColor(kTones[1][2]).text("a span");
    ui.span(para).text(" inside it, which wraps with the line.");
    s = sample(ui, flow, "ui.nodeDirection(node)", 240, 112);
    UiElement probe = ui.div(s).textSm();
    PrTextDirection direction = ui.nodeDirection(probe);
    probe.text(direction == PrTextDirection_Rtl ? "This page runs right to left" : "This page runs left to right");
    note(ui, flow, "A window's root is ui.window(background), which the round creates first; the kit's window chrome "
        "creates the root of this window.");

    UiElement moving = section(ui, page, "Movable");
    UiElement r = row(ui, moving);
    if (button(ui, r, f.across ? "Move it back" : "Move it across"))
        f.across = !f.across;
    UiElement places = samples(ui, moving);
    UiElement left = sample(ui, places, "ui.movable(first, key)", 240, 112);
    UiElement right = sample(ui, places, "ui.movable(second, key)", 240, 112);
    UiElement moved = ui.movable(f.across ? right : left, kMovableKey);
    uint32_t& presses = ui.state<uint32_t>(moved);
    moved.px(12).py(8).rounded(6).bg(kTones[2][1]).textColor(kPanel).textSm().semibold().cursorPointer()
        .text(format("Pressed {}", times(presses)));
    if (moved.clicked())
        ++presses;
    note(ui, moving, "The element keeps its identity across the tree, so the count that it keeps as state goes with it "
        "to its new parent.");

    UiElement replaced = samples(ui, section(ui, page, "Replaced"));
    s = sample(ui, replaced, "ui.path(parent, path).size(48)", 200, 112);
    static constexpr PrStringView kHeartPath = "M12 21s-7-4.4-9.5-9C.8 8.6 2.8 4 7 4c2.2 0 3.7 1.2 5 3 1.3-1.8 2.8-3 "
        "5-3 4.2 0 6.2 4.6 4.5 8-2.5 4.6-9.5 9-9.5 9z";
    static constexpr UiPathPart kHeart[] = {{kHeartPath, 0}};
    ui.path(s, UiPath{.parts = kHeart, .viewBox = PrVec2{24, 24}, .color = kTones[1][1]}).size(48);
    s = sample(ui, replaced, "...currentColor = true...textColor(c)", 200, 112);
    ui.path(s, UiPath{.parts = kHeart, .viewBox = PrVec2{24, 24}, .currentColor = true}).size(48)
        .textColor(kTones[4][2]);
    if (f.picture != nullptr) {
        s = sample(ui, replaced, "ui.image(parent, {.source = picture})", 200, 112);
        ui.image(s, UiImage{.source = f.picture}).w(144).h(90).rounded(6);
    }
    s = sample(ui, replaced, "ui.drawing(parent, revision, record)", 200, 112);
    ui.drawing(s, 1, [](PrDrawRecorder* recorder) {
        static const float kHeights[] = {30, 52, 22, 64, 44, 72};
        for (uint32_t i = 0; i < countOf(kHeights); ++i) {
            float x = float(i) * 22;
            prDrawShape(recorder, prDrawGeometryRect(PrRect{x, 76 - kHeights[i], x + 16, 76}), {.color = kTones[i][1]});
        }
    }).w(128).h(76);
    s = sample(ui, replaced, "ui.replaced(parent)", 200, 112);
    ui.replaced(s).w(96).h(64).rounded(6).border(1).borderDashed().borderColor(kGuide).bg(kTones[0][0]);
    note(ui, replaced, "A replaced element is a box whose content the caller sets on the tree; the path, image and "
        "drawing elements set theirs from what they are given. Its style sizes it as it sizes any element, and fits "
        "its content as the Display page's object fit shows.");
}

void pageOverlays(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Overlays",
        "Content that floats above the page: a popup that its trigger opens, a modal dialog, and a tooltip. Each lasts "
            "while every round creates it, and the model keeps whether it is open.");

    static const PrStringView kItems[] = {"Copy", "Paste", "Delete"};
    UiElement menus = samples(ui, section(ui, page, "Popup"));
    UiElement s = sample(ui, menus, "ui.popup({.from, .anchor, .placement})", 280, 112);
    UiElement open = trigger(ui, s, "Open the menu");
    if (open.clicked())
        f.menuOpen = !f.menuOpen;
    if (f.menuOpen) {
        UiElement menu = ui.popup({
            .from = open,
            .key = 1,
            .anchor = open,
            .placement = {.side = PrAppPopupSide_Below, .align = PrAppPopupAlign_Start, .gap = 4},
        });
        menu.flexCol().p(4).minW(160).rounded(8).bg(kPanel).border(1).borderColor(kBorder).shadowLg();
        for (uint32_t i = 0; i < countOf(kItems); ++i) {
            UiElement item = ui.div(menu).px(10).py(6).rounded(4).textSm().cursorPointer().hoverBg(kHover)
                .text(kItems[i]);
            if (item.clicked()) {
                f.chosen = i + 1;
                f.menuOpen = false;
            }
        }
        if (menu.dismissed(open))
            f.menuOpen = false;
    }
    s = sample(ui, menus, "menu.dismissed(from)", 280, 112);
    UiElement chosen = ui.div(s).textSm().textColor(kTextDim);
    if (f.chosen == 0)
        chosen.text("Nothing chosen yet");
    else
        chosen.text(format("Chose {}", kItems[f.chosen - 1]));
    note(ui, menus, "Escape, or a press outside the menu and its trigger, dismisses it.");

    UiElement dialogs = samples(ui, section(ui, page, "Dialog"));
    s = sample(ui, dialogs, "ui.dialog(from, key, scrim)", 280, 112);
    UiElement show = trigger(ui, s, "Open the dialog");
    if (show.clicked())
        f.dialogOpen = true;
    if (f.dialogOpen) {
        UiElement dialog = ui.dialog(show, 2, prColorFromHexAlpha(0x1c1b1966));
        dialog.w(360).flexCol().gap(12).p(20).rounded(12).bg(kPanel).shadow2xl();
        ui.div(dialog).textLg().semibold().text("A modal dialog");
        ui.div(dialog).textSm().textColor(kTextDim).text("It takes the input of the window while it shows. Escape or "
            "a press on the scrim dismisses it.");
        UiElement actions = ui.div(dialog).flexRow().justifyEnd();
        if (button(ui, actions, "Close"))
            f.dialogOpen = false;
        if (dialog.dismissed(kPrLayoutNodeNone))
            f.dialogOpen = false;
    }

    UiElement tips = samples(ui, section(ui, page, "Tooltip"));
    s = sample(ui, tips, "if (anchor.hoveredFor(500)) ui.tooltip(anchor, key)", 320, 112);
    UiElement anchor = trigger(ui, s, "Rest the pointer here");
    if (anchor.hoveredFor(500))
        ui.tooltip(anchor, 3).px(8).py(4).rounded(4).bg(kText).textColor(kPanel).textXs().text("A tooltip below it");
    s = sample(ui, tips, "ui.tooltip(anchor, key, placement)", 320, 112);
    anchor = trigger(ui, s, "Or here, for one above");
    if (anchor.hoveredFor(500)) {
        ui.tooltip(anchor, 4, {.side = PrAppPopupSide_Above, .align = PrAppPopupAlign_Center, .gap = 6}).px(8).py(4)
            .rounded(4).bg(kText).textColor(kPanel).textXs().text("A tooltip above it");
    }
}

void pageLists(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Virtual lists",
        "A list whose rows are all of one height creates only the rows near what its scroll container shows.");

    constexpr uint32_t kCount = 100000;
    UiElement lists = samples(ui, section(ui, page, "Rows"));
    UiElement s = sample(ui, lists, "ui.visibleRows(scroll, 100000, 28)", 320, 280);
    UiElement scroll = ui.div(s).wFull().h(256).overflowYAuto().rounded(6).bg(kPanel).border(1).borderColor(kBorder);
    UiRows rows = ui.visibleRows(scroll, kCount, 28);
    for (uint32_t i = rows.first; i < rows.first + rows.count; ++i) {
        // The stripes follow the row's index: its place among the content's children moves as the list scrolls.
        UiElement row = ui.div(rows.content, i + 1).h(28).px(10).flexRow().itemsCenter().textSm();
        if (i % 2 == 0)
            row.bg(kStage);
        row.text(format("Row {}", i + 1));
    }
    s = sample(ui, lists, "rows.first, rows.count", 240, 280);
    UiElement facts = ui.div(s).flexCol().gap(4).textSm();
    ui.div(facts).text(format("{} rows", kCount));
    ui.div(facts).text(format("Rows {} to {} created", rows.first + 1, rows.first + rows.count));
    note(ui, lists, "The rows are created in order under the content that visibleRows returns, which is as tall as "
        "every row together, so the scrollbar measures the whole list.");
}

void pageOps(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Ops and places",
        "A style is a list of ops, each of which sets one property, which a style call appends. An op may apply only "
            "where the element is among its siblings, or to each of its children.");

    UiElement data = samples(ui, section(ui, page, "Styles as data"));
    static const PrUiOp kChip[] = {
        prUiOpPadding(PrUiSideFlag_X, prLayoutLengthPx(10)),
        prUiOpPadding(PrUiSideFlag_Y, prLayoutLengthPx(4)),
        prUiOpBorderRadius(PrUiCornerFlag_All, 12),
        prUiOpBackgroundColor(kTones[2][0]),
        prUiOpColor(kTones[2][3]),
        prUiOpFontWeight(600),
    };
    static const PrUiOp kLastChip[] = {prUiOpBackgroundColor(kTones[1][0]), prUiOpColor(kTones[1][3])};
    UiElement s = sample(ui, data, ".ops(kChip)", 240, 96);
    ui.div(s).textSm().ops(kChip).text("A chip");
    s = sample(ui, data, ".ops(kChip).bg(c)", 240, 96);
    ui.div(s).textSm().ops(kChip).bg(kTones[3][0]).text("A later call overrides");
    s = sample(ui, data, ".ops(kChip).last().ops(kLastChip)", 280, 96);
    UiElement chips = ui.div(s).flexRow().gap(6);
    for (uint32_t i = 0; i < 3; ++i)
        ui.div(chips).textSm().ops(kChip).text(format("{}", i + 1)).last().ops(kLastChip);

    UiElement places = section(ui, page, "Place among siblings");
    UiElement r = row(ui, places);
    label(ui, r, "Items in each sample");
    static const PrStringView kCounts[] = {"1", "2", "3", "4", "5", "6"};
    segmented(ui, r, kCounts, countOf(kCounts), &f.siblings);
    uint32_t count = f.siblings + 1;
    UiElement placed = samples(ui, places);
    s = sample(ui, placed, ".first().bg(c)", 240, 120);
    UiElement list = ui.div(s).flexRow().gap(6);
    for (uint32_t i = 0; i < count; ++i)
        tint(ui, list, 4, format("{}", i + 1)).size(28).flex().itemsCenter().justifyCenter().first().bg(kTones[0][1]);
    s = sample(ui, placed, ".notFirst().opacity(0.6f)", 240, 120);
    list = ui.div(s).flexRow().gap(6);
    for (uint32_t i = 0; i < count; ++i)
        box(ui, list, 0, format("{}", i + 1)).size(28).notFirst().opacity(0.6f);
    s = sample(ui, placed, ".last().bg(c)", 240, 120);
    list = ui.div(s).flexRow().gap(6);
    for (uint32_t i = 0; i < count; ++i)
        tint(ui, list, 4, format("{}", i + 1)).size(28).flex().itemsCenter().justifyCenter().last().bg(kTones[1][1]);
    s = sample(ui, placed, ".odd().bg(c)", 240, 200);
    list = ui.div(s).w(160).flexCol().rounded(6).border(1).borderColor(kBorder).overflowHidden().textSm();
    for (uint32_t i = 0; i < count; ++i)
        ui.div(list).px(10).py(4).text(format("Row {}", i + 1)).odd().bg(kTones[2][0]);
    s = sample(ui, placed, ".notLast().borderB()", 240, 200);
    list = ui.div(s).w(160).flexCol().rounded(6).border(1).borderColor(kBorder).bg(kPanel).textSm();
    for (uint32_t i = 0; i < count; ++i)
        ui.div(list).px(10).py(4).borderColor(kBorder).text(format("Row {}", i + 1)).notLast().borderB();
    s = sample(ui, placed, ".children().even().bg(c)", 240, 200);
    list = ui.div(s).w(160).flexCol().rounded(6).border(1).borderColor(kBorder).overflowHidden().textSm();
    list.children().even().bg(kTones[3][0]);
    for (uint32_t i = 0; i < count; ++i)
        ui.div(list).px(10).py(4).text(format("Row {}", i + 1));
    s = sample(ui, placed, ".children().notFirst() and .notLast()", 280, 120);
    UiElement joined = ui.div(s).inlineFlex();
    joined.children().notFirst().roundedS(0).borderS(0);
    joined.children().notLast().roundedE(0);
    for (uint32_t i = 0; i < count; ++i)
        card(ui, joined, format("{}", i + 1), false).px(12).py(6)
            .hover([](UiElement& e) { e.bg(kTones[0][0]).borderColor(kTones[0][2]); });
    s = sample(ui, placed, ".children().last().textColor(c).bold()", 280, 200);
    list = ui.div(s).w(160).flexCol().rounded(6).border(1).borderColor(kBorder).bg(kPanel).textSm();
    list.children().last().textColor(kTones[1][3]).bold();
    for (uint32_t i = 0; i < count; ++i)
        ui.span(ui.div(list).px(10).py(4)).text(format("Row {}", i + 1));
    note(ui, places, "A place is among the elements that the build created under the parent, and an element's ops for "
        "its children follow each child's own. What an element's descendants inherit follows its place too: the text "
        "in each row's span takes the last row's color. Which child is the last is known only at the build's end, so a "
        "child that becomes the last, or stops being it, takes its new style with no transition.");
}

} // namespace ui_features
