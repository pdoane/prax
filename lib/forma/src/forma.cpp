#include "pr/forma.h"
#include "forma/src/forma.h"

#include "pr/assert.h"
#include "pr/color_space.h"
#include "pr/date_time.h"
#include "pr/hash.h"
#include "pr/intl_date_format.h"
#include "pr/intl_number.h"
#include "pr/intl_region.h"
#include "pr/locale_id.h"
#include "pr/locale_preferences.h"
#include "pr/mem.h"
#include "pr/time.h"
#include "pr/time_zones.h"

namespace pr_impl {

// A theme, and its tokens in a light and a dark scheme, and a locale, and the formats of its dates. The generation
// counts the changes of the theme and the locale, so that what a node provides changes with it, and a build kept while
// its contexts hold builds again.
struct Forma {
    PrFormaTheme theme;
    PrFormaTokens tokens[2];
    PrFormaLocale locale;
    FormaDates dates;
    FormaNumbers numbers;
    uint32_t generation;
};

namespace {

// What a node provides: the forma, and the generation of its theme that the round sees.
PR_NO_PADDING_BEGIN
struct Provided {
    const Forma* forma;
    uint32_t generation;
    uint32_t _pad;
};
PR_NO_PADDING_END

constexpr PrColor kWhite = {1, 1, 1, 1};

// The colors of a chart's series in each look: blue, orange, aqua, yellow, magenta, green, violet and red, each a step
// that stands apart from the surface, and from its neighbors to eyes that see fewer colors.
constexpr PrColor kSeriesLight[kPrFormaSeriesCount] = {
    prColorFromHex(0x257de0),
    prColorFromHex(0xf47230),
    prColorFromHex(0x00b894),
    prColorFromHex(0xf2a600),
    prColorFromHex(0xee7fac),
    prColorFromHex(0x008a17),
    prColorFromHex(0x6a4ce2),
    prColorFromHex(0xec4647),
};
constexpr PrColor kSeriesDark[kPrFormaSeriesCount] = {
    prColorFromHex(0x338ced),
    prColorFromHex(0xe76624),
    prColorFromHex(0x00a888),
    prColorFromHex(0xd28e05),
    prColorFromHex(0xe24d8b),
    prColorFromHex(0x0aac23),
    prColorFromHex(0x9887ef),
    prColorFromHex(0xeb6263),
};

// Returns the OKLCH color of `lightness`, `chroma` and `hue` in degrees, mapped into sRGB.
PrColor oklch(float lightness, float chroma, float hue) {
    const double lch[3] = {double(lightness), double(chroma), double(hue)};
    double srgb[3];
    prColorConvert(PrColorSpace_Oklch, PrColorSpace_Srgb, lch, srgb);
    return prColorGamutMap(PrColor{float(srgb[0]), float(srgb[1]), float(srgb[2]), 1}, PrColorSpace_Srgb, 1);
}

// Writes the tonal ramp of `hue` over the default ladder.
void ramp(PrFormaHue hue, PrColor* out) {
    prColorTonalRamp(hue.hue, hue.chroma, prColorTonalLadderDefault(), PrColorSpace_Srgb, out);
}

// The colors of a light look: white surfaces on a canvas a step darker, and the accent at a tone that white text reads
// on.
PrFormaColors lightColors(const PrFormaRamps& r) {
    PrFormaColors colors{
        .canvas = r.neutral[0],
        .surface = kWhite,
        .sunken = r.neutral[1],
        .border = r.neutral[2],
        .borderStrong = r.neutral[3],
        .text = r.neutral[10],
        .textMuted = r.neutral[7],
        .textDisabled = r.neutral[4],
        .hover = formaFade(r.neutral[10], 0.05f),
        .pressed = formaFade(r.neutral[10], 0.1f),
        .accent = r.accent[6],
        .accentHover = r.accent[7],
        .accentPressed = r.accent[8],
        .onAccent = kWhite,
        .accentSoft = r.accent[1],
        .accentSoftText = r.accent[8],
        .danger = r.danger[6],
        .dangerHover = r.danger[7],
        .dangerPressed = r.danger[8],
        .onDanger = kWhite,
        .success = r.success[7],
        .warning = r.warning[6],
        .focusRing = r.accent[4],
        .selection = formaFade(r.accent[4], 0.35f),
    };
    for (uint32_t i = 0; i < kPrFormaSeriesCount; ++i)
        colors.series[i] = kSeriesLight[i];
    return colors;
}

// The colors of a dark look: surfaces darker than the ramps reach, a step lighter than the canvas, light text, and the
// accent a tone lighter than in the light look, so that it stands out from the dark as much.
PrFormaColors darkColors(const PrFormaTheme& theme, const PrFormaRamps& r) {
    float hue = theme.neutral.hue;
    float chroma = theme.neutral.chroma * 0.6f;
    PrFormaColors colors{
        .canvas = oklch(0.16f, chroma, hue),
        .surface = oklch(0.205f, chroma, hue),
        .sunken = oklch(0.13f, chroma, hue),
        .border = oklch(0.29f, chroma, hue),
        .borderStrong = oklch(0.37f, chroma, hue),
        .text = oklch(0.96f, chroma, hue),
        .textMuted = oklch(0.72f, chroma, hue),
        .textDisabled = oklch(0.48f, chroma, hue),
        .hover = formaFade(kWhite, 0.06f),
        .pressed = formaFade(kWhite, 0.11f),
        .accent = r.accent[5],
        .accentHover = r.accent[4],
        .accentPressed = r.accent[6],
        .onAccent = kWhite,
        .accentSoft = oklch(0.32f, theme.accent.chroma * 0.45f, theme.accent.hue),
        .accentSoftText = r.accent[2],
        .danger = r.danger[5],
        .dangerHover = r.danger[4],
        .dangerPressed = r.danger[6],
        .onDanger = kWhite,
        .success = r.success[4],
        .warning = r.warning[3],
        .focusRing = r.accent[4],
        .selection = formaFade(r.accent[5], 0.45f),
    };
    for (uint32_t i = 0; i < kPrFormaSeriesCount; ++i)
        colors.series[i] = kSeriesDark[i];
    return colors;
}

// The sizes of each density, with the theme's radius scaled to them.
PrFormaSizes sizes(const PrFormaTheme& theme) {
    switch (theme.density) {
        case PrFormaDensity_Compact:
            return PrFormaSizes{
                .control = 28,
                .controlSmall = 24,
                .controlLarge = 34,
                .padding = 10,
                .gap = 6,
                .textSize = 13,
                .textSmall = 12,
                .radius = theme.radius * 0.85f,
                .radiusLarge = theme.radius * 1.7f,
                .check = 14,
                .icon = 14,
            };
        case PrFormaDensity_Spacious:
            return PrFormaSizes{
                .control = 44,
                .controlSmall = 36,
                .controlLarge = 52,
                .padding = 18,
                .gap = 12,
                .textSize = 16,
                .textSmall = 14,
                .radius = theme.radius * 1.15f,
                .radiusLarge = theme.radius * 2.3f,
                .check = 18,
                .icon = 18,
            };
        default:
            return PrFormaSizes{
                .control = 36,
                .controlSmall = 30,
                .controlLarge = 44,
                .padding = 14,
                .gap = 8,
                .textSize = 14,
                .textSmall = 12,
                .radius = theme.radius,
                .radiusLarge = theme.radius * 2,
                .check = 16,
                .icon = 16,
            };
    }
}

// Resolves the forma's theme into its tokens in each scheme.
void resolve(Forma& forma) {
    PrFormaRamps ramps{};
    ramp(forma.theme.neutral, ramps.neutral);
    ramp(forma.theme.accent, ramps.accent);
    ramp(forma.theme.danger, ramps.danger);
    ramp(forma.theme.success, ramps.success);
    ramp(forma.theme.warning, ramps.warning);
    PrFormaSizes size = sizes(forma.theme);
    forma.tokens[0] = PrFormaTokens{.colors = lightColors(ramps), .sizes = size, .ramps = ramps, .dark = false};
    forma.tokens[1] = PrFormaTokens{.colors = darkColors(forma.theme, ramps), .sizes = size, .ramps = ramps, .dark = true};
    ++forma.generation;
}

// Destroys the formats of the dates and numbers of the forma.
void releaseFormats(Forma& forma) {
    FormaDates& d = forma.dates;
    PrIntlDateTimeFormat* formats[] = {d.monthYear, d.weekday, d.weekdayLong, d.day, d.full, d.date};
    for (PrIntlDateTimeFormat* format : formats)
        prIntlDateTimeFormatDestroy(format);
    d = FormaDates{};
    prIntlNumberFormatDestroy(forma.numbers.decimal);
    prIntlNumberFormatDestroy(forma.numbers.compact);
    forma.numbers = FormaNumbers{};
}

// Makes the formats of the dates and numbers of the forma's locale, in place of those it had.
void localize(Forma& forma) {
    releaseFormats(forma);
    FormaDates& d = forma.dates;
    // The grid of a calendar is Gregorian, so its names are too, and they name days at midnight in UTC.
    PrIntlDateTimeFormatOptions base{.calendar = PrCalendar_Gregory, .timeZone = PrTimeZone_UTC};
    PrIntlDateTimeFormatOptions options = base;
    options.year = PrIntlDateNumeric_Numeric;
    options.month = PrIntlDateMonth_Long;
    d.monthYear = prIntlDateTimeFormatCreate(forma.locale.locale, &options);
    options = base;
    options.weekday = PrIntlDateText_Short;
    d.weekday = prIntlDateTimeFormatCreate(forma.locale.locale, &options);
    options.weekday = PrIntlDateText_Long;
    d.weekdayLong = prIntlDateTimeFormatCreate(forma.locale.locale, &options);
    options = base;
    options.day = PrIntlDateNumeric_Numeric;
    d.day = prIntlDateTimeFormatCreate(forma.locale.locale, &options);
    options = base;
    options.dateStyle = PrIntlDateStyle_Full;
    d.full = prIntlDateTimeFormatCreate(forma.locale.locale, &options);
    options.dateStyle = PrIntlDateStyle_Long;
    d.date = prIntlDateTimeFormatCreate(forma.locale.locale, &options);
    PrStringView tag = prIntlLocaleTag(forma.locale.locale);
    PrLocalePreferences preferences = prLocalePreferencesFromId(tag);
    d.firstDay = prIntlRegionWeek(prLocalePreferencesRegion(tag, &preferences)).firstDay;
    d.timeZone = forma.locale.timeZone;
    PrIntlNumberFormatOptions number = prIntlNumberFormatOptionsDefault();
    forma.numbers.decimal = prIntlNumberFormatCreate(forma.locale.locale, &number);
    number.notation = PrIntlNotation_Compact;
    number.compactDisplay = PrIntlCompactDisplay_Short;
    forma.numbers.compact = prIntlNumberFormatCreate(forma.locale.locale, &number);
    ++forma.generation;
}

// Returns whether the forma shows its dark tokens in `ui`'s round.
bool showsDark(const Forma& forma, const PrUi* ui) {
    switch (forma.theme.scheme) {
        case PrFormaScheme_Light:
            return false;
        case PrFormaScheme_Dark:
            return true;
        default:
            return prUiUserPreferences(ui).colorScheme == PrAppColorScheme_Dark;
    }
}

} // namespace

const PrFormaTokens& formaTokens(UiBuilder& ui, PrLayoutNode parent) {
    return *prFormaTokensAt(ui.handle(), parent);
}

PrColor formaOver(PrColor top, PrColor bottom) {
    float a = top.a;
    return PrColor{
        top.r * a + bottom.r * (1 - a),
        top.g * a + bottom.g * (1 - a),
        top.b * a + bottom.b * (1 - a),
        bottom.a,
    };
}

PrColor formaFade(PrColor color, float alpha) {
    return PrColor{color.r, color.g, color.b, color.a * alpha};
}

float formaHeight(const PrFormaSizes& sizes, PrFormaSize size) {
    switch (size) {
        case PrFormaSize_Small:
            return sizes.controlSmall;
        case PrFormaSize_Large:
            return sizes.controlLarge;
        default:
            return sizes.control;
    }
}

float formaPadding(const PrFormaSizes& sizes, PrFormaSize size) {
    switch (size) {
        case PrFormaSize_Small:
            return sizes.padding * 0.75f;
        case PrFormaSize_Large:
            return sizes.padding * 1.25f;
        default:
            return sizes.padding;
    }
}

float formaTextSize(const PrFormaSizes& sizes, PrFormaSize size) {
    return size == PrFormaSize_Small ? sizes.textSmall : sizes.textSize;
}

FormaToneColors formaTone(const PrFormaTokens& tokens, PrFormaTone tone) {
    const PrFormaColors& c = tokens.colors;
    const PrColor* ramp = tokens.ramps.neutral;
    switch (tone) {
        case PrFormaTone_Accent: ramp = tokens.ramps.accent; break;
        case PrFormaTone_Success: ramp = tokens.ramps.success; break;
        case PrFormaTone_Warning: ramp = tokens.ramps.warning; break;
        case PrFormaTone_Danger: ramp = tokens.ramps.danger; break;
        default: break;
    }
    FormaToneColors colors{};
    switch (tone) {
        case PrFormaTone_Neutral: colors.solid = c.text; colors.onSolid = c.canvas; break;
        case PrFormaTone_Accent: colors.solid = c.accent; colors.onSolid = c.onAccent; break;
        case PrFormaTone_Danger: colors.solid = c.danger; colors.onSolid = c.onDanger; break;
        // Green and amber are light at the lightness that the danger and the accent take, so their solid fills are a
        // step darker in a light scheme, and dark text sits on them in a dark one.
        default:
            colors.solid = tokens.dark ? ramp[4] : ramp[7];
            colors.onSolid = tokens.dark ? ramp[10] : PrColor{1, 1, 1, 1};
            break;
    }
    if (tokens.dark) {
        colors.soft = formaOver(formaFade(ramp[5], tone == PrFormaTone_Neutral ? 0.25f : 0.16f), c.surface);
        colors.softText = tone == PrFormaTone_Neutral ? c.text : ramp[2];
        colors.softEdge = formaOver(formaFade(ramp[5], 0.4f), c.surface);
    } else {
        colors.soft = ramp[tone == PrFormaTone_Neutral ? 1 : 0];
        colors.softText = tone == PrFormaTone_Neutral ? c.text : ramp[8];
        colors.softEdge = ramp[2];
    }
    return colors;
}

UiElement formaIcon(UiBuilder& ui, PrLayoutNode parent, PrIconKind icon, float size, PrUiKey key) {
    UiPathPart part{.data = prIconPathData(icon), .strokeWidth = prIconIsFilled(icon) ? 0 : kPrIconStrokeWidth};
    UiPath path{.parts = Span(&part, 1), .viewBox = PrVec2{kPrIconGrid, kPrIconGrid}, .currentColor = true};
    return ui.path(parent, path, key).size(size).shrink0();
}

UiElement formaChevron(UiBuilder& ui, PrLayoutNode parent, FormaChevron way, float size) {
    bool rtl = ui.nodeDirection(parent) == PrTextDirection_Rtl;
    bool right = (way == FormaChevron_End) != rtl;
    PrIconKind icon = right ? PrIconKind_ChevronRight : PrIconKind_ChevronLeft;
    if (way == FormaChevron_Down)
        icon = PrIconKind_ChevronDown;
    else if (way == FormaChevron_Up)
        icon = PrIconKind_ChevronUp;
    return formaIcon(ui, parent, icon, size);
}

void formaFocusRing(UiElement& e, const PrFormaTokens& tokens, bool shown) {
    e.scrollM(kFormaFocusReach);
    if (shown)
        e.z(1).outline(kFormaFocusReach / 2, tokens.colors.focusRing, kFormaFocusReach / 2);
}

bool formaScrollFocus(UiBuilder& ui, UiElement& e, const PrFormaTokens& tokens, PrUiAxisFlags axes) {
    PrVec2 range{};
    bool scrolls = prUiScrollRange(ui.ui(), e.node(), axes, &range);
    if (scrolls)
        e.focusable();
    formaFocusRing(e, tokens, scrolls && e.focusVisible());
    return scrolls;
}

void formaProvideChoices(UiBuilder& ui, UiElement& container, FormaChoicesKind kind, PrFormaSize size, PrUiFlags axes,
        bool selects) {
    container.focusGroup(axes, selects);
    ui.provide<FormaChoices>(container.node()) = FormaChoices{.kind = kind, .size = size};
}

const FormaChoices& formaChoicesOf(UiBuilder& ui, PrLayoutNode container, FormaChoicesKind kind) {
    PrLayoutNode provider = kPrLayoutNodeNone;
    const FormaChoices* choices = ui.context<FormaChoices>(container, 0, &provider);
    PR_ASSERT(choices != nullptr && provider == container && choices->kind == kind);
    return *choices;
}

PrUiVirtualList* formaProvideRows(UiBuilder& ui, PrUiVirtualListDesc desc) {
    desc.axis = PrUiAxisFlag_Y;
    desc.overscan = desc.size * 4;
    PrUiVirtualList* list = prUiVirtualList(ui.ui(), &desc);
    ui.provide<PrUiVirtualList*>(desc.parent != kPrLayoutNodeNone ? desc.parent : desc.container) = list;
    return list;
}

PrUiVirtualList* PR_NULLABLE formaRowsOf(UiBuilder& ui, PrLayoutNode parent) {
    PrLayoutNode provider = kPrLayoutNodeNone;
    PrUiVirtualList** list = ui.context<PrUiVirtualList*>(parent, 0, &provider);
    return provider == parent && list != nullptr ? *list : nullptr;
}

PrLayoutNode formaRow(UiBuilder& ui, PrLayoutNode parent, PrUiKey key, uint32_t index) {
    PrUiVirtualList* list = formaRowsOf(ui, parent);
    if (list != nullptr)
        return prUiVirtualListItem(ui.handle(), list, index, key);
    return ui.div(parent, key).node();
}

const FormaFieldContext* PR_NULLABLE formaFieldOf(UiBuilder& ui, PrLayoutNode parent) {
    PrLayoutNode provider = kPrLayoutNodeNone;
    const FormaFieldContext* field = ui.context<FormaFieldContext>(parent, 0, &provider);
    return provider == parent ? field : nullptr;
}

void formaFieldSemantics(const FormaFieldContext* PR_NULLABLE field, PrSemanticNodeDesc& semantics) {
    if (field == nullptr)
        return;
    if (semantics.name.size == 0)
        semantics.name = field->label;
    semantics.description = field->message;
    if (field->invalid)
        semantics.states |= PrSemanticStateFlag_Invalid;
    if (field->required)
        semantics.states |= PrSemanticStateFlag_Required;
}

bool formaFieldLabelActivated(UiBuilder& ui, const FormaFieldContext* PR_NULLABLE field) {
    return field != nullptr && prUiActivated(ui.ui(), field->labelNode);
}

PrClockTime formaShownAt(UiBuilder& ui, FormaFloat& kept, bool shows) {
    if (!shows)
        kept.shown = false;
    else if (!kept.shown) {
        kept.shown = true;
        kept.shownAt = ui.time();
    }
    return kept.shownAt;
}

void formaEnter(UiElement& e, PrClockTime shownAt, UiAway away) {
    e.animateIn(UiAnimation{.start = shownAt, .duration = 150, .ease = UiEase_Out}, away);
}

PrUiKey formaPortalKey(UiBuilder& ui, PrLayoutNode from, FormaFloatKind kind, PrUiKey key) {
    uint64_t identity = prLayoutNodeKey(ui.tree(), from);
    identity = identity != 0 ? identity : prHashMixKeys(from, 1);
    return prHashMixKeys(prHashMixKeys(identity, kind), key);
}

PrAppPopupPlacement formaPlacement(UiBuilder& ui, PrLayoutNode from, PrFormaSide side, PrFormaAlign align, float gap) {
    static const PrAppPopupSide kSides[] = {
        PrAppPopupSide_Below, PrAppPopupSide_Above, PrAppPopupSide_Before, PrAppPopupSide_After,
    };
    static const PrAppPopupAlign kAligns[] = {PrAppPopupAlign_Start, PrAppPopupAlign_Center, PrAppPopupAlign_End};
    bool rtl = ui.nodeDirection(from) == PrTextDirection_Rtl;
    return PrAppPopupPlacement{
        .side = kSides[side],
        .align = kAligns[align],
        .adjust = PrAppPopupAdjustFlag_Flip | PrAppPopupAdjustFlag_Slide,
        .direction = PrAppLayoutDirection(rtl ? PrAppLayoutDirection_RightToLeft : PrAppLayoutDirection_LeftToRight),
        .gap = gap,
    };
}

bool formaActiveAny(const FormaActiveList& state) {
    return state.virtualized ? state.indexed : state.active != kPrLayoutNodeNone;
}

void formaActiveClear(FormaActiveList& state) {
    state.active = kPrLayoutNodeNone;
    state.indexed = false;
}

void formaActiveKeep(UiBuilder& ui, FormaActiveList& state) {
    PrLayoutTree* tree = ui.tree();
    PrLayoutNode node = state.active;
    while (node != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, node) && node != state.list)
        node = prLayoutNodeParent(tree, node);
    if (node == kPrLayoutNodeNone || node != state.list)
        state.active = kPrLayoutNodeNone;
}

