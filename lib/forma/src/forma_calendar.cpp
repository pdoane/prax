#include "pr/forma_calendar.h"

#include "pr/forma_button.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// The weeks that a calendar shows, so that its height stays as the month changes.
constexpr uint32_t kWeeks = 6;

// What a calendar keeps: the day that has focus, or would have it, whose month it shows, the chosen day that it last
// saw, so that it shows a day that its caller chooses, and whether the day that has focus takes it as it is created, as
// after the keys move it.
struct CalendarState {
    int64_t focus;
    int64_t seen;
    bool known;
    bool moves;
};

// Returns `day` moved by `months`, on the same day of the month, or the last day of a shorter month.
int64_t addMonths(int64_t day, int64_t months) {
    PrDateTime date = prDateTimeFromDays(day);
    int64_t index = date.year * 12 + (date.month - 1) + months;
    int64_t year = index >= 0 ? index / 12 : (index - 11) / 12;
    uint32_t month = uint32_t(index - year * 12) + 1;
    uint32_t last = prDateTimeDaysInMonth(year, month);
    PrDateTime moved{.year = year, .month = uint8_t(month), .day = uint8_t(date.day < last ? date.day : last)};
    return prDateTimeToDays(moved);
}

// Returns the days from the first day of the week to the weekday of `day`.
int64_t intoWeek(int64_t day, PrDateTimeWeekday firstDay) {
    return (prDateTimeWeekdayFromDays(day) + 7 - firstDay) % 7;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaCalendar(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCalendar calendar) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    const FormaDates& dates = formaDates(ui, parent);
    int64_t today = calendar.today;
    int64_t chosen = *calendar.day;
    UiElement e = ui.div(parent, calendar.key).flexCol().gap(s.gap).disabled(calendar.disabled);
    bool disabled = e.isDisabled();
    if (disabled)
        e.opacity(0.6f);
    CalendarState& state = ui.state<CalendarState>(e.node());
    if (!state.known || chosen != state.seen) {
        state.focus = chosen != kPrFormaDayNone ? chosen : today;
        state.seen = chosen;
        state.known = true;
    }

    // The header: the buttons that show the month before and after, either side of the month's name.
    bool rtl = ui.nodeDirection(parent) == PrTextDirection_Rtl;
    PrIntlFormatted title{};
    PrStringView month = formaDate(dates.monthYear, state.focus, &title);
    UiElement header = ui.div(e).flex().itemsCenter().justifyBetween().gap(s.gap);
    PrFormaButtonStyle step{.variant = PrFormaButtonVariant_Ghost, .size = PrFormaSize_Small};
    PrFormaButton previous{
        .key = 1,
        .label = "Previous month",
        .icon = PrIconKind(rtl ? PrIconKind_ChevronRight : PrIconKind_ChevronLeft),
        .iconOnly = true,
    };
    PrFormaButton next{
        .key = 2,
        .label = "Next month",
        .icon = PrIconKind(rtl ? PrIconKind_ChevronLeft : PrIconKind_ChevronRight),
        .iconOnly = true,
    };
    PrLayoutNode before = prFormaButton(builder, header.node(), previous, step);
    ui.div(header).medium().text(month);
    PrLayoutNode after = prFormaButton(builder, header.node(), next, step);
    if (prUiActivated(context, before))
        state.focus = addMonths(state.focus, -1);
    if (prUiActivated(context, after))
        state.focus = addMonths(state.focus, 1);

    // The keys move focus among the days, and to other months.
    UiElement grid = ui.div(e).flexCol().gap(2);
    PrLayoutNode g = grid.node();
    int64_t moved = state.focus;
    int64_t back = rtl ? 1 : -1;
    if (prUiKeyPressed(context, g, PrAppKey_Left, 0))
        moved += back;
    if (prUiKeyPressed(context, g, PrAppKey_Right, 0))
        moved -= back;
    if (prUiKeyPressed(context, g, PrAppKey_Up, 0))
        moved -= 7;
    if (prUiKeyPressed(context, g, PrAppKey_Down, 0))
        moved += 7;
    if (prUiKeyPressed(context, g, PrAppKey_Home, 0))
        moved -= intoWeek(moved, dates.firstDay);
    if (prUiKeyPressed(context, g, PrAppKey_End, 0))
        moved += 6 - intoWeek(moved, dates.firstDay);
    if (prUiKeyPressed(context, g, PrAppKey_PageUp, 0))
        moved = addMonths(moved, -1);
    if (prUiKeyPressed(context, g, PrAppKey_PageDown, 0))
        moved = addMonths(moved, 1);
    if (prUiKeyPressed(context, g, PrAppKey_PageUp, PrAppModifierFlag_Shift))
        moved = addMonths(moved, -12);
    if (prUiKeyPressed(context, g, PrAppKey_PageDown, PrAppModifierFlag_Shift))
        moved = addMonths(moved, 12);
    if (moved != state.focus) {
        state.focus = moved;
        state.moves = true;
    }

    // The month's weeks, from the start of the week of its first day.
    PrDateTime shown = prDateTimeFromDays(state.focus);
    int64_t first = state.focus - (shown.day - 1);
    int64_t start = first - intoWeek(first, dates.firstDay);
    float cell = s.controlSmall + 4;
    PrIntlFormatted text{};
    PrIntlFormatted name{};
    UiElement heads = ui.div(grid).flex();
    heads.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Row});
    for (int64_t i = 0; i < 7; ++i) {
        UiElement head = ui.div(heads).w(cell).h(cell * 0.8f).flex().itemsCenter().justifyCenter()
            .textSize(s.textSmall).textColor(c.textMuted);
        head.text(formaDate(dates.weekday, start + i, &text));
        head.semantics(PrSemanticNodeDesc{
            .role = PrSemanticRole_ColumnHeader,
            .name = formaDate(dates.weekdayLong, start + i, &name),
        });
    }
    int64_t picked = kPrFormaDayNone;
    for (uint32_t week = 0; week < kWeeks; ++week) {
        UiElement row = ui.div(grid, week + 1).flex();
        row.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Row});
        for (uint32_t i = 0; i < 7; ++i) {
            int64_t day = start + int64_t(week * 7 + i);
            bool inMonth = day >= first && day < first + prDateTimeDaysInMonth(shown.year, shown.month);
            bool selected = day == chosen;
            bool focus = day == state.focus;
            UiElement d = ui.div(row, i + 1).size(cell).flex().itemsCenter().justifyCenter().rounded(s.radius)
                .cursorDefault().transitionColors().pressable();
            if (focus)
                d.focusable().focusDefault();
            if (focus && state.moves && !disabled)
                prUiSetFocus(context, d.node());
            PrColor ink = inMonth ? c.text : c.textMuted;
            if (selected)
                d.bg(c.accent).semibold();
            else if (!disabled && d.hovered())
                d.bg(formaOver(c.hover, c.surface));
            else if (day == today)
                d.bg(c.sunken);
            if (day == today && !selected)
                d.semibold();
            d.textColor(selected ? c.onAccent : ink);
            formaFocusRing(d, t, d.focusVisible());
            d.text(formaDate(dates.day, day, &text));
            PrSemanticStateFlags on = selected ? PrSemanticStateFlag_Selected : PrSemanticStateFlags(0);
            d.semantics(PrSemanticNodeDesc{
                .role = PrSemanticRole_GridCell,
                .states = PrSemanticStateFlag_Selectable | on,
                .actions = PrSemanticActionFlag_Press,
                .name = formaDate(dates.full, day, &name),
            });
            if (!disabled && prUiActivated(context, d.node()))
                picked = day;
        }
    }
    state.moves = false;
    grid.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Grid, .name = month});
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Group, .name = calendar.name});
    prIntlFormattedReset(&title);
    prIntlFormattedReset(&text);
    prIntlFormattedReset(&name);

    // A chosen day takes focus, and shows its month.
    if (picked != kPrFormaDayNone) {
        formaEditOnce(context, e.node(), [&] { *calendar.day = picked; });
        state.focus = picked;
        state.seen = picked;
        state.moves = true;
    }
    return e.node();
}
