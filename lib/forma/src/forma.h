// What Forma's widgets share: the address that keeps their contexts and state apart from other libraries', the tokens
// that a widget looks as, and the parts of a look that several widgets take.

#pragma once

#include "pr/date_time.h"
#include "pr/forma.h"
#include "pr/icon.h"
#include "pr/intl_date_format.h"
#include "pr/intl_number.h"
#include "pr/semantic.h"
#include "pr/ui_element.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The address that Forma's signals are kept under (prUiSignal).
inline constexpr uint8_t kFormaOwner = 0;

// Returns the tokens that widgets created under `parent` look as (prFormaTokensAt).
const PrFormaTokens& formaTokens(UiBuilder& ui, PrLayoutNode parent);

// Returns `top` laid over `bottom`, which is opaque, as source-over compositing in sRGB does.
PrColor formaOver(PrColor top, PrColor bottom);

// Returns `color` with its alpha multiplied by `alpha`.
PrColor formaFade(PrColor color, float alpha);

// Returns the height of a control of `size`, and the padding before and after its text.
float formaHeight(const PrFormaSizes& sizes, PrFormaSize size);
float formaPadding(const PrFormaSizes& sizes, PrFormaSize size);

// Returns the size of a control's label at `size`.
float formaTextSize(const PrFormaSizes& sizes, PrFormaSize size);

// The colors of a tone: its solid fill and the text on it, and its soft fill, the text on that, and the soft fill's
// edge.
struct FormaToneColors {
    PrColor solid;
    PrColor onSolid;
    PrColor soft;
    PrColor softText;
    PrColor softEdge;
};

// Returns the colors of `tone` in the scheme of `tokens`.
FormaToneColors formaTone(const PrFormaTokens& tokens, PrFormaTone tone);

// How far a control's focus ring reaches past its border box, which a scroll that brings the control into view shows
// with it.
constexpr float kFormaFocusReach = 4;

// How many times a second an animation that shows that content is on its way changes, as the compositor plays it: a
// spinner's turn and a progress bar's sweep, which move, and a skeleton's pulse, which fades slowly. They run in the
// background of what the user does, and need not follow the display's rate.
constexpr float kFormaMotionRate = 30;
constexpr float kFormaPulseRate = 20;

// The speed, in px per millisecond, past which a drag that lets go throws what it moved, as a flick on to the next
// slide or a drawer flung shut.
constexpr float kFormaFling = 0.5f;

// The way that a chevron points: down, up, or toward the start or the end of the line, which the direction of its text
// decides.
enum {
    FormaChevron_Down,
    FormaChevron_Up,
    FormaChevron_Start,
    FormaChevron_End,
};
typedef uint8_t FormaChevron;

// Creates an icon of the set (pr/icon.h) under `parent`, a square of `size` px in the color of its text, which it takes
// from around it unless the caller sets it. It takes no space beyond its size, and declares nothing.
UiElement formaIcon(UiBuilder& ui, PrLayoutNode parent, PrIconKind icon, float size, PrUiKey key = 0);

// Creates a chevron icon under `parent`, as formaIcon does, pointing `way`.
UiElement formaChevron(UiBuilder& ui, PrLayoutNode parent, FormaChevron way, float size);

// Rings `e` in the focus ring, an outline apart from its border, if the focus of the control that `e` is part of shows,
// and raises `e` over its siblings while it shows: a flex or grid item paints whole, its outline too, so that a later
// sibling would cover the ring. A scroll that brings `e` into view shows the ring with it, shown or not
// (UiElement::scrollM).
void formaFocusRing(UiElement& e, const PrFormaTokens& tokens, bool shown);

// Lets the keys that scroll reach `e`, a scroll container, while it scrolls along `axes`: it takes focus, which Tab
// reaches, and rings it while its focus shows. Returns true if it scrolls.
bool formaScrollFocus(UiBuilder& ui, UiElement& e, const PrFormaTokens& tokens, PrUiAxisFlags axes);

// The containers whose items are choices, which their items must be created under.
enum {
    FormaChoicesKind_Radio,
    FormaChoicesKind_Segmented,
    FormaChoicesKind_ToggleGroup,
    FormaChoicesKind_Tabs,
};
typedef uint8_t FormaChoicesKind;

// What a container of choices provides to its items: its kind, and the size of its items.
struct FormaChoices {
    FormaChoicesKind kind;
    PrFormaSize size;
};

// Makes `container` provide its items a container of `kind`, whose items are of `size`. The container is a focus group
// whose arrows of `axes` move between its items, and that selects the item that they move to if `selects`
// (PrUiFlag_FocusGroup).
void formaProvideChoices(UiBuilder& ui, UiElement& container, FormaChoicesKind kind, PrFormaSize size, PrUiFlags axes,
    bool selects);

// Returns what `container` provides to its items, asserting that it is a container of `kind`, so that an item is
// created under its container itself.
const FormaChoices& formaChoicesOf(UiBuilder& ui, PrLayoutNode container, FormaChoicesKind kind);