void formaActiveStep(UiBuilder& ui, FormaActiveList& state, PrUiStep step) {
    if (state.virtualized) {
        state.steps += step == PrUiStep_Next ? 1 : -1;
        return;
    }
    state.active = prUiFind(ui.ui(), state.active, state.list, step, PrUiFlag_Pressable, true);
    state.reveals = true;
}

void formaActiveList(UiBuilder& ui, FormaActiveList& state, PrLayoutNode list, PrUiVirtualList* PR_NULLABLE rows) {
    state.list = list;
    if (rows == nullptr)
        return;
    // The list counts the options of the last round, which the round's steps move among, wrapping.
    uint32_t count = prLayoutVirtualListCount(prUiVirtualListSizes(rows));
    state.count = count;
    if (state.takesFirst) {
        state.index = 0;
        state.indexed = true;
        state.takesFirst = false;
        state.reveals = true;
        state.heading = 1;
        state.passed = 0;
    } else if (state.indexed && state.index >= count) {
        state.indexed = false;
    }
    if (state.steps != 0 && count > 0) {
        int64_t from = state.indexed ? int64_t(state.index) : state.steps > 0 ? -1 : int64_t(count);
        int64_t to = (from + state.steps) % int64_t(count);
        state.index = uint32_t(to < 0 ? to + count : to);
        state.indexed = true;
        state.reveals = true;
        state.heading = state.steps > 0 ? 1 : -1;
        state.passed = 0;
    }
    state.steps = 0;
    if (state.indexed && (state.reveals || state.chosen))
        prUiVirtualListReveal(ui.ui(), rows, state.index);
    state.reveals = false;
}

