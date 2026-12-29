#include "pr/forma_date_picker.h"

#include "pr/forma_popover.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// Whether a date picker's calendar is open.
struct DatePickerState {
    bool open;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaDatePicker(PrUiBuilder* builder, PrLayoutNode parent, PrFormaDatePicker picker) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    const FormaDates& dates = formaDates(ui, parent);
    const FormaFieldContext* field = formaFieldOf(ui, parent);
    bool invalid = picker.invalid || (field != nullptr && field->invalid);
    float padding = formaPadding(s, picker.size) * 0.85f;
    UiElement e = ui.div(parent, picker.key).flex().itemsCenter().gap(s.gap).w(uiFull()).minW(0)
        .h(formaHeight(s, picker.size)).px(padding).rounded(s.radius).border(1).bg(c.surface)
        .textSize(formaTextSize(s, picker.size)).whitespaceNowrap().cursorDefault().transitionColors().pressable()
        .focusable().disabled(picker.disabled);
    bool disabled = e.isDisabled();
    DatePickerState& state = ui.state<DatePickerState>(e.node());
    if (formaFieldLabelActivated(ui, field))
        prUiSetFocus(context, e.node());
    bool hovered = !disabled && e.hovered();
    PrColor edge = invalid ? c.danger : state.open ? c.accent : hovered ? c.textMuted : c.borderStrong;
    e.borderColor(edge).shadowXs();
    formaFocusRing(e, t, e.focusVisible());
    if (disabled)
        e.bg(c.sunken).opacity(0.6f);

    int64_t day = *picker.day;
    bool chosen = day != kPrFormaDayNone;
    PrIntlFormatted text{};
    PrStringView value = chosen ? formaDate(dates.date, day, &text) : PrStringView{};
    formaIcon(ui, e.node(), PrIconKind_Calendar, s.icon).textColor(c.textMuted);
    ui.div(e).flex1().minW(0).truncate().textColor(chosen ? c.text : c.textMuted)
        .text(chosen ? value : picker.placeholder);
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Button,
        .states = PrSemanticStateFlags(invalid ? PrSemanticStateFlag_Invalid : 0),
        .actions = PrSemanticActionFlag_Press,
        .name = picker.name,
        .value = value,
    };
    formaFieldSemantics(field, semantics);
    e.semantics(semantics);
    prIntlFormattedReset(&text);

    if (disabled)
        state.open = false;
    PrLayoutNode content = prFormaPopover(builder, e.node(), {
        .open = &state.open,
        .name = semantics.name,
        .align = PrFormaAlign_Start,
    });
    if (content == kPrLayoutNodeNone)
        return e.node();
    prFormaCalendar(builder, content, {.day = picker.day, .today = picker.today});
    // The round that chooses a day still shows the calendar, and the next closes it.
    if (*picker.day != day)
        state.open = false;
    return e.node();
}
