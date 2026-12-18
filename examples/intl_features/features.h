// The model of intl_features, its pages, and the elements that the pages share, built with lib/ui's elements
// (pr/ui_element.h).
//
// Each page shows one service of lib/locale, lib/intl or lib/date_time for the locale that the bar at the top names,
// with what the service resolved beside what it wrote. The pages own nothing: they read and change the model, which
// main.cpp creates. Each pages_*.h declares the builders of its pages.

#pragma once

#include "pr/app.h"
#include "pr/clock.h"
#include "pr/intl.h"
#include "pr/intl_collator.h"
#include "pr/intl_date_format.h"
#include "pr/intl_display_names.h"
#include "pr/intl_duration_format.h"
#include "pr/intl_list_format.h"
#include "pr/intl_number.h"
#include "pr/intl_relative_time_format.h"
#include "pr/intl_segmenter.h"
#include "pr/intl_unit.h"
#include "pr/string.h"
#include "pr/time_zone.h"
#include "pr/time_zones.h"
#include "pr/ui_element.h"

PR_ASSUME_NONNULL_BEGIN

namespace intl_features {

using namespace pr;

// The pages, in the order of the sidebar.
enum {
    Page_Locale,
    Page_Plurals,
    Page_Numbers,
    Page_Currency,
    Page_Units,
    Page_Ranges,
    Page_Region,
    Page_TimeZones,
    Page_Dates,
    Page_DateRanges,
    Page_RelativeTimes,
    Page_Durations,
    Page_Lists,
    Page_DisplayNames,
    Page_Segments,
    Page_Collation,
};
typedef uint32_t Page;

// The model: the locale, the page, and what each page's controls hold.
struct Features {
    PrApp* PR_NULLABLE app = nullptr;
    const PrClock* PR_NULLABLE clock = nullptr;     // the clock that the pages read the time from

    // The local time zone as it was at the start or at the latest TimeZoneChanged event (refreshTimeZone).
    PrTimeZone localZone = PrTimeZone_UTC;

    Page page = Page_Locale;

    // The user's languages, as the platform lists them (prAppLanguages), canonical (prLocaleIdListCanonicalize) and
    // comma-separated.
    String languages;

    // The locale as typed, its canonical form, which is empty where it is not well-formed, and the available locale
    // that it falls back to (prIntlLocaleFromId), which is missing where none is and root's data serves.
    String typed;
    String canonical;
    PrIntlLocale locale = kPrIntlLocaleMissing;

    // Numbers: the number, as ECMAScript reads a string, and the options' choices, each a segment's index.
    String number = "-1234567.891";
    uint32_t style = 0;
    uint32_t notation = 0;
    uint32_t compactDisplay = 0;
    uint32_t signDisplay = 0;
    uint32_t grouping = 0;

    // Currency: its code, and the choices of its display and sign.
    String currency = "EUR";
    uint32_t currencyDisplay = 1;
    uint32_t currencySign = 0;

    // Units: the unit, the unit that it is per where `per` is set, and the choice of its display, each unit a
    // PrIntlUnit.
    uint32_t unit = PrIntlUnit_Kilometer;
    uint32_t perUnit = PrIntlUnit_Hour;
    bool per = false;
    uint32_t unitDisplay = 0;

    // Ranges: the ends, and whether they are decimals, amounts of the currency, or measures of the unit.
    String rangeStart = "3";
    String rangeEnd = "5";
    uint32_t rangeKind = 0;

    // Plurals: the number whose categories the page selects.
    String pluralNumber = "1.5";

    // Time zones: the filter of the list, and the zone that it selects.
    String zoneFilter;
    PrTimeZone zone = kPrTimeZoneMissing;

    // Dates: the styles of the date and the time (PrIntlDateStyle), the calendar, None for the locale's, the hour
    // cycle, None for the locale's, and whether the fields are chosen one by one in place of the styles, with their
    // choices.
    uint32_t dateStyle = PrIntlDateStyle_Full;
    uint32_t timeStyle = PrIntlDateStyle_Short;
    PrCalendar calendar = PrCalendar_None;
    uint32_t hourCycle = PrHourCycle_None;
    bool byFields = false;
    uint32_t weekday = 0;
    uint32_t month = 4;
    uint32_t hourField = 0;
    uint32_t zoneName = 0;

    // Date ranges: how far the end is from now, as an index of the page's spans, and the styles.
    uint32_t rangeSpan = 1;
    uint32_t rangeDateStyle = PrIntlDateStyle_Medium;
    uint32_t rangeTimeStyle = PrIntlDateStyle_Short;

