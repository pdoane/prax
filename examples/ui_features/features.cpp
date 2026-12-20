// The elements that ui_features's pages share.

#include "examples/ui_features/features.h"

#include "examples/ui_features/theme.h"

namespace ui_features {

void heading(UiBuilder& ui, PrLayoutNode page, PrStringView title, PrStringView about) {
    UiElement head = ui.div(page).flexCol().gap(4);
    ui.div(head).text2xl().semibold().trackingTight().text(title);
    ui.div(head).textSm().textColor(kTextDim).text(about);
}

UiElement section(UiBuilder& ui, PrLayoutNode parent, PrStringView title) {
    UiElement panel = ui.div(parent).flexCol().gap(12).p(18).bg(kPanel).rounded(8).border(1).borderColor(kBorder);
    ui.div(panel).textXs().semibold().trackingWider().uppercase().textColor(kTextFaint).text(title);
    return panel;
}

UiElement samples(UiBuilder& ui, PrLayoutNode parent) {
    return ui.div(parent).flexRow().flexWrap().gap(16);
}

UiElement sample(UiBuilder& ui, PrLayoutNode parent, PrStringView code, float width, float height) {
    UiElement card = ui.div(parent).flexCol().gap(6).w(width);
    UiElement stage = ui.div(card).minH(height).flexRow().itemsCenter().justifyCenter().gap(8).p(12).rounded(6)
        .bg(kStage).border(1).borderColor(kBorder);
    if (const KnownIssue* issue = knownIssue(code))
        stage.borderDashed().borderColor(issue->rendering == Rendering_Wrong ? kWrong : kPending);
    ui_features::code(ui, card, code);
    return stage;
}

UiElement box(UiBuilder& ui, PrLayoutNode parent, uint32_t tone, PrStringView label) {
    UiElement b = ui.div(parent).flexRow().itemsCenter().justifyCenter().minW(32).minH(32).rounded(4)
        .bg(kTones[tone][1]).textColor(kPanel).textSm().semibold();
    if (label.size > 0)
        b.text(label);
    return b;
}

UiElement tint(UiBuilder& ui, PrLayoutNode parent, uint32_t tone, PrStringView label) {
    UiElement b = ui.div(parent).rounded(4).bg(kTones[tone][0]).textColor(kTones[tone][3]).textSm();
    if (label.size > 0)
        b.text(label);
    return b;
}

UiElement row(UiBuilder& ui, PrLayoutNode parent) {
    return ui.div(parent).flexRow().flexWrap().itemsCenter().gap(8);
}

UiElement code(UiBuilder& ui, PrLayoutNode parent, PrStringView text) {
    const KnownIssue* issue = knownIssue(text);
    if (!issue)
        return ui.div(parent).ltr().fontMono().textXs().textColor(kCode).wrapAnywhere().text(text);
    UiElement column = ui.div(parent).flexCol().itemsStart().gap(4);
    ui.div(column).ltr().fontMono().textXs().textColor(kCode).wrapAnywhere().text(text);
    bool wrong = issue->rendering == Rendering_Wrong;
    UiElement mark = ui.div(column).px(6).py(2).rounded(4).textXs().bg(wrong ? kWrongTint : kPendingTint)
        .textColor(wrong ? kWrongText : kPendingText);
    ui.span(mark).semibold().text(wrong ? "Renders wrong: " : "Not applied yet: ");
    ui.span(mark).text(issue->seen);
    return column;
}

const KnownIssue* knownIssue(PrStringView code) {
    static const KnownIssue kIssues[] = {
        {".contents()", Rendering_Wrong, "a box of its own, whose padding and background show"},
        {".boxDecorationClone()", Rendering_Wrong, "sliced at the break, like .boxDecorationSlice()"},
        {".textShadow2xs()", Rendering_Pending, "no shadow"},
        {".textShadowXs()", Rendering_Pending, "no shadow"},
        {".textShadowSm()", Rendering_Pending, "no shadow"},
        {".textShadowMd()", Rendering_Pending, "no shadow"},
        {".textShadowLg()", Rendering_Pending, "no shadow"},
        {".textShadow(2, 2, 0, c)", Rendering_Pending, "no shadow"},
        {".textShadowLg(c)", Rendering_Pending, "no shadow"},
        {".transform3d()", Rendering_Pending, "the child is flattened into the card, as with .transformFlat()"},
        {".snapStart()", Rendering_Pending, "a scroll stops where it ends, at no snap position"},
        {".snapCenter()", Rendering_Pending, "a scroll stops where it ends, at no snap position"},
        {".snapEnd()", Rendering_Pending, "a scroll stops where it ends, at no snap position"},
        {".snapStart().snapAlways()", Rendering_Pending, "a scroll stops where it ends, at no snap position"},
        {".snapStart().snapNormal()", Rendering_Pending, "a scroll stops where it ends, at no snap position"},
        {".scrollP(24, Start)", Rendering_Pending, "a scroll stops where it ends, at no snap position"},
        {".scrollM(16) on each item", Rendering_Pending, "a scroll stops where it ends, at no snap position"},
    };
    for (const KnownIssue& issue : kIssues) {
        if (issue.code == code)
            return &issue;
    }
    return nullptr;
}

void note(UiBuilder& ui, PrLayoutNode parent, PrStringView text) {
    ui.div(parent).textSm().textColor(kTextDim).text(text);
}

void label(UiBuilder& ui, PrLayoutNode parent, PrStringView text) {
    ui.div(parent).textXs().textColor(kTextDim).text(text);
}

bool segmented(UiBuilder& ui, PrLayoutNode parent, const PrStringView* labels, uint32_t count, uint32_t* selected) {
    UiElement track = ui.div(parent).flexRow().p(2).gap(2).rounded(6).bg(kSidebar);
    bool changed = false;
    for (uint32_t i = 0; i < count; ++i) {
        bool chosen = *selected == i;
        UiElement segment = ui.div(track).h(26).px(12).flexRow().itemsCenter().rounded(4).textSm().cursorPointer();
        if (chosen)
            segment.bg(kPanel).textColor(kText).medium().shadowSm();
        else
            segment.textColor(kTextDim).hoverBg(kHover);
        segment.text(labels[i]);
        if (segment.clicked() && !chosen) {
            *selected = i;
            changed = true;
        }
    }
    return changed;
}

void check(UiBuilder& ui, PrLayoutNode parent, PrStringView label, bool* value) {
    UiElement line = ui.div(parent).flexRow().itemsCenter().gap(8).cursorPointer();
    UiElement b = ui.div(line).size(16).rounded(3).border(1);
    if (*value)
        b.bg(kAccent).borderColor(kAccent);
    else
        b.bg(kPanel).borderColor(kGuide);
    ui.div(line).textSm().text(label);
    if (line.clicked())
        *value = !*value;
}

bool button(UiBuilder& ui, PrLayoutNode parent, PrStringView label) {
    UiElement b = ui.div(parent).h(30).px(14).flexRow().itemsCenter().rounded(6).bg(kAccent).textColor(kAccentText)
        .textSm().medium().cursorPointer().transition().hoverOpacity(0.9f).activeScale(0.97f);
    b.text(label);
    return b.clicked();
}

UiElement card(UiBuilder& ui, PrLayoutNode parent, PrStringView label, bool disabled) {
    return ui.div(parent).px(16).py(10).rounded(8).bg(kPanel).border(1).borderColor(kBorder).textSm().transition()
        .cursorPointer().disabled(disabled).pressable().focusable().text(label);
}

String times(uint32_t count) {
    if (count == 1)
        return "1 time";
    return format("{} times", count);
}

} // namespace ui_features
