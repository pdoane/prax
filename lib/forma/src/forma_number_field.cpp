#include "pr/forma_number_field.h"

#include "pr/float.h"
#include "pr/forma_input_group.h"

#include "forma/src/forma.h"
#include "forma/src/forma_text_input.h"

namespace pr_impl {

namespace {

// The milliseconds that a press on a step button waits before it repeats, and between its repeats.
constexpr double kRepeatDelay = 400;
constexpr double kRepeatInterval = 60;

// The bytes of what the user types in a number field that the field keeps.
constexpr uint32_t kTextCapacity = 64;

// The owner of a number field's state.
constexpr char kOwner = 0;

// What a number field keeps from one round to the next: the format that writes and reads its number, the text that the
// user types while they type it, and whether the text had focus and which step button held a press in the last round.
// Its state frees the format as the field goes away.
struct NumberFieldKept {
    PrIntlNumberFormat* PR_NULLABLE format;     // of `locale`, showing `digits` fraction digits, as a percent or not
    PrIntlLocale locale;
    uint8_t digits;
    bool percent;
    char text[kTextCapacity];
    uint8_t textSize;
    bool editing;                               // the field shows the typed text, which it has not read yet
    bool focused;
    bool pressed[2];                            // the button that steps down, and the one that steps up
};

// Returns what the number field of `group` keeps.
NumberFieldKept& keptOf(UiBuilder& ui, PrLayoutNode group) {
    void* state = prUiStateWithDestroy(ui.ui(), group, &kOwner, 0, sizeof(NumberFieldKept), [](void* kept) {
        prIntlNumberFormatDestroy(static_cast<NumberFieldKept*>(kept)->format);
    });
    return *static_cast<NumberFieldKept*>(state);
}

// Returns the format of `field` in the locale of `numbers`, which `kept` makes again as the locale or the options
// change.
PrIntlNumberFormat* formatOf(NumberFieldKept& kept, const FormaNumbers& numbers, const PrFormaNumberField& field) {
    PR_ASSERT(numbers.decimal != nullptr);
    PrIntlLocale locale = prIntlNumberFormatLocale(numbers.decimal);
    if (kept.format == nullptr || kept.locale != locale || kept.digits != field.fractionDigits ||
            kept.percent != field.percent) {
        prIntlNumberFormatDestroy(kept.format);
        PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
        options.style = field.percent ? PrIntlNumberStyle_Percent : PrIntlNumberStyle_Decimal;
        options.digits.minimumFractionDigits = field.fractionDigits;
        options.digits.maximumFractionDigits = field.fractionDigits;
        kept.format = prIntlNumberFormatCreate(locale, &options);
        kept.locale = locale;
        kept.digits = field.fractionDigits;
        kept.percent = field.percent;
    }
    return kept.format;
}

// Returns `value` within the range of `field`, and rounded to the digits that it shows.
double settled(const PrFormaNumberField& field, double value) {
    if (field.max > field.min)
        value = value < field.min ? field.min : value > field.max ? field.max : value;
    double scale = prF64Pow(10, double(field.fractionDigits + (field.percent ? 2 : 0)));
    return prF64Round(value * scale) / scale;
}

// Returns the number `by` steps from `value`, from a number on the steps of `field`, which count from its minimum, or
// from zero without one, or to the nearest step beyond `value` where it is between them.
double stepped(const PrFormaNumberField& field, double step, double value, int32_t by) {
    double base = field.max > field.min ? field.min : 0;
    double at = (value - base) / step;
    double nearest = prF64Round(at);
    // A number within a hair of a step is on it.
    bool on = prF64Abs(at - nearest) < 1e-9;
    double from = on ? nearest : by > 0 ? prF64Floor(at) : prF64Ceil(at);
    return settled(field, base + (from + double(by)) * step);
}

// Creates the button of a number field in `group` that steps its number up, at its end, or down, at its start, and
// returns the steps that it takes in the current round. The button takes no focus. A press steps at once, and again as
// it repeats, and an activation that is no press, as an assistive technology's, steps once.
int32_t stepButton(UiBuilder& ui, const PrFormaTokens& t, PrLayoutNode group, NumberFieldKept& kept,
        const PrFormaNumberField& field, bool up) {
    PrUi* context = ui.ui();
    const PrFormaSizes& s = t.sizes;
    PrFormaSide end = PrFormaSide(up ? PrFormaSide_End : PrFormaSide_Start);
    PrLayoutNode addon = prFormaInputAddon(ui.handle(), group, {.key = up ? 2u : 1u, .side = end});
    float side = formaHeight(s, field.size) - 8;
    UiElement button = ui.div(addon).flex().itemsCenter().justifyCenter().size(side).mx(-s.padding * 0.5f)
        .rounded(s.radius * 0.75f).textColor(t.colors.textMuted).cursorDefault().pressable().keepsFocus();
    double value = *field.value;
    bool atEnd = field.max > field.min && (up ? value >= field.max : value <= field.min);
    if (prUiIsDisabled(context, group) || atEnd)
        button.disabled().opacity(0.5f);
    else if (button.hovered())
        button.bg(formaOver(t.colors.hover, t.colors.surface)).textColor(t.colors.text);
    formaIcon(ui, button.node(), up ? PrIconKind_Plus : PrIconKind_Minus, s.icon);
    button.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Button,
        .actions = PrSemanticActionFlag_Press,
        .name = up ? "Increase" : "Decrease",
    });
    bool& was = kept.pressed[up ? 1 : 0];
    bool held = prUiIsPressed(context, button.node(), 0);
    uint32_t repeats = prUiPressRepeats(context, button.node(), 0, kRepeatDelay, kRepeatInterval);
    uint32_t ticks = (held && !was ? 1 : 0) + repeats;
    was = held;
    if (!held && ticks == 0 && prUiActivated(context, button.node()) && !prUiClicked(context, button.node(), 0))
        ticks = 1;
    return int32_t(ticks);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaNumberField(PrUiBuilder* builder, PrLayoutNode parent, PrFormaNumberField field) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    bool bounded = field.max > field.min;
    double step = field.step > 0 ? field.step : prF64Pow(10, -double(field.fractionDigits + (field.percent ? 2 : 0)));

