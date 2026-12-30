// The pages of input, memos and time.

#include "examples/ui_features/pages_input.h"

#include "pr/count_of.h"
#include "pr/min_max.h"
#include "pr/string.h"

#include "examples/ui_features/theme.h"

namespace ui_features {

namespace {

// A pad to press or point at: a bordered panel that centers what it holds.
UiElement pad(UiBuilder& ui, PrLayoutNode parent) {
    return ui.div(parent).w(uiFull()).h(88).flexCol().itemsCenter().justifyCenter().gap(2).rounded(6).bg(kPanel)
        .border(1).borderColor(kBorder).textSm().transition().cursorPointer();
}

// A text field: a bordered box that edits `text`, with `flags` and of `kind`. Returns true if the round changed it.
bool field(UiBuilder& ui, PrLayoutNode parent, String& text, PrUiTextEditFlags flags = 0,
        PrAppTextInputKind kind = PrAppTextInputKind_Text) {
    UiElement box = ui.div(parent).wFull().px(8).py(4).rounded(4).bg(kPanel).border(1).borderColor(kBorder).textSm()
        .transition();
    if (box.focusWithin())
        box.borderColor(kAccent);
    PrStringView typed{};
    if (!box.edit({.value = text, .flags = flags, .kind = kind}, &typed))
        return false;
    text = String(typed);
    return true;
}

// Returns "yes" if `on`, and "no" if not.
PrStringView yes(bool on) {
    return on ? "yes" : "no";
}

// The inputs of a memoized part: the number that it shows, and the count of its builds, which its build adds to.
struct Counter {
    uint32_t value;
    uint32_t* builds;

    bool operator==(const Counter&) const = default;

    void build(UiBuilder& ui, UiElement root) const {
        ++*builds;
        root.flexCol().itemsCenter().gap(2).px(16).py(10).rounded(6).bg(kTones[2][0]).textColor(kTones[2][3]).textSm();
        ui.div(root).semibold().text(format("Input {}", value));
        ui.div(root).textXs().text("A memoized part");
    }
};

// What a part with a result reports: whether its button was pressed.
struct Pressed {
    bool pressed;
};

// The inputs of a memoized part that returns a result: the count that it shows beside its button.
struct Tally {
    uint32_t count;

    bool operator==(const Tally&) const = default;

    Pressed build(UiBuilder& ui, UiElement root) const {
        root.flexRow().itemsCenter().gap(10);
        ui.div(root).textSm().text(format("Pressed {}", times(count)));
        return Pressed{.pressed = button(ui, root, "Press")};
    }
};

} // namespace

void pagePointer(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Pointer",
        "What an element reads of the pointer in the round: clicks, presses and the pointer over it, drags and the "
            "wheel, and where the pointer is in the element.");

    UiElement presses = samples(ui, section(ui, page, "Clicks"));
    UiElement s = sample(ui, presses, ".clicked()", 220, 112);
    UiElement p = pad(ui, s).hoverBg(kStage);
    if (p.clicked())
        ++f.clicks;
    p.text(format("Clicked {}", times(f.clicks)));
    s = sample(ui, presses, ".clickedWith(1)", 220, 112);
    p = pad(ui, s).hoverBg(kStage);
    if (p.clickedWith(1))
        ++f.secondaryClicks;
    p.text(format("Secondary clicks: {}", f.secondaryClicks));
    s = sample(ui, presses, ".clickedWith(0, &count)", 220, 112);
    p = pad(ui, s).hoverBg(kStage);
    uint32_t count = 0;
    if (p.clickedWith(0, &count))
        f.sequence = count;
    p.text(f.sequence == 0 ? String("Click once, twice or three times") : format("{} in a row", f.sequence));

    UiElement over = samples(ui, section(ui, page, "Over and pressed"));
    s = sample(ui, over, ".hovered() .pressed() .pressedWithin()", 300, 112);
    p = pad(ui, s).pressable();
    ui.div(p).px(8).py(2).rounded(4).bg(kTones[0][0]).textXs().pressable().text("Press here too");
    ui.div(p).textXs().text(format("hovered {}, pressed {}, within {}", yes(p.hovered()), yes(p.pressed()),
        yes(p.pressedWithin() && !p.pressed())));
    s = sample(ui, over, ".entered()", 220, 112);
    p = pad(ui, s);
    if (p.entered())
        ++f.entries;
    p.text(format("Entered {}", times(f.entries)));
    s = sample(ui, over, ".hoveredFor(800)", 220, 112);
    p = pad(ui, s);
    p.text(p.hoveredFor(800) ? "Rested for 800 ms" : "Rest the pointer here");
    if (p.hoveredFor(800))
        p.bg(kTones[2][0]);

