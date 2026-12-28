// The model of intl_features, and the elements that its pages share.

#include "examples/intl_features/features.h"

#include "pr/hash.h"
#include "pr/locale_id.h"
#include "pr/locale_preferences.h"
#include "pr/text_buffer.h"

#include "examples/intl_features/theme.h"

namespace intl_features {

namespace {

PrColor kindColor(PrIntlPartKind kind) {
    switch (kind) {
        case PrIntlPartKind_Integer:
        case PrIntlPartKind_Fraction:
        case PrIntlPartKind_Element: return kPartDigits;
        case PrIntlPartKind_Group:
        case PrIntlPartKind_Decimal: return kPartSeparator;
        case PrIntlPartKind_MinusSign: return kPartMinus;
        case PrIntlPartKind_PlusSign: return kPartPlus;
        case PrIntlPartKind_PercentSign:
        case PrIntlPartKind_Currency: return kPartCurrency;
        case PrIntlPartKind_Unit: return kPartUnit;
        case PrIntlPartKind_Compact: return kPartCompact;
        case PrIntlPartKind_ExponentSeparator:
        case PrIntlPartKind_ExponentMinusSign:
        case PrIntlPartKind_ExponentInteger: return kPartExponent;
        case PrIntlPartKind_ApproximatelySign:
        case PrIntlPartKind_Nan:
        case PrIntlPartKind_Infinity: return kPartSpecial;
        case PrIntlPartKind_Era:
        case PrIntlPartKind_Year:
        case PrIntlPartKind_RelatedYear:
        case PrIntlPartKind_Month:
        case PrIntlPartKind_Weekday:
        case PrIntlPartKind_Day: return kPartDate;
        case PrIntlPartKind_Hour:
        case PrIntlPartKind_Minute:
        case PrIntlPartKind_Second:
        case PrIntlPartKind_FractionalSecond: return kPartTime;
        case PrIntlPartKind_DayPeriod: return kPartDayPeriod;
        case PrIntlPartKind_TimeZoneName: return kPartZone;
        default: return kPartLiteral;
    }
}

PrColor sourceColor(PrIntlPartSource source) {
    switch (source) {
        case PrIntlPartSource_StartRange: return kRangeStart;
        case PrIntlPartSource_EndRange: return kRangeEnd;
        default: return kRangeShared;
    }
}

PrColor partColor(const PrIntlPart& part, PartColors colors) {
    return colors == PartColors_BySource ? sourceColor(part.source) : kindColor(part.kind);
}

} // namespace

void refreshLanguages(Features& f) {
    PrTextBuffer platform = {};
    if (f.app != nullptr)
        prAppLanguages(f.app, &platform);
    PrTextBuffer languages = {};
    prLocaleIdListCanonicalize(prTextBufferView(&platform), &languages);
    f.languages = String(prTextBufferView(&languages));
    prTextBufferReset(&languages);
    prTextBufferReset(&platform);
    if (!f.typed.isEmpty())
        return;
    // The first of the user's languages, as the platform gives it, keywords and all.
    PrStringView first = f.languages;
    for (size_t i = 0; i < first.size; ++i) {
        if (first.data[i] == ',') {
            first.size = i;
            break;
        }
    }
    setLocale(f, first.size > 0 ? first : prIntlLocaleTag(prIntlDefaultLocale(f.languages)));
}

void refreshTimeZone(Features& f) {
    PrTextBuffer name = {};
    if (f.app != nullptr)
        prAppTimeZone(f.app, &name);
    PrTimeZone zone = prTimeZoneFromName(prTextBufferView(&name), nullptr);
    prTextBufferReset(&name);
    f.localZone = zone != kPrTimeZoneMissing ? zone : PrTimeZone(PrTimeZone_UTC);
}

void setLocale(Features& f, PrStringView text) {
    f.typed = String(text);
    PrTextBuffer canonical = {};
    bool wellFormed = prLocaleIdCanonicalize(text, &canonical);
    f.canonical = wellFormed ? String(prTextBufferView(&canonical)) : String();
    prTextBufferReset(&canonical);
    f.locale = kPrIntlLocaleMissing;
    if (wellFormed)
        f.locale = prIntlLocaleFromId(prLocaleIdParts(f.canonical).base);
}

PrIntlNumberFormatOptions numberOptions(const Features& f) {
    PrIntlNumberFormatOptions options = prIntlNumberFormatOptionsDefault();
    options.numbering = prLocalePreferencesFromId(f.canonical).numbering;
    options.style = PrIntlNumberStyle(f.style);
    options.notation = PrIntlNotation(f.notation);
    options.compactDisplay = PrIntlCompactDisplay(f.compactDisplay);
    options.signDisplay = PrIntlSignDisplay(f.signDisplay);
    options.grouping = PrIntlGrouping(f.grouping);
    // A percent keeps no fraction digits, and a compact number keeps two significant digits, as ECMA-402's defaults are
    // (ECMA-402 #sec-setnfdigitoptions).
    if (options.style == PrIntlNumberStyle_Percent)
        options.digits.maximumFractionDigits = 0;
    if (options.notation == PrIntlNotation_Compact) {
        options.digits.roundingType = PrIntlRoundingType_MorePrecision;
        options.digits.maximumFractionDigits = 0;
        options.digits.minimumSignificantDigits = 1;
        options.digits.maximumSignificantDigits = 2;
    }
    return options;
}

UiElement section(UiBuilder& ui, PrLayoutNode parent, PrStringView title) {
    UiElement panel = ui.div(parent).flexCol().gap(10).p(18).bg(kPanel).rounded(8).border(1).borderColor(kBorder);
    ui.div(panel).textXs().semibold().tracking(0.8f).uppercase().textColor(kTextFaint).text(title);
    return panel;
}

UiElement row(UiBuilder& ui, PrLayoutNode parent) {
    return ui.div(parent).flexRow().flexWrap().itemsCenter().gap(8);
}

void note(UiBuilder& ui, PrLayoutNode parent, PrStringView text) {
    ui.div(parent).textSm().textColor(kTextDim).text(text);
}

void fact(UiBuilder& ui, PrLayoutNode parent, PrStringView name, PrStringView value) {
    UiElement line = ui.div(parent).flexRow().itemsBaseline().gap(12);
    ui.div(line).w(190).shrink0().textSm().textColor(kTextDim).text(name);
    UiElement shown = ui.div(line).flex1().minW(0).fontMono().textSm();
    if (value.size > 0)
        shown.text(value);
    else
        shown.textColor(kTextFaint).text("—");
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

bool textField(UiBuilder& ui, PrLayoutNode parent, PrStringView name, PrStringView label, String& text) {
    UiElement group = ui.div(parent, prHashString(name, 0)).flexCol().gap(4).minW(220);
    ui.div(group).textXs().textColor(kTextDim).text(label);
    UiElement box = ui.div(group).px(10).py(6).rounded(6).bg(kField).border(1).borderColor(kFieldBorder).fontMono()
        .textBase().overflowHidden();
    if (box.focusWithin())
        box.borderColor(kAccent);
    PrStringView typed{};
    if (!box.caretColor(kText).selectionColor(kSelection).edit({.value = text}, &typed))
        return false;
    text = String(typed);
    return true;
}

bool chip(UiBuilder& ui, PrLayoutNode parent, PrUiKey key, PrStringView label, bool selected) {
    UiElement c = ui.div(parent, key).px(10).py(4).rounded(14).border(1).fontMono().textSm().cursorPointer();
    if (selected)
        c.bg(kAccentSoft).borderColor(kAccent).textColor(kAccent);
    else
        c.borderColor(kBorder).textColor(kText).hoverBg(kHover);
    c.text(label);
    return c.clicked();
}

void check(UiBuilder& ui, PrLayoutNode parent, PrStringView label, bool* value) {
    UiElement line = ui.div(parent).flexRow().itemsCenter().gap(8).cursorPointer();
    UiElement box = ui.div(line).size(16).rounded(3).border(1);
    if (*value)
        box.bg(kAccent).borderColor(kAccent);
    else
        box.bg(kField).borderColor(kFieldBorder);
    ui.div(line).textSm().text(label);
    if (line.clicked())
        *value = !*value;
}

void formatted(UiBuilder& ui, PrLayoutNode parent, const PrIntlFormatted& value, PartColors colors) {
    // The value is one paragraph of spans, so that its parts lay out as its text does, in its direction.
    UiElement text = ui.div(parent).text4xl().medium().whitespacePre();
    for (uint32_t i = 0; i < value.partCount; ++i)
        ui.span(text).textColor(partColor(value.parts[i], colors)).text(prIntlFormattedPart(&value, i));
    // The parts, as formatToParts and formatRangeToParts name them.
    UiElement parts = ui.div(parent).flexRow().flexWrap().gap(6);
    for (uint32_t i = 0; i < value.partCount; ++i) {
        const PrIntlPart& part = value.parts[i];
        UiElement cell = ui.div(parts).flexCol().gap(2).px(8).py(4).rounded(4).bg(kPage);
        ui.div(cell).fontMono().textSm().medium().whitespacePre().textColor(partColor(part, colors))
            .text(prIntlFormattedPart(&value, i));
        ui.div(cell).fontMono().textXs().textColor(kTextDim).text(prIntlPartKindName(part.kind));
        if (part.unit != PrIntlTimeUnit_None)
            ui.div(cell).fontMono().textXs().textColor(kTextFaint).text(prIntlTimeUnitName(part.unit));
        if (colors == PartColors_BySource)
            ui.div(cell).fontMono().textXs().textColor(kTextFaint).text(prIntlPartSourceName(part.source));
    }
}

} // namespace intl_features