    // Relative times: the number, the unit (PrIntlTimeUnit), the style and whether the locale's phrases are taken.
    String relativeValue = "-1";
    uint32_t relativeUnit = PrIntlTimeUnit_Day;
    uint32_t relativeStyle = PrIntlRelativeStyle_Long;
    uint32_t relativeNumeric = PrIntlRelativeNumeric_Auto;

    // Durations: the days through milliseconds, each an integer as typed, and the style (PrIntlDurationStyle).
    String durationParts[5] = {"2", "3", "4", "5", "250"};
    uint32_t durationStyle = PrIntlDurationStyle_Short;

    // Lists: the items, separated by commas, and the type (PrIntlListType) and style (PrIntlListStyle).
    String listItems = "iglesia, hielo, ostras, 8";
    uint32_t listType = PrIntlListType_Conjunction;
    uint32_t listStyle = PrIntlListStyle_Long;

    // Display names: the code, its type (PrIntlDisplayType), and the style and language display of its name.
    String displayCode = "zh-Hant-TW";
    uint32_t displayType = PrIntlDisplayType_Language;
    uint32_t displayStyle = PrIntlDisplayStyle_Long;
    uint32_t languageDisplay = PrIntlLanguageDisplay_Dialect;

    // Segments: the text, and the granularity (PrIntlGranularity).
    String segmentText = "Mr. Smith's café — naïve. 日本語のテキスト! Is it 3.14? Yes.";
    uint32_t granularity = PrIntlGranularity_Word;

    // Collation: the words, separated by commas; the collation, an index of the page's choices; the sensitivity, as
    // ECMA-402 names it; the case first (Default, Upper, Lower, Off); and whether digits compare as numbers and
    // punctuation is ignored.
    String collationWords = "Äpfel, apfel, Zebra, Ähre, Ofen, Öl, Zürich, Ångström, chocolate, cocoa, llama, luz, "
        "item 10, item 2, a-b, ab";
    uint32_t collationChoice = 0;
    uint32_t sensitivity = 3;
    uint32_t caseFirst = 0;
    bool numericCollation = false;
    bool ignorePunctuation = false;
};

// Reads the user's languages again, as at the start and after a LocaleChanged event. A model with no locale yet takes
// the first of the languages, or the default locale (prIntlDefaultLocale) where the platform names none.
void refreshLanguages(Features& f);

// Reads the local time zone again, as at the start and after a TimeZoneChanged event: the zone that the platform names
// (prAppTimeZone), or UTC where it names none of the database's.
void refreshTimeZone(Features& f);

// Makes `text` the locale, and resolves it.
void setLocale(Features& f, PrStringView text);

// Returns the options of the Numbers page, with the locale's -u-nu numbering system.
PrIntlNumberFormatOptions numberOptions(const Features& f);

// A panel with a caption, which holds a page's group of controls and results.
UiElement section(UiBuilder& ui, PrLayoutNode parent, PrStringView title);

// A row that wraps, with its children centered across it.
UiElement row(UiBuilder& ui, PrLayoutNode parent);

// A note in a dim tone, which wraps.
void note(UiBuilder& ui, PrLayoutNode parent, PrStringView text);

// A fact: its name, and its value in the monospaced family, or a dash where the value is empty.
void fact(UiBuilder& ui, PrLayoutNode parent, PrStringView name, PrStringView value);

// A row of `count` segments, which sets `*selected` to the one that is pressed. Returns true if it changed.
bool segmented(UiBuilder& ui, PrLayoutNode parent, const PrStringView* labels, uint32_t count, uint32_t* selected);

// A labeled text field of `text`, which takes each edit. The field is keyed by its `name` (prHashString), so that it
// keeps its caret and focus while the page's other parts come and go. Returns true if the text changed.
bool textField(UiBuilder& ui, PrLayoutNode parent, PrStringView name, PrStringView label, String& text);

// A chip that selects: its label, and whether it is selected. Its key is the identity of what it names among its
// siblings, as a unit or a zone, so that it holds while a filter changes the chips around it. Returns true when it is
// pressed.
bool chip(UiBuilder& ui, PrLayoutNode parent, PrUiKey key, PrStringView label, bool selected);

// A check box, which flips `*value` when it is pressed.
void check(UiBuilder& ui, PrLayoutNode parent, PrStringView label, bool* value);

// The colors of a formatted value's parts: by their kind, or by the end of a range that each belongs to.
enum {
    PartColors_ByKind,
    PartColors_BySource,
};
typedef uint32_t PartColors;

// A formatted value, large, with each part in its color, and beneath it the parts as formatToParts names them, with
// their units and, for a range, their sources.
void formatted(UiBuilder& ui, PrLayoutNode parent, const PrIntlFormatted& value, PartColors colors);

} // namespace intl_features

PR_ASSUME_NONNULL_END