    UiElement moves = samples(ui, section(ui, page, "Drags and the wheel"));
    s = sample(ui, moves, ".dragged(&drag) .cancelDrag()", 300, 112);
    UiElement column = ui.div(s).flexCol().itemsCenter().gap(10);
    UiElement track = ui.div(column).ltr().relative().w(224).h(8).rounded(4).bg(kSidebar);
    UiElement knob = ui.div(track).absolute().top(-8).left(f.knob).size(24).roundedFull().bg(kAccent).shadowSm()
        .cursorGrab().focusable().touchDrags(PrUiFlag_TouchDragX);
    PrUiDrag drag{};
    if (knob.dragged(&drag)) {
        if (!drag.moved)
            f.knobFrom = f.knob;
        f.knob = clamp(f.knob + drag.delta.x, 0.0f, 200.0f);
        if (drag.active && knob.keyPressed(PrAppKey_Escape))
            knob.cancelDrag();
        if (drag.cancelled)
            f.knob = f.knobFrom;
    }
    ui.div(column).textXs().textColor(kTextDim).text("Escape during the drag puts the knob back");
    s = sample(ui, moves, ".wheel(&delta)", 300, 112);
    UiElement field = ui.div(s).ltr().relative().w(224).h(88).rounded(6).bg(kPanel).border(1).borderColor(kBorder)
        .overflowHidden();
    PrVec2 delta{};
    if (field.wheel(&delta)) {
        f.wheel.x = clamp(f.wheel.x + delta.x, 0.0f, 200.0f);
        f.wheel.y = clamp(f.wheel.y + delta.y, 0.0f, 64.0f);
    }
    ui.div(field).absolute().left(f.wheel.x).top(f.wheel.y).size(24).roundedFull().bg(kTones[1][1]);
    note(ui, moves, "The wheel moves the dot, and the page does not scroll while the pointer is over it.");

    UiElement where = samples(ui, section(ui, page, "Where"));
    s = sample(ui, where, ".pointer(&at) .extent(&size)", 300, 112);
    p = pad(ui, s);
    PrVec2 at{};
    PrVec2 size{};
    bool pointed = p.hovered() && p.pointer(&at);
    bool sized = p.extent(&size);
    UiElement position = ui.div(p).textXs();
    if (pointed)
        position.text(format("The pointer at {}, {}", int32_t(at.x), int32_t(at.y)));
    else
        position.text("Move the pointer over the pad");
    UiElement extent = ui.div(p).textXs().textColor(kTextDim);
    if (sized)
        extent.text(format("The pad is {} by {}", int32_t(size.x), int32_t(size.y)));
    else
        extent.text("Not laid out yet");
}