bool formaActiveOption(UiBuilder& ui, FormaActiveList& state, PrLayoutNode field, UiElement& row, uint32_t index) {
    PrUi* context = ui.ui();
    if (state.virtualized) {
        if (row.entered() && !row.isDisabled()) {
            state.index = index;
            state.indexed = true;
        }
        if (!state.indexed || state.index != index)
            return false;
        // A disabled option passes the place on, wrapping, to an option that the round creates next or that the list
        // reveals, until every option has passed it on.
        if (row.isDisabled()) {
            state.passed += 1;
            if (state.heading == 0 || state.passed >= state.count) {
                state.indexed = false;
                return false;
            }
            state.index = uint32_t((int64_t(index) + state.count + state.heading) % state.count);
            PrUiVirtualList* rows = formaRowsOf(ui, state.list);
            if (rows != nullptr)
                prUiVirtualListReveal(context, rows, state.index);
            return false;
        }
        state.passed = 0;
        prUiActiveDescendant(context, field, row.node());
        if (state.chosen && !row.isDisabled())
            prUiActivate(context, row.node());
        state.chosen = false;
        return true;
    }
    if (row.isDisabled())
        return false;
    if (state.takesFirst || row.entered()) {
        state.active = row.node();
        state.reveals = state.takesFirst;
        state.takesFirst = false;
    }
    if (state.active != row.node())
        return false;
    prUiActiveDescendant(context, field, row.node());
    if (state.reveals)
        prUiReveal(context, row.node(), PrUiScrollBehavior_Instant);
    if (state.chosen)
        prUiActivate(context, row.node());
    state.reveals = false;
    state.chosen = false;
    return true;
}