// Makes the virtual list of the rows that a widget creates as `desc` says, along Y, with an overscan of four rows, and
// provides it to them, from its parent, or else from its container.
PrUiVirtualList* formaProvideRows(UiBuilder& ui, PrUiVirtualListDesc desc);

// Returns the virtual list that `parent` provides to its rows, or null if it provides none.
PrUiVirtualList* PR_NULLABLE formaRowsOf(UiBuilder& ui, PrLayoutNode parent);

// Creates the element of a row under `parent`: the virtual list's item `index`, for a parent that provides one, or else
// an element keyed by `key`. Opens it and returns it.
PrLayoutNode formaRow(UiBuilder& ui, PrLayoutNode parent, PrUiKey key, uint32_t index);

// What a field provides to the control created in it: its label and the node that shows it, its message, the error or
// else the description, and whether the value is invalid and required.
struct FormaFieldContext {
    PrStringView label;
    PrStringView message;
    PrLayoutNode labelNode;
    bool invalid;
    bool required;
};

// Returns the field that `parent` is the control's place of, or null if it is none.
const FormaFieldContext* PR_NULLABLE formaFieldOf(UiBuilder& ui, PrLayoutNode parent);

// Adds what `field` says of its control to the control's semantics: its label as the name, if the control has none of
// its own, its message as the description, and its states.
void formaFieldSemantics(const FormaFieldContext* PR_NULLABLE field, PrSemanticNodeDesc& semantics);

// Returns true if a click on the label of `field` activated it in the current round.
bool formaFieldLabelActivated(UiBuilder& ui, const FormaFieldContext* PR_NULLABLE field);

// What a floating widget keeps on the element that it floats from, under its kind (FormaFloatKind), and what a widget
// that shows and hides a part of itself keeps on itself: whether it is open, unless the caller binds that, whether
// Escape dismissed it, as it does a tooltip until the pointer and the focus leave its anchor, whether it showed in the
// last round that asked, and the time at which it began to show, from which it animates in.
struct FormaFloat {
    bool open;
    bool dismissed;
    bool shown;
    PrClockTime shownAt;
};

// Notes whether the widget of `kept` shows in the current round, and returns the time at which it began to show.
PrClockTime formaShownAt(UiBuilder& ui, FormaFloat& kept, bool shows);

// Animates `e` in from `away` as Forma's widgets enter, over 150 milliseconds that slow as they end, from `shownAt`, as
// the compositor plays it (UiElement::animateIn).
void formaEnter(UiElement& e, PrClockTime shownAt, UiAway away);

// The floating widgets of Forma, which key their portals and their state apart from one another's on the same element.
enum {
    FormaFloatKind_Popover = 1,
    FormaFloatKind_Menu,
    FormaFloatKind_ContextMenu,
    FormaFloatKind_Select,
    FormaFloatKind_Combobox,
    FormaFloatKind_Tooltip,
    FormaFloatKind_HoverCard,
    FormaFloatKind_Dialog,
    FormaFloatKind_Sheet,
    FormaFloatKind_CommandDialog,
    FormaFloatKind_Navigation,
    FormaFloatKind_Chart,
    FormaFloatKind_Toaster,
};
typedef uint8_t FormaFloatKind;

// Returns the key, unique among the context's portals, of the portal of `kind` and `key` that floats from `from`.
PrUiKey formaPortalKey(UiBuilder& ui, PrLayoutNode from, FormaFloatKind kind, PrUiKey key);

// Returns where a widget floats from what it floats against, in the direction of the text of `from`: on `side` of it,
// `gap` px from it, aligned by `align`, flipping and sliding to stay on the display. Its anchor rect is empty, for a
// popup that floats against a node (UiPopup::anchor).
PrAppPopupPlacement formaPlacement(UiBuilder& ui, PrLayoutNode from, PrFormaSide side, PrFormaAlign align, float gap);

// The option that a field makes active in a list it controls, as a combobox's or a command menu's, while focus stays in
// the field: the list, whether it virtualizes, the active option, or none, or for a list that virtualizes, its index,
// whether the next enabled option to be created takes the place of the active one, as the first does as the text
// changes, whether the active option scrolls into view, as it does once the keys make it active, and whether it is
// chosen, as Enter chooses it. The field asks, and the option does it as it is created, since an option that the field
// asks of may not be created yet. The steps that the field asks of a list that virtualizes wait for the list, which
// counts its options: they reach options by index, and an option that is disabled passes the place on to the next in
// the way of the step, as it is created.
struct FormaActiveList {
    PrLayoutNode list;
    bool virtualized;
    PrLayoutNode active;
    uint32_t index;
    bool indexed;                   // `index` is the active option of a list that virtualizes
    int32_t steps;                  // the steps that wait for a list that virtualizes, forward and back
    int32_t heading;                // the way that the place goes on past a disabled option: 1, -1 or 0
    uint32_t count;                 // the options of a list that virtualizes, as the last round counted them
    uint32_t passed;                // the disabled options that the place went on past since an option took it
    bool takesFirst;
    bool reveals;
    bool chosen;
};

// Returns true if `state` has an active option.
bool formaActiveAny(const FormaActiveList& state);