void pageKeys(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Keys and focus",
        "Keys that the element with focus claims, keys that an element captures before them, the elements that take, "
            "give and keep focus, and groups whose items the arrows move between.");

    UiElement keys = samples(ui, section(ui, page, "Keys"));
    UiElement s = sample(ui, keys, ".keyPressed(key, modifiers, repeats)", 300, 160);
    UiElement grid = ui.div(s).ltr().grid().gridCols(5).gap(4).p(6).rounded(6).border(1).borderColor(kBorder)
        .pressable().focusable().transition().focusVisible([](UiElement& e) { e.ring(2, kAccent, 2, kStage); });
    if (grid.keyPressed(PrAppKey_Left, 0, true))
        f.markerX = max(f.markerX - 1, 0);
    if (grid.keyPressed(PrAppKey_Right, 0, true))
        f.markerX = min(f.markerX + 1, 4);
    if (grid.keyPressed(PrAppKey_Up, 0, true))
        f.markerY = max(f.markerY - 1, 0);
    if (grid.keyPressed(PrAppKey_Down, 0, true))
        f.markerY = min(f.markerY + 1, 2);
    for (int32_t y = 0; y < 3; ++y) {
        for (int32_t x = 0; x < 5; ++x) {
            bool marked = x == f.markerX && y == f.markerY;
            ui.div(grid).size(28).rounded(4).bg(marked ? kAccent : kStage);
        }
    }
    note(ui, keys, "Press the grid, then move the marker with the arrows, which repeat while held.");
    s = sample(ui, keys, ".keyCaptured(Escape)", 300, 160);
    UiElement panel = ui.div(s).wFull().flexCol().gap(6).p(8).rounded(6).border(1).borderColor(kBorder);
    if (panel.keyCaptured(PrAppKey_Escape)) {
        f.captured = String();
        ++f.escapes;
    }
    field(ui, panel, f.captured);
    ui.div(panel).textXs().textColor(kTextDim).text(format("Escape captured {}, ahead of the field", times(f.escapes)));

    UiElement focus = samples(ui, section(ui, page, "Focus"));
    s = sample(ui, focus, ".takeFocus()", 300, 112);
    UiElement column = ui.div(s).wFull().flexCol().gap(6);
    bool give = button(ui, column, "Focus the field");
    UiElement target = ui.div(column).wFull().px(8).py(4).rounded(4).bg(kPanel).border(1).borderColor(kBorder).textSm();
    PrStringView typed{};
    if (target.edit({.value = f.search}, &typed))
        f.search = String(typed);
    if (give)
        target.takeFocus();
    s = sample(ui, focus, ".focused() .focusWithin() .focusVisible()", 300, 112);
    UiElement holder = pad(ui, s).pressable().focusable();
    UiElement status = ui.div(holder).textXs();
    status.text(format("focused {}, within {}, visible {}", yes(holder.focused()), yes(holder.focusWithin()),
        yes(holder.focusVisible())));
    s = sample(ui, focus, ".pressFocus()", 300, 112);
    UiElement region = pad(ui, s).pressFocus().cursorDefault();
    if (region.focusWithin())
        region.borderColor(kAccent).bg(kTones[0][0]);
    ui.div(region).textXs().text("A press anywhere in the region focuses it");
    s = sample(ui, focus, ".keepsFocus()", 300, 112);
    column = ui.div(s).wFull().flexCol().gap(6);
    field(ui, column, f.search);
    UiElement options = ui.div(column).flexRow().gap(6).keepsFocus();
    static const PrStringView kWords[] = {"red", "green", "blue"};
    for (PrStringView word : kWords) {
        UiElement option = ui.div(options).px(8).py(2).rounded(10).bg(kTones[4][0]).textXs().cursorPointer()
            .pressable().text(word);
        if (option.clicked())
            f.search = String(word);
    }
    s = sample(ui, focus, ".disabled() .isDisabled()", 300, 112);
    UiElement off = pad(ui, s).disabled().opacity(0.5f).cursorNotAllowed();
    UiElement child = ui.div(off).textXs();
    child.text(format("A child of a disabled element: disabled {}", yes(child.isDisabled())));

    UiElement groups = samples(ui, section(ui, page, "Focus groups"));
    static const PrStringView kViews[] = {"Day", "Week", "Month", "Year"};
    s = sample(ui, groups, ".focusGroup(FocusGroupX, true) .focusDefault()", 360, 112);
    UiElement group = ui.div(s).flexRow().p(2).gap(2).rounded(6).bg(kSidebar) .focusGroup(PrUiFlag_FocusGroupX, true);
    for (uint32_t i = 0; i < countOf(kViews); ++i) {
        bool chosen = f.grouped == i;
        UiElement item = ui.div(group).h(26).px(12).flexRow().itemsCenter().rounded(4).textSm().cursorPointer()
            .focusDefault(chosen).focusVisible([](UiElement& e) { e.ring(2, kAccent); });
        if (chosen)
            item.bg(kPanel).medium().shadowSm();
        item.text(kViews[i]);
        if (item.clicked())
            f.grouped = i;
    }
    note(ui, groups, "Tab enters the group at the chosen item, the arrows move between its items and choose them, and "
        "Tab again leaves it.");
}

void pageEditing(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Text editing",
        "Elements that edit text that the model holds: the edit reports the new text, which the model keeps and passes "
            "back in the next round.");

    UiElement fields = samples(ui, section(ui, page, "Fields"));
    UiElement s = sample(ui, fields, ".edit({.value = text}, &changed)", 300, 96);
    field(ui, s, f.line);
    s = sample(ui, fields, ".edit({.flags = Multiline})", 300, 96);
    field(ui, s, f.lines, PrUiTextEditFlag_Multiline);
    s = sample(ui, fields, ".edit({.flags = SelectOnFocus})", 300, 96);
    field(ui, s, f.line, PrUiTextEditFlag_SelectOnFocus);
    s = sample(ui, fields, ".edit({.kind = Password})", 300, 96);
    field(ui, s, f.secret, 0, PrAppTextInputKind_Password);
    note(ui, fields, "The first and third fields edit the same text. Tab into the third to select it all.");
}