void formaDialogHeader(UiBuilder& ui, UiElement& e, const PrFormaTokens& tokens, PrStringView title,
        PrStringView description, bool closes) {
    const PrFormaSizes& s = tokens.sizes;
    UiElement header = ui.div(e).flexCol().gap(s.gap * 0.75f);
    if (title.size > 0)
        ui.div(header).textSize(s.textSize * 1.25f).semibold().leadingSnug().pe(closes ? 24 : 0).text(title);
    if (description.size > 0)
        ui.div(header).textColor(tokens.colors.textMuted).leadingNormal().text(description);
}

void formaDialogTrigger(UiBuilder& ui, PrLayoutNode trigger, PrLayoutNode dialog) {
    if (trigger == kPrLayoutNodeNone)
        return;
    prUiOpens(ui.ui(), trigger, PrSemanticPopup_Dialog, dialog != kPrLayoutNodeNone);
    if (dialog != kPrLayoutNodeNone)
        prUiControls(ui.ui(), trigger, dialog);
}

bool formaDialogCloser(UiBuilder& ui, UiElement& e, const PrFormaTokens& tokens, float inset) {
    const PrFormaColors& c = tokens.colors;
    UiElement closer = ui.div(e).absolute().top(inset).end(inset).size(28).flex().itemsCenter().justifyCenter()
        .rounded(tokens.sizes.radius).textColor(c.textMuted).cursorPointer().pressable().focusable();
    if (closer.hovered())
        closer.bg(formaOver(c.hover, c.surface)).textColor(c.text);
    formaFocusRing(closer, tokens, closer.focusVisible());
    closer.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Button, .actions = PrSemanticActionFlag_Press, .name = "Close"});
    formaIcon(ui, closer.node(), PrIconKind_Close, tokens.sizes.icon);
    return prUiActivated(ui.ui(), closer.node());
}

