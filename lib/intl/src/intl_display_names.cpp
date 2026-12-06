// Display names for a locale, from each locale's names (intl_display_data.h) and its currencies' names
// (intl_currency.h).

#include "pr/intl_display_names.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/locale.h"
#include "pr/locale_id.h"
#include "pr/locale_preferences.h"
#include "pr/memory.h"
#include "pr/search.h"
#include "pr/string_ops.h"

#include "intl/src/intl.h"
#include "intl/src/intl_currency.h"
#include "intl/src/intl_display.h"
#include "intl/src/intl_display_data.h"
#include "intl/src/intl_entry.h"

// A format of display names: its locale, its data locale, and its options.
struct PrIntlDisplayNames {
    PrIntlLocale locale;
    uint16_t data;
    PrIntlDisplayNamesOptions options;
};

namespace pr_impl {
namespace {

constexpr PrStringView kFieldCodes[] = {
    "era", "year", "quarter", "month", "weekOfYear", "weekday", "day", "dayPeriod",
    "hour", "minute", "second", "timeZoneName",
};
static_assert(countOf(kFieldCodes) == PrIntlDateTimeField_Count);

// The bit of a language's key that names its short name.
constexpr uint32_t kLanguageShort = 1u << 31;

// Returns a name of the display table, or the null view where the locale has none.
PrStringView displayText(uint16_t data, IntlDisplayKind kind, uint32_t id) {
    PrStringView text = intlLocaleText(kIntlDisplayTable, data, uint32_t(kind) << 16 | id);
    return text.size > 0 ? text : PrStringView{};
}

// Returns the name of a language, its script and its region, as en-GB is British English, the short name first where
// `shortName` is set, or the null view where the locale has none.
PrStringView languageName(uint16_t data, PrLocale locale, bool shortName) {
    if (shortName) {
        PrStringView text = intlLocaleText(kIntlLanguageTable, data, locale | kLanguageShort);
        if (text.size > 0)
            return text;
    }
    PrStringView text = intlLocaleText(kIntlLanguageTable, data, locale);
    return text.size > 0 ? text : PrStringView{};
}

// Returns the name of a region, the short name first where `shortName` is set, or the null view.
PrStringView regionName(uint16_t data, PrRegion region, bool shortName) {
    if (region == PrRegion_None)
        return {};
    PrStringView text = shortName ? displayText(data, IntlDisplayKind_RegionShort, region) : PrStringView{};
    return text.data != nullptr ? text : displayText(data, IntlDisplayKind_Region, region);
}

// Returns the name of the script `code`, which is titlecase, or the null view: Zzzz is the unknown script, which the
// locale names, and any other code that is no script has none.
PrStringView scriptName(uint16_t data, PrStringView code) {
    PrScript script = prScriptFromCode(code);
    if (script == PrScript_Zzzz && code != "Zzzz")
        return {};
    return displayText(data, IntlDisplayKind_Script, script);
}

// Returns the name of the variant `subtag`, which is lowercase, or the null view.
PrStringView variantName(uint16_t data, PrStringView subtag) {
    uint32_t at = partitionPoint(0, kIntlDisplayVariantCount, [&](uint32_t i) {
        return prStringCompare(intlTableText(kIntlDisplayTable, kIntlDisplayVariants[i]), subtag) < 0;
    });
    if (at == kIntlDisplayVariantCount || intlTableText(kIntlDisplayTable, kIntlDisplayVariants[at]) != subtag)
        return {};
    return displayText(data, IntlDisplayKind_Variant, at);
}

// Appends `pattern`, which joins two texts as {0} and {1}.
void appendPattern(PrTextBuffer* out, PrStringView pattern, PrStringView first, PrStringView second) {
    for (size_t i = 0; i < pattern.size; ++i) {
        if (pattern.data[i] == '{' && i + 2 < pattern.size && pattern.data[i + 2] == '}' &&
                (pattern.data[i + 1] == '0' || pattern.data[i + 1] == '1')) {
            prTextBufferAppend(out, pattern.data[i + 1] == '0' ? first : second);
            i += 2;
        } else {
            prTextBufferAppend(out, PrStringView{pattern.data + i, 1});
        }
    }
}

// Appends the name of a language identifier (UTS #35, "Display Name Elements"): its dialect's name, which the locale
// gives a language with both its script and its region, or with the one of them that it has, and else the language's
// own; then the names of the script, the region and the variants that the dialect does not name, joined in the locale's
// patterns. Returns false where a name is lacking, having appended the identifier or the subtag instead.
bool appendLanguage(const PrIntlDisplayNames& names, PrStringView code, PrTextBuffer* out) {
    PrLocaleIdParts parts = prLocaleIdParts(code);
    PrLanguage language = prLanguageFromSubtag(parts.language);
    PrScript script = prScriptFromCode(parts.script);
    PrRegion region = prRegionFromSubtag(parts.region);
    bool shortNames = names.options.style != PrIntlDisplayStyle_Long;
    bool withScript = parts.script.size > 0;
    bool withRegion = parts.region.size > 0;
    PrStringView name = {};
    if (names.options.languageDisplay == PrIntlLanguageDisplay_Dialect && language != PrLanguage_None) {
        bool knownScript = script != PrScript_Zzzz;
        bool knownRegion = region != PrRegion_None;
        if (withScript && withRegion && knownScript && knownRegion) {
            name = languageName(names.data, prLocaleMake(language, script, region), shortNames);
            if (name.data != nullptr)
                withScript = withRegion = false;
        } else if (withScript && !withRegion && knownScript) {
            name = languageName(names.data, prLocaleMake(language, script, PrRegion_None), shortNames);
            withScript = name.data == nullptr;
        } else if (withRegion && !withScript && knownRegion) {
            name = languageName(names.data, prLocaleMake(language, PrScript_Zzzz, region), shortNames);
            withRegion = name.data == nullptr;
        }
    }
    if (name.data == nullptr && language != PrLanguage_None)
        name = languageName(names.data, prLocaleMake(language, PrScript_Zzzz, PrRegion_None), shortNames);
    if (name.data == nullptr) {
        prTextBufferAppend(out, code);
        return false;
    }
    // The qualifiers: each name, or its subtag where the locale has none.
    bool complete = true;
    PrTextBuffer qualifiers = {};
    PrStringView separator = displayText(names.data, IntlDisplayKind_Pattern, IntlDisplayPattern_Separator);
    if (separator.data == nullptr)
        separator = "{0}, {1}";
    auto qualify = [&](PrStringView text, PrStringView subtag) {
        complete = complete && text.data != nullptr;
        PrStringView shown = text.data != nullptr ? text : subtag;
        if (qualifiers.size == 0) {
            prTextBufferAppend(&qualifiers, shown);
            return;
        }
        PrTextBuffer joined = {};
        appendPattern(&joined, separator, prTextBufferView(&qualifiers), shown);
        prTextBufferReset(&qualifiers);
        qualifiers = joined;
    };
    if (withScript)
        qualify(scriptName(names.data, parts.script), parts.script);
    if (withRegion)
        qualify(regionName(names.data, region, shortNames), parts.region);
    PrStringView variants = parts.variants;
    while (variants.size > 0) {
        size_t hyphen = prStringFindByte(variants, '-');
        PrStringView variant = prStringSlice(variants, 0, hyphen);
        qualify(variantName(names.data, variant), variant);
        if (hyphen == variants.size)
            break;
        variants = prStringSlice(variants, hyphen + 1, variants.size - hyphen - 1);
    }
    if (qualifiers.size == 0) {
        prTextBufferAppend(out, name);
    } else {
        PrStringView pattern = displayText(names.data, IntlDisplayKind_Pattern, IntlDisplayPattern_Locale);
        appendPattern(out, pattern.data != nullptr ? pattern : PrStringView{"{0} ({1})"}, name,
            prTextBufferView(&qualifiers));
    }
    prTextBufferReset(&qualifiers);
    return complete;
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

PrStringView prIntlDateTimeFieldCode(PrIntlDateTimeField field) {
    return field < PrIntlDateTimeField_Count ? kFieldCodes[field] : PrStringView{};
}

PrIntlDateTimeField prIntlDateTimeFieldFromCode(PrStringView code) {
    for (uint32_t i = 0; i < PrIntlDateTimeField_Count; ++i) {
        if (kFieldCodes[i] == code)
            return PrIntlDateTimeField(i);
    }
    return PrIntlDateTimeField_Count;
}

PrIntlDisplayNames* prIntlDisplayNamesCreate(PrIntlLocale locale, const PrIntlDisplayNamesOptions* options) {
    PrIntlDisplayNames* names = allocZeroed<PrIntlDisplayNames>();
    names->locale = locale;
    names->data = intlDataLocale(locale);
    names->options = *options;
    return names;
}

void prIntlDisplayNamesDestroy(PrIntlDisplayNames* PR_NULLABLE names) {
    prMemoryFree(names);
}

PrIntlLocale prIntlDisplayNamesLocale(const PrIntlDisplayNames* names) {
    return names->locale;
}

const PrIntlDisplayNamesOptions* prIntlDisplayNamesOptions(const PrIntlDisplayNames* names) {
    return &names->options;
}

bool prIntlDisplayNamesAppend(const PrIntlDisplayNames* names, PrStringView code, PrTextBuffer* out) {
    PrStringView name = {};
    bool shortNames = names->options.style != PrIntlDisplayStyle_Long;
    switch (names->options.type) {
        case PrIntlDisplayType_Language: return appendLanguage(*names, code, out);
        case PrIntlDisplayType_Region: name = regionName(names->data, prRegionFromSubtag(code), shortNames); break;
        case PrIntlDisplayType_Script: name = scriptName(names->data, code); break;
        case PrIntlDisplayType_Currency: name = intlCurrencyName(names->data, code); break;
        case PrIntlDisplayType_Calendar: {
            PrCalendar calendar = prCalendarFromType(code);
            if (calendar != PrCalendar_None)
                name = displayText(names->data, IntlDisplayKind_Calendar, calendar);
            break;
        }
        default: {
            PrIntlDateTimeField field = prIntlDateTimeFieldFromCode(code);
            if (field < PrIntlDateTimeField_Count)
                name = displayText(names->data, IntlDisplayKind_Field, uint32_t(field) * 3 + names->options.style);
            break;
        }
    }
    prTextBufferAppend(out, name.data != nullptr ? name : code);
    return name.data != nullptr;
}
