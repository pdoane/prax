#include "pr/forma_code_field.h"

#include "pr/ascii.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// What a code field keeps: the text that it last reported, as the user's text without what it does not take, which
// stays valid until the round ends.
struct CodeState {
    char text[kPrFormaCodeLengthMax];
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaCodeField(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCodeField code,
        PrFormaTextChange* PR_NULLABLE change) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    const FormaFieldContext* field = formaFieldOf(ui, parent);
    bool invalid = code.invalid || (field != nullptr && field->invalid);
    uint32_t length = code.length == 0 ? 6 : code.length;
    length = length < kPrFormaCodeLengthMax ? length : kPrFormaCodeLengthMax;
    uint32_t group = code.group == 0 ? length : code.group;
    PrStringView text = code.text;
    text.size = text.size < length ? text.size : length;

    // The edit lies over the boxes, unseen, and takes the keys, the text that the user types or pastes, and presses. A
    // code reads left to right, as the message that it comes in writes it, whatever the direction of the text around
    // it.
    UiElement e =
        ui.div(parent, code.key).relative().flex().wFit().itemsCenter().gap(s.gap).ltr().disabled(code.disabled);
    UiElement input = ui.div(e).absolute().inset(0).overflowHidden().whitespaceNowrap().textColor(PrColor{});
    bool disabled = e.isDisabled();
    bool focused = input.focused();
    PrLayoutNode control = input.node();
    if (formaFieldLabelActivated(ui, field))
        prUiSetFocus(context, control);
    // The caret stays at the end, so the keys that would move it do nothing.
    static const PrAppKey kMoves[] = {
        PrAppKey_Left, PrAppKey_Right, PrAppKey_Home, PrAppKey_End, PrAppKey_Up, PrAppKey_Down,
    };
    for (PrAppKey key : kMoves)
        prUiKeyPressed(context, control, key, 0);
    input.caretColor(PrColor{}).selectionColor(PrColor{});
    UiEdit edit{
        .value = text,
        .kind = PrAppTextInputKind(code.letters ? PrAppTextInputKind_Text : PrAppTextInputKind_OneTimeCode),
    };
    PrStringView typed{};
    PrFormaTextChange made{};
    if (input.edit(edit, &typed)) {
        CodeState& state = ui.state<CodeState>(control);
        uint32_t kept = 0;
        for (uint32_t i = 0; i < typed.size && kept < length; ++i) {
            char ch = typed.data[i];
            if (prAsciiIsDigit(ch) || (code.letters && prAsciiIsLetter(ch)))
                state.text[kept++] = ch;
        }
        PrStringView next{state.text, kept};
        made = PrFormaTextChange{.changed = next != text, .text = next};
    }
    if (change != nullptr)
        *change = made;
    if (made.changed)
        text = made.text;
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Textbox,
        .states = PrSemanticStateFlags(invalid ? PrSemanticStateFlag_Invalid : 0),
        .name = code.name,
        .value = text,
    };
    formaFieldSemantics(field, semantics);
    input.semantics(semantics);

    // The boxes, joined in their groups. The next box to fill, or the last once all are, is lit while the field has
    // focus, and shows the caret while it is empty. They show what the field declares, so they declare nothing.
    float side = s.control;
    uint32_t next = text.size < length ? uint32_t(text.size) : length - 1;
    PrLayoutNode row = kPrLayoutNodeNone;
    for (uint32_t i = 0; i < length; ++i) {
        if (i % group == 0) {
            if (i > 0) {
                UiElement dash = ui.div(e).pointerEventsNone().textColor(c.textMuted).hideSemantics();
                formaIcon(ui, dash.node(), PrIconKind_Minus, s.icon);
            }
            row = ui.div(e).flex().pointerEventsNone().hideSemantics().node();
        }
        bool first = i % group == 0;
        bool last = i % group == group - 1 || i == length - 1;
        bool lit = focused && !disabled && i == next;
        UiElement box = ui.div(row).relative().size(side).flex().itemsCenter().justifyCenter().border(1)
            .bg(c.surface).textSize(s.textSize * 1.15f).medium().textColor(c.text).transitionColors();
        if (!first)
            box.ms(-1);
        if (first)
            box.roundedS(s.radius);
        if (last)
            box.roundedE(s.radius);
        PrColor edge = invalid ? c.danger : lit ? c.accent : c.borderStrong;
        box.borderColor(edge);
        // The lit box's border and ring show over the box beside it.
        if (lit)
            box.z(1).outline(3, formaFade(invalid ? c.danger : c.focusRing, 0.35f));
        if (disabled)
            box.bg(c.sunken).opacity(0.6f);
        if (i < text.size)
            box.text(PrStringView{text.data + i, 1});
        else if (lit)
            ui.div(box).w(1).h(s.textSize * 1.2f).bg(c.text);
    }
    return e.node();
}