void formaFloatText(UiElement& e, const PrFormaTokens& tokens) {
    e.textSize(tokens.sizes.textSize).normal().notItalic().leadingNormal().tracking(0).whitespaceNormal()
        .textColor(tokens.colors.text).textStart().normalNums().normalCase().indent(0).cursorDefault();
}

void formaPanel(UiElement& e, const PrFormaTokens& tokens) {
    const PrFormaColors& c = tokens.colors;
    formaFloatText(e, tokens);
    e.bg(c.surface).border(1).borderColor(c.border).rounded(tokens.sizes.radiusLarge)
        .shadowLg(PrColor{0, 0, 0, tokens.dark ? 0.5f : 0.12f});
}

const FormaDates& formaDates(UiBuilder& ui, PrLayoutNode parent) {
    const Provided* provided = ui.context<Provided>(parent);
    PR_ASSERT(provided != nullptr);
    return provided->forma->dates;
}

const FormaNumbers& formaNumbers(UiBuilder& ui, PrLayoutNode parent) {
    const Provided* provided = ui.context<Provided>(parent);
    PR_ASSERT(provided != nullptr);
    return provided->forma->numbers;
}

PrStringView formaDate(const PrIntlDateTimeFormat* format, int64_t day, PrIntlFormatted* out) {
    prIntlFormattedClear(out);
    prIntlDateTimeFormatAppend(format, double(day) * 86400000.0, out);
    return prTextBufferView(&out->text);
}