// Forgets the active option of `state`.
void formaActiveClear(FormaActiveList& state);

// Forgets the active option of `state` if it is not in the last round's list, as when the text no longer suggests it.
void formaActiveKeep(UiBuilder& ui, FormaActiveList& state);

// Makes the option that `step` reaches from the active one active, wrapping, and scrolls it into view.
void formaActiveStep(UiBuilder& ui, FormaActiveList& state, PrUiStep step);

// Makes `list` the list of `state` for the round, and `rows` its virtual list, for a list that virtualizes, which takes
// the steps that wait for it, and scrolls to the option that the round makes active or chooses.
void formaActiveList(UiBuilder& ui, FormaActiveList& state, PrLayoutNode list, PrUiVirtualList* PR_NULLABLE rows);

// Lets `row`, the option at `index` of the list that `field` controls, take its part: it becomes active as the first
// option to take the place, or as the pointer moves onto it, and while active it is the field's active descendant,
// scrolls into view if asked, and is chosen if asked. Returns true if it is active.
bool formaActiveOption(UiBuilder& ui, FormaActiveList& state, PrLayoutNode field, UiElement& row, uint32_t index);

// Creates the header of a dialog or a sheet in `e`, its title and the description below it, the title clear of the
// close button if the dialog `closes` by one.
void formaDialogHeader(UiBuilder& ui, UiElement& e, const PrFormaTokens& tokens, PrStringView title,
    PrStringView description, bool closes);

// Declares that `trigger`, unless it is none, opens a dialog, whether `dialog`, the dialog's node or none while it is
// closed, is open, and that it controls it.
void formaDialogTrigger(UiBuilder& ui, PrLayoutNode trigger, PrLayoutNode dialog);

// Creates the close button at the corner of a dialog or a sheet, `inset` px from its top and its end, after its content
// in the order of Tab, so that focus starts at what it is for. Returns true if the button was activated.
bool formaDialogCloser(UiBuilder& ui, UiElement& e, const PrFormaTokens& tokens, float inset);

// Styles `e` as the root of what floats from another node, whose text and cursor it inherits as the portal's content
// (prUiPortal): the forma's body text, its size, weight, slant, leading, spacing, wrapping, color, alignment to the
// start, numerals, case and indent, and the arrow, in place of what a trigger and the nodes around it give, which keeps
// only the direction of the text.
void formaFloatText(UiElement& e, const PrFormaTokens& tokens);

// Styles `e` as a raised panel that floats above the canvas: the text of the forma, the surface, a border, large
// corners and a deep shadow.
void formaPanel(UiElement& e, const PrFormaTokens& tokens);

// Where a panel is before it enters (formaEnter): transparent, and a little above where it rests.
constexpr UiAway kFormaPanelAway{.opacity = 0, .translateY = -4};

// How a forma writes dates in its locale, each of a day: its month and year, its weekday, short and long, its number in
// its month, the whole date with its weekday, and the date. And the day that a week starts on, and the time zone whose
// clock says what day it is.
struct FormaDates {
    PrIntlDateTimeFormat* PR_NULLABLE monthYear;
    PrIntlDateTimeFormat* PR_NULLABLE weekday;
    PrIntlDateTimeFormat* PR_NULLABLE weekdayLong;
    PrIntlDateTimeFormat* PR_NULLABLE day;
    PrIntlDateTimeFormat* PR_NULLABLE full;
    PrIntlDateTimeFormat* PR_NULLABLE date;
    PrDateTimeWeekday firstDay;
    PrTimeZone timeZone;
};

// Returns how the forma that widgets created under `parent` take writes dates.
const FormaDates& formaDates(UiBuilder& ui, PrLayoutNode parent);

// How a forma writes numbers in its locale: in full, and short, as 12K for 12,000.
struct FormaNumbers {
    PrIntlNumberFormat* PR_NULLABLE decimal;
    PrIntlNumberFormat* PR_NULLABLE compact;
};

// Returns how the forma that widgets created under `parent` take writes numbers.
const FormaNumbers& formaNumbers(UiBuilder& ui, PrLayoutNode parent);

// Writes `day`, as days since 1970-01-01, in `format` to `out`, in place of what it held, and returns the text, which
// lasts until `out` changes. The caller resets `out` (prIntlFormattedReset).
PrStringView formaDate(const PrIntlDateTimeFormat* format, int64_t day, PrIntlFormatted* out);

// Writes `value` in `format` to `out`, in place of what it held, and returns the text, which lasts until `out` changes.
// The caller resets `out` (prIntlFormattedReset).
PrStringView formaNumber(PrIntlNumberFormat* format, double value, PrIntlFormatted* out);

// Writes a gesture that changes a bound value at once: begins it on `control`, runs `change`, and commits it
// (prUiEdit).
template <typename Fn>
void formaEditOnce(PrUi* ui, PrLayoutNode control, Fn&& change) {
    prUiEdit(ui, control, PrUiEditPhase_Begin);
    change();
    prUiEdit(ui, control, PrUiEditPhase_Change);
    prUiEdit(ui, control, PrUiEditPhase_Commit);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