    PrLayoutNode group = prFormaInputGroup(builder, parent,
        {.key = field.key, .size = field.size, .invalid = field.invalid, .disabled = field.disabled});
    bool disabled = prUiIsDisabled(context, group);
    NumberFieldKept& kept = keptOf(ui, group);
    PrIntlNumberFormat* format = formatOf(kept, formaNumbers(ui, parent), field);
    double value = *field.value;

    // The button at the start, which steps down, and then the text, and then the button at the end, which steps up.
    int32_t pressed = -stepButton(ui, t, group, kept, field, false);
    // The text, which shows the number unless the user is typing it.
    PrIntlFormatted written = {};
    PrStringView typed{kept.text, kept.textSize};
    PrStringView text = kept.editing ? typed : formaNumber(format, value, &written);
    bool fraction = field.fractionDigits > 0 || field.percent;
    FormaTextInput input{
        .semantics = {.role = PrSemanticRole_SpinButton, .name = field.name},
        .key = 3,
        .text = text,
        .kind = PrAppTextInputKind(fraction ? PrAppTextInputKind_Decimal : PrAppTextInputKind_Number),
        .size = field.size,
        .invalid = field.invalid,
        .disabled = field.disabled,
    };
    if (bounded) {
        input.semantics.states = PrSemanticStateFlag_Ranged;
        input.semantics.range = PrSemanticRange{.now = value, .min = field.min, .max = field.max};
    }
    input.semantics.actions = PrSemanticActionFlag_Increment | PrSemanticActionFlag_Decrement;
    PrFormaTextChange change{};
    UiElement e = formaTextInput(ui, group, input, &change);
    PrLayoutNode node = e.node();
    pressed += stepButton(ui, t, group, kept, field, true);
    // A text longer than the field keeps is no number that it shows, and the field keeps what it can of it.
    if (change.changed) {
        size_t size = change.text.size < kTextCapacity ? change.text.size : kTextCapacity;
        prMemCopy(kept.text, change.text.data, size);
        kept.textSize = uint8_t(size);
        kept.editing = true;
    }

    // What the user typed is read as Enter is pressed or focus leaves, and is the number to step from.
    bool focused = e.focused();
    bool read = kept.editing && ((kept.focused && !focused) || prUiKeyPressed(context, node, PrAppKey_Enter, 0));
    kept.focused = focused;
    double from = value;
    if (kept.editing) {
        PrIntlNumber number = {};
        if (prIntlNumberFormatParse(format, PrStringView{kept.text, kept.textSize}, &number))
            from = settled(field, prIntlNumberToDouble(&number));
        prIntlNumberReset(&number);
    }

    // Each key is claimed in every round, so that the claims do not change with the keys pressed.
    int32_t by = pressed;
    if (prUiKeyPressed(context, node, PrAppKey_Up, 0))
        by += 1;
    if (prUiKeyPressed(context, node, PrAppKey_Down, 0))
        by -= 1;
    if (prUiKeyPressed(context, node, PrAppKey_PageUp, 0))
        by += 10;
    if (prUiKeyPressed(context, node, PrAppKey_PageDown, 0))
        by -= 10;
    double to = by != 0 ? stepped(field, step, from, by) : from;
    if (bounded && prUiKeyPressed(context, node, PrAppKey_Home, 0))
        to = field.min;
    if (bounded && prUiKeyPressed(context, node, PrAppKey_End, 0))
        to = field.max;
    bool steps = to != from || by != 0;
    if (!disabled && (read || steps)) {
        kept.editing = false;
        if (to != value)
            formaEditOnce(context, node, [&] { *field.value = to; });
    }
    prIntlFormattedReset(&written);
    return node;
}