PrStringView formaNumber(PrIntlNumberFormat* format, double value, PrIntlFormatted* out) {
    prIntlFormattedClear(out);
    prIntlNumberFormatAppendDouble(format, value, out);
    return prTextBufferView(&out->text);
}

} // namespace pr_impl

using namespace pr_impl;

// A forma, as the C API names it.
struct PrForma : Forma {};

PrFormaTheme prFormaThemeDefault(void) {
    return PrFormaTheme{
        .accent = {.hue = 272, .chroma = 0.2f},
        .neutral = {.hue = 260, .chroma = 0.015f},
        .danger = {.hue = 25, .chroma = 0.2f},
        .success = {.hue = 150, .chroma = 0.15f},
        .warning = {.hue = 75, .chroma = 0.16f},
        .radius = 6,
        .density = PrFormaDensity_Regular,
        .scheme = PrFormaScheme_System,
    };
}

PrForma* prFormaCreate(PrFormaTheme theme) {
    PrForma* forma = create<PrForma>();
    forma->theme = theme;
    forma->locale = prFormaLocaleDefault();
    resolve(*forma);
    localize(*forma);
    return forma;
}

void prFormaDestroy(PrForma* forma) {
    if (forma == nullptr)
        return;
    releaseFormats(*forma);
    destroy(forma);
}

