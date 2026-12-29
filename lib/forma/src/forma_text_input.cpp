#include "forma/src/forma_text_input.h"

namespace pr_impl {

namespace {

// The characters across an input in a container that sizes to its content, HTML's default size of a text control.
constexpr uint16_t kIntrinsicCharacters = 20;

} // namespace

const FormaInputFrame* PR_NULLABLE formaInputFrameOf(UiBuilder& ui, PrLayoutNode parent) {
    PrLayoutNode provider = kPrLayoutNodeNone;
    const FormaInputFrame* group = ui.context<FormaInputFrame>(parent, 0, &provider);
    return provider == parent ? group : nullptr;
}

UiElement formaTextInput(UiBuilder& ui, PrLayoutNode parent, FormaTextInput input, PrFormaTextChange* PR_NULLABLE change) {
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    const FormaFieldContext* field = formaFieldOf(ui, parent);
    const FormaInputFrame* group = formaInputFrameOf(ui, parent);
    if (group != nullptr) {
        input.bare = true;
        input.size = group->size;
        input.invalid = input.invalid || group->invalid;
    }
    bool invalid = input.invalid || (field != nullptr && field->invalid);
    float padding = formaPadding(s, input.size) * kFormaInputPadding;
    float textSize = formaTextSize(s, input.size);
    // An input fills the width that its container resolves, and shrinks with it, or in a group the room that the
    // group's addons leave. A container that sizes to its content sizes it as HTML sizes a text control, by 20
    // characters and not by its text.
    UiElement e = ui.div(parent, input.key).relative().flex().minW(0).intrinsicChars(kIntrinsicCharacters).px(padding)
        .textSize(textSize).textColor(c.text).disabled(input.disabled);
    if (group != nullptr)
        e.flex1();
    else
        e.w(uiFull());
    // A single line sits in the middle of the control's height, or of the group's line. Lines start at the top, from as
    // many lines as the input asks for, and grow with the text.
    float padY = (formaHeight(s, input.size) - textSize * 1.5f) / 2;
    if (input.rows == 0) {
        e.itemsCenter();
        if (group == nullptr)
            e.h(formaHeight(s, input.size));
    } else
        e.itemsStart().py(padY).leading(textSize * 1.5f).minH(float(input.rows) * textSize * 1.5f + 2 * padY + 2);
    PrUi* context = ui.ui();
    bool disabled = e.isDisabled();
    bool focused = e.focused();
    bool hovered = !disabled && e.hovered();
    if (!input.bare) {
        PrColor edge = invalid ? c.danger : focused ? c.accent : hovered ? c.textMuted : c.borderStrong;
        e.rounded(s.radius).border(1).borderColor(edge).bg(c.surface).shadowXs().transitionColors();
        e.scrollM(kFormaFocusReach);
        if (focused)
            e.z(1).outline(3, formaFade(invalid ? c.danger : c.focusRing, 0.35f));
        if (disabled)
            e.bg(c.sunken);
    }
    if (disabled && group == nullptr)
        e.opacity(0.6f);
    if (formaFieldLabelActivated(ui, field))
        prUiSetFocus(context, e.node());

    // The placeholder lies over the input, under the text that the edit shows after it, and lets the pointer through.
    // The input declares it.
    if (input.text.size == 0 && input.placeholder.size > 0) {
        UiElement placeholder =
            ui.div(e).absolute().start(padding).end(padding).pointerEventsNone().textColor(c.textMuted).hideSemantics();
        if (input.rows == 0)
            placeholder.insetY(0).flex().itemsCenter().truncate();
        else
            placeholder.top(padY);
        placeholder.text(input.placeholder);
    }
    e.caretColor(c.text).selectionColor(c.selection);
    UiEdit edit{
        .value = input.text,
        .flags = PrUiTextEditFlags(input.rows != 0 ? PrUiTextEditFlag_Multiline : 0),
        .kind = input.kind,
    };
    PrFormaTextChange made{};
    made.changed = e.edit(edit, &made.text);
    if (change != nullptr)
        *change = made;

    PrSemanticNodeDesc semantics = input.semantics;
    semantics.states |= invalid ? PrSemanticStateFlag_Invalid : 0;
    semantics.value = made.changed ? made.text : input.text;
    semantics.placeholder = input.placeholder;
    formaFieldSemantics(field, semantics);
    if (semantics.name.size == 0)
        semantics.name = input.placeholder;
    e.semantics(semantics);

    // The group shows the input's focus, and a press on the group away from its controls focuses the input.
    if (group != nullptr) {
        if (focused)
            UiElement(ui.handle(), group->node).borderColor(invalid ? c.danger : c.accent).z(1)
                .outline(3, formaFade(invalid ? c.danger : c.focusRing, 0.35f));
        if (prUiIsPressed(context, group->node, 0))
            prUiSetFocus(context, e.node());
    }
    return e;
}

} // namespace pr_impl
