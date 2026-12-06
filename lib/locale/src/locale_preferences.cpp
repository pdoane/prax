// Locale preferences: the values of an identifier's -u- keywords, by CLDR's BCP 47 data (UTS #35, "Unicode Locale
// Extension Keys and Types").

#include "pr/locale_preferences.h"

#include "pr/ascii.h"
#include "pr/locale.h"
#include "pr/locale_id.h"
#include "pr/search.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "locale/src/locale_id_data.h"
#include "locale/src/locale_id_parse.h"

namespace pr_impl {

namespace {

// The longest type that a lookup folds: longer text names no type.
constexpr size_t kMaxType = 32;

// Returns the index of `type` in a sorted table of lowercase types whose first entry is the empty string for None, by
// its lowercase form or the type that the BCP 47 data's aliases of `key` replace it with. Returns zero for any other
// text.
template <uint32_t N>
uint32_t typeIndex(const char* const (&types)[N], const char* key, PrStringView type) {
    if (type.size == 0 || type.size > kMaxType)
        return 0;
    char lowered[kMaxType];
    for (size_t i = 0; i < type.size; ++i)
        lowered[i] = prAsciiLower(type.data[i]);
    PrStringView text{lowered, type.size};
    for (const LocaleKeywordAlias& alias : Span<const LocaleKeywordAlias>(kKeywordAliases, kKeywordAliasCount)) {
        if (text == alias.alias && PrStringView(alias.key) == key) {
            text = alias.value;
            break;
        }
    }
    uint32_t at = partitionPoint(1, N, [&](uint32_t i) { return prStringCompare(text, types[i]) > 0; });
    return at < N && text == types[at] ? at : 0;
}

// Returns the index of `value` in `names`, plus one, or zero if it is none of them.
template <uint32_t N>
uint8_t nameIndex(const char* const (&names)[N], PrStringView value) {
    for (uint32_t i = 0; i < N; ++i) {
        if (prAsciiEqualsFold(value, names[i]))
            return uint8_t(i + 1);
    }
    return 0;
}

// Returns the region of a -u-rg or -u-sd value: its two letters or three digits, before the subdivision that follows
// them.
PrRegion regionOfSubdivision(PrStringView value) {
    if (value.size < 3)
        return PrRegion_None;
    size_t size = prAsciiIsDigit(value.data[0]) ? 3 : 2;
    return value.size > size ? prRegionFromSubtag(prStringSlice(value, 0, size)) : PrRegion_None;
}

// Returns the preference of a -u-kn value, which is `true` where it is written without one.
PrCollationNumeric numericOf(PrStringView value) {
    if (value.size == 0 || value == "true")
        return PrCollationNumeric_On;
    return value == "false" ? PrCollationNumeric_Off : PrCollationNumeric_None;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLocalePreferences prLocalePreferencesFromId(PrStringView id) {
    static const char* const kHourCycles[] = {"h11", "h12", "h23", "h24"};
    static const char* const kCaseFirsts[] = {"upper", "lower", "false"};
    static const char* const kWeekdays[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
    static const char* const kMeasurements[] = {"metric", "ussystem", "uksystem"};
    PrLocalePreferences preferences = {};
    LocaleId parsed = {};
    if (localeIdParse(id, &parsed)) {
        for (const LocaleKeyword& keyword : parsed.keywords.span()) {
            PrStringView key = keyword.key;
            PrStringView value = keyword.value;
            if (key == "rg")
                preferences.region = regionOfSubdivision(value);
            else if (key == "sd")
                preferences.subdivision = regionOfSubdivision(value);
            else if (key == "ca")
                preferences.calendar = prCalendarFromType(value);
            else if (key == "nu")
                preferences.numbering = prNumberingSystemFromType(value);
            else if (key == "co")
                preferences.collation = prCollationFromType(value);
            else if (key == "hc")
                preferences.hourCycle = nameIndex(kHourCycles, value);
            else if (key == "kf")
                preferences.caseFirst = nameIndex(kCaseFirsts, value);
            else if (key == "kn")
                preferences.numeric = numericOf(value);
            else if (key == "fw")
                preferences.firstDay = nameIndex(kWeekdays, value);
            else if (key == "ms")
                preferences.measurement = nameIndex(kMeasurements, value);
        }
    }
    localeIdReset(&parsed);
    return preferences;
}

PrRegion prLocalePreferencesRegion(PrStringView id, const PrLocalePreferences* preferences) {
    if (preferences->region != PrRegion_None)
        return preferences->region;
    PrRegion region = prRegionFromSubtag(prLocaleIdParts(id).region);
    if (region != PrRegion_None)
        return region;
    if (preferences->subdivision != PrRegion_None)
        return preferences->subdivision;
    PrTextBuffer likely = {};
    prLocaleIdMaximize(id, &likely);
    region = prRegionFromSubtag(prLocaleIdParts(prTextBufferView(&likely)).region);
    prTextBufferReset(&likely);
    return region != PrRegion_None ? region : PrRegion_001;
}

PrCalendar prCalendarFromType(PrStringView type) {
    return PrCalendar(typeIndex(kCalendarTypes, "ca", type));
}

PrNumberingSystem prNumberingSystemFromType(PrStringView type) {
    return PrNumberingSystem(typeIndex(kNumberingSystemTypes, "nu", type));
}

PrCollation prCollationFromType(PrStringView type) {
    return PrCollation(typeIndex(kCollationTypes, "co", type));
}

PrStringView prCalendarType(PrCalendar calendar) {
    return calendar < kCalendarTypeCount ? kCalendarTypes[calendar] : PrStringView{};
}

PrStringView prNumberingSystemType(PrNumberingSystem numbering) {
    return numbering < kNumberingSystemTypeCount ? kNumberingSystemTypes[numbering] : PrStringView{};
}

PrStringView prCollationType(PrCollation collation) {
    return collation < kCollationTypeCount ? kCollationTypes[collation] : PrStringView{};
}