void pageMemos(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Memos and state",
        "A memo keeps a part of the build, unbuilt, while its inputs are unchanged. State that the model does not hold "
            "is kept on a node, and a node provides values to the nodes created under it.");

    UiElement memos = section(ui, page, "Memos");
    UiElement r = row(ui, memos);
    if (button(ui, r, "Change the input"))
        ++f.memoInput;
    UiElement kept = samples(ui, memos);
    UiElement s = sample(ui, kept, "ui.memo(parent, Counter{...})", 280, 112);
    ui.memo(s, Counter{.value = f.memoInput, .builds = &f.memoBuilds});
    s = sample(ui, kept, "the part's builds", 280, 112);
    ui.div(s).textSm().text(format("Built {}", times(f.memoBuilds)));
    note(ui, memos, "The page builds again as the pointer moves over its controls, and the part builds only when its "
        "input changes.");

    UiElement results = samples(ui, section(ui, page, "A memo's result"));
    s = sample(ui, results, "UiResult<Pressed> r = ui.memo(parent, Tally{...})", 360, 96);
    UiResult<Pressed> tally = ui.memo(s, Tally{.count = f.tally});
    if (tally.pressed)
        ++f.tally;

    UiElement kept2 = samples(ui, section(ui, page, "State on nodes"));
    s = sample(ui, kept2, "ui.state<uint32_t>(node)", 240, 96);
    UiElement counter = pad(ui, s).hoverBg(kStage);
    uint32_t& presses = ui.state<uint32_t>(counter);
    if (counter.clicked())
        ++presses;
    counter.text(format("Pressed {}", times(presses)));
    s = sample(ui, kept2, "ui.object<String>(node)", 240, 96);
    UiElement stars = pad(ui, s).hoverBg(kStage);
    String& trail = ui.object<String>(stars);
    if (stars.clicked())
        trail = String(format("{}*", trail.view()));
    stars.text(trail.view().size == 0 ? PrStringView("Press to add a star") : trail.view());
    note(ui, kept2, "Each lasts while the round creates its node, and leaves with the page.");

    UiElement provided = section(ui, page, "Provided values");
    r = row(ui, provided);
    label(ui, r, "The group's tone");
    static const PrStringView kTonesNames[] = {"Indigo", "Pink", "Green", "Amber"};
    segmented(ui, r, kTonesNames, countOf(kTonesNames), &f.provided);
    UiElement groupSamples = samples(ui, provided);
    s = sample(ui, groupSamples, "ui.provide<uint32_t>(group) ui.context<uint32_t>(item)", 360, 96);
    UiElement group = ui.div(s).flexRow().gap(6);
    ui.provide<uint32_t>(group) = f.provided;
    for (uint32_t i = 0; i < 4; ++i) {
        UiElement item = ui.div(group).size(36).rounded(6);
        const uint32_t* tone = ui.context<uint32_t>(item);
        item.bg(kTones[tone != nullptr ? *tone : 0][i % 2 == 0 ? 1 : 2]);
    }
}

void pageTime(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Time and progress",
        "The round's time, and the progress of an animation that a build follows: the round builds again at each frame "
            "while the animation runs.");

    if (prClockTimeIsNone(f.started))
        f.started = ui.time();
    UiElement controls = section(ui, page, "The round's time");
    UiElement r = row(ui, controls);
    if (button(ui, r, "Start again"))
        f.started = ui.time();
    label(ui, r, format("ui.time() is {} s on the app's clock", int64_t(ui.time().milliseconds / 1000)));

    UiElement progress = samples(ui, section(ui, page, "Progress"));
    UiElement s = sample(ui, progress, "ui.progress(node, {.duration = 2000})", 300, 96);
    UiElement track = ui.div(s).w(240).h(8).rounded(4).bg(kSidebar).overflowHidden();
    UiElement fill = ui.div(track).h(8).bg(kAccent);
    float done = ui.progress(fill, UiAnimation{.start = f.started, .duration = 2000, .ease = UiEase_Linear});
    fill.w(uiPct(done * 100));
    s = sample(ui, progress, "ui.animate(node, animation, 0, 200)", 300, 96);
    UiElement lane = ui.div(s).ltr().w(240).h(32).relative();
    UiElement dot = ui.div(lane).absolute().top(4).size(24).roundedFull().bg(kTones[1][1]);
    dot.left(ui.animate(dot, UiAnimation{.start = f.started, .duration = 1500, .iterations = 3, .alternate = true}, 0, 216));
    note(ui, progress, "These build again at each frame while they run, and stop once they end. An animation of "
        "opacity or a transform that the compositor plays, as the Animations page shows, runs with no build.");
}

} // namespace ui_features