PrFormaTheme prFormaTheme(const PrForma* forma) {
    return forma->theme;
}

void prFormaSetTheme(PrForma* forma, PrFormaTheme theme) {
    forma->theme = theme;
    resolve(*forma);
}

PrFormaLocale prFormaLocaleDefault(void) {
    return PrFormaLocale{.locale = prIntlLocaleFromId("en-US"), .timeZone = PrTimeZone_UTC};
}

PrFormaLocale prFormaLocaleFromApp(const PrApp* app) {
    PrTextBuffer named{};
    PrTextBuffer canonical{};
    prAppLanguages(app, &named);
    prLocaleIdListCanonicalize(prTextBufferView(&named), &canonical);
    PrFormaLocale locale = prFormaLocaleDefault();
    if (canonical.size > 0)
        locale.locale = prIntlDefaultLocale(prTextBufferView(&canonical));
    prTextBufferClear(&named);
    prAppTimeZone(app, &named);
    PrTimeZone zone = prTimeZoneFromName(prTextBufferView(&named), nullptr);
    if (zone != kPrTimeZoneMissing)
        locale.timeZone = zone;
    prTextBufferReset(&named);
    prTextBufferReset(&canonical);
    return locale;
}

PrFormaLocale prFormaLocale(const PrForma* forma) {
    return forma->locale;
}

void prFormaSetLocale(PrForma* forma, PrFormaLocale locale) {
    forma->locale = locale;
    localize(*forma);
}

const PrFormaTokens* prFormaTokens(const PrForma* forma, bool dark) {
    return &forma->tokens[dark ? 1 : 0];
}

PrUiPalette prFormaPalette(const PrForma* forma, bool dark) {
    const PrFormaColors& c = forma->tokens[dark ? 1 : 0].colors;
    return PrUiPalette{
        .text = c.text,
        .textMuted = c.textMuted,
        .canvas = c.canvas,
        .background = c.surface,
        .raised = c.surface,
        .border = c.border,
        .selection = c.selection,
        .accent = c.accent,
        .success = c.success,
        .warning = c.warning,
        .danger = c.danger,
    };
}

void prFormaProvide(PrUiBuilder* builder, PrLayoutNode node, const PrForma* forma) {
    UiBuilder b(builder);
    PrUi* ui = b.ui();
    b.provide<Provided>(node) = Provided{.forma = forma, .generation = forma->generation};
    const PrFormaTokens& tokens = forma->tokens[showsDark(*forma, ui) ? 1 : 0];
    prUiBuilderStyle(builder, node, prUiOpFontSize(tokens.sizes.textSize));
    prUiBuilderStyle(builder, node, prUiOpColor(tokens.colors.text));
}

PrLayoutNode prFormaWindow(PrUiBuilder* builder, const PrForma* forma) {
    const PrFormaTokens& tokens = forma->tokens[showsDark(*forma, prUiBuilderUi(builder)) ? 1 : 0];
    PrLayoutNode root = prUiBuilderWindow(builder, tokens.colors.canvas);
    prFormaProvide(builder, root, forma);
    return root;
}

const PrFormaTokens* prFormaTokensAt(PrUiBuilder* builder, PrLayoutNode node) {
    UiBuilder b(builder);
    PrUi* ui = b.ui();
    const Provided* provided = b.context<Provided>(node);
    PR_ASSERT(provided != nullptr);
    const Forma& forma = *provided->forma;
    return &forma.tokens[showsDark(forma, ui) ? 1 : 0];
}

bool prFormaActivated(PrUiBuilder* builder, PrLayoutNode node) {
    return prUiActivated(prUiBuilderUi(builder), node);
}

PrUiVirtualList* prFormaVirtualList(PrUiBuilder* builder, PrLayoutNode node) {
    UiBuilder ui(builder);
    PrUiVirtualList* list = formaRowsOf(ui, node);
    PR_ASSERT(list != nullptr);
    return list;
}
