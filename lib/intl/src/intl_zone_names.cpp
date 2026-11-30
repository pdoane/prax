// The names of time zones in a locale (UTS #35, "Time Zone Names", "Using Time Zone Names"), from the zones' metazones
// and each locale's names of them (intl_zone_data.h).
//
// uts35 - https://www.unicode.org/reports/tr35/tr35-dates.html#Using_Time_Zone_Names

#include "intl/src/intl_zone_names.h"

#include "pr/intl_time_zone.h"
#include "pr/locale.h"
#include "pr/search.h"
#include "pr/string_ops.h"

#include "intl/src/intl_display.h"
#include "intl/src/intl_entry.h"
#include "intl/src/intl_zone_data.h"

namespace pr_impl {

namespace {

constexpr int64_t kSecondsPerDay = 86400;

// How near daylight time must be for a zone's generic name to be its metazone's, rather than its standard name: the
// days around a moment that a season of daylight time reaches into.
constexpr int64_t kDaylightNear = 184 * kSecondsPerDay;

// The forms of a name, as an entry numbers them: long generic, standard and daylight, then short.
enum {
    Form_Generic,
    Form_Standard,
    Form_Daylight,
    Form_Short = 3,
};
typedef uint32_t Form;

// Returns `value` divided by `divisor`, rounded toward negative infinity.
int64_t floorDivide(int64_t value, int64_t divisor) {
    int64_t quotient = value / divisor;
    return quotient - (value % divisor < 0 ? 1 : 0);
}

// Returns a locale's name of a kind, a zone or metazone, and a form: the null view where it names none.
PrStringView nameOf(uint16_t data, IntlZoneNameKind kind, uint32_t target, uint32_t form) {
    uint32_t key = uint32_t(kind) << 24 | target << 4 | form;
    PrStringView name = intlLocaleText(kIntlZoneTable, data, key);
    return name.size > 0 ? name : PrStringView{};
}

// Returns the metazone that a zone is in at `time`, or kIntlNoMetazone.
uint16_t metazoneAt(PrTimeZone zone, int64_t time) {
    int64_t minute = floorDivide(time, 60);
    uint32_t first = kIntlMetazoneUseRuns[zone];
    uint32_t end = kIntlMetazoneUseRuns[zone + 1];
    uint32_t at = partitionPoint(first, end, [&](uint32_t i) { return kIntlMetazoneUses[i].start <= minute; });
    return at > first ? kIntlMetazoneUses[at - 1].metazone : kIntlNoMetazone;
}

// Returns the golden zone of a metazone in a region, and with `world`, in the world where the region has none, or
// kPrTimeZoneMissing.
PrTimeZone goldenOf(uint16_t metazone, PrRegion region, bool world) {
    auto find = [&](PrRegion r) -> PrTimeZone {
        uint32_t key = uint32_t(metazone) << 16 | r;
        uint32_t at = partitionPoint(0, kIntlMetazoneGoldenCount, [&](uint32_t i) {
            return kIntlMetazoneGolden[i].key < key;
        });
        if (at < kIntlMetazoneGoldenCount && kIntlMetazoneGolden[at].key == key)
            return kIntlMetazoneGolden[at].zone;
        return kPrTimeZoneMissing;
    };
    PrTimeZone zone = find(region);
    if (zone == kPrTimeZoneMissing && world)
        zone = find(PrRegion_001);
    return zone;
}

// Appends `pattern` with `first` in place of {0} and `second` in place of {1}.
void appendFormat(PrTextBuffer* out, PrStringView pattern, PrStringView first, PrStringView second) {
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

// Appends a zone's exemplar city: the locale's, or else its identifier's last part, with spaces for underscores.
// Returns false for a zone whose identifier names no city, as UTC and Etc/GMT+5.
bool appendCity(uint16_t data, PrTimeZone zone, PrTextBuffer* out) {
    PrStringView city = nameOf(data, IntlZoneNameKind_City, zone, 0);
    if (city.data != nullptr) {
        prTextBufferAppend(out, city);
        return true;
    }
    PrStringView id = prTimeZoneName(zone);
    size_t slash = prStringFindLastByte(id, '/');
    if (slash == id.size || prStringStartsWith(id, "Etc/"))
        return false;
    for (size_t i = slash + 1; i < id.size; ++i)
        prTextBufferAppend(out, id.data[i] == '_' ? PrStringView{" "} : PrStringView{id.data + i, 1});
    return true;
}

// Returns whether a zone keeps daylight time near `time`, within kDaylightNear on either side. No zone keeps daylight
// time for less than a week.
bool daylightNear(PrTimeZone zone, int64_t time) {
    for (int64_t at = time - kDaylightNear; at <= time + kDaylightNear; at += 7 * kSecondsPerDay) {
        if (prTimeZoneOffset(zone, at).daylight)
            return true;
    }
    return false;
}

// Appends a zone's generic location name: its region's time where it is the region's primary zone, and its city's time
// where it is not. Returns false for a zone of no region.
bool appendLocation(uint16_t data, PrTimeZone zone, PrTextBuffer* out) {
    PrRegion region = prIntlTimeZoneRegion(zone);
    if (region == PrRegion_None)
        return false;
    PrStringView format = intlZoneFormat(data, IntlZoneFormat_Region);
    bool primary = (kIntlZonePrimary[zone / 8] >> zone % 8 & 1) != 0;
    PrStringView name = primary ? intlRegionName(data, region) : PrStringView{};
    PrTextBuffer place = {};
    if (name.data == nullptr && appendCity(data, zone, &place))
        name = prTextBufferView(&place);
    bool found = name.data != nullptr;
    if (found)
        appendFormat(out, format.data != nullptr ? format : PrStringView{"{0}"}, name, {});
    prTextBufferReset(&place);
    return found;
}

// Appends a zone's specific name at `time`: its own, or its metazone's, of standard or daylight time.
bool appendSpecific(uint16_t data, PrTimeZone zone, int64_t time, uint32_t form, PrTextBuffer* out) {
    PrStringView name = nameOf(data, IntlZoneNameKind_Zone, zone, form);
    uint16_t metazone = metazoneAt(zone, time);
    if (name.data == nullptr && metazone != kIntlNoMetazone)
        name = nameOf(data, IntlZoneNameKind_Metazone, metazone, form);
    if (name.data == nullptr)
        return false;
    prTextBufferAppend(out, name);
    return true;
}

// Appends a zone's generic name at `time` (UTS #35, "Generic non-location format"): its own; its standard name, where
// its clock keeps no daylight time near the moment; its metazone's, where the metazone's golden zone in the locale's
// region keeps the zone's offset; and the metazone's with the zone's location otherwise.
bool appendGeneric(uint16_t data, PrRegion region, PrTimeZone zone, int64_t time, uint32_t shortForm, PrTextBuffer* out) {
    PrStringView own = nameOf(data, IntlZoneNameKind_Zone, zone, shortForm + Form_Generic);
    if (own.data != nullptr) {
        prTextBufferAppend(out, own);
        return true;
    }
    uint16_t metazone = metazoneAt(zone, time);
    if (metazone == kIntlNoMetazone)
        return appendLocation(data, zone, out);
    PrStringView generic = nameOf(data, IntlZoneNameKind_Metazone, metazone, shortForm + Form_Generic);
    PrTimeZoneOffset offset = prTimeZoneOffset(zone, time);
    if (!offset.daylight && !daylightNear(zone, time)) {
        // A standard name that is the generic one is the generic name, which the locale writes for both.
        PrTextBuffer standard = {};
        bool distinct = appendSpecific(data, zone, time, shortForm + Form_Standard, &standard) &&
            !(generic.data != nullptr && prTextBufferView(&standard) == generic);
        if (distinct)
            prTextBufferAppend(out, prTextBufferView(&standard));
        prTextBufferReset(&standard);
        if (distinct)
            return true;
    }
    if (generic.data == nullptr)
        return appendLocation(data, zone, out);
    PrTimeZone golden = goldenOf(metazone, region, true);
    bool same = golden == kPrTimeZoneMissing || golden == zone;
    if (!same) {
        // The golden zone's clock at the zone's local time: the offset of the earlier moment that shows it.
        int32_t offsets[2] = {};
        int64_t local = time + offset.seconds;
        uint32_t count = prTimeZoneLocalOffsets(golden, local, offsets);
        PrTimeZoneOffset other = prTimeZoneOffset(golden, count > 0 ? local - offsets[0] : time);
        same = other.seconds == offset.seconds && other.daylight == offset.daylight;
    }
    if (same) {
        prTextBufferAppend(out, generic);
        return true;
    }
    // A partial location: the region's name where the zone is the metazone's golden zone there, else its city.
    PrRegion zoneRegion = prIntlTimeZoneRegion(zone);
    PrStringView place = {};
    if (zoneRegion != PrRegion_None && goldenOf(metazone, zoneRegion, false) == zone)
        place = intlRegionName(data, zoneRegion);
    PrTextBuffer city = {};
    if (place.data == nullptr) {
        if (!appendCity(data, zone, &city))
            prTextBufferAppend(&city, prTimeZoneName(zone));
        place = prTextBufferView(&city);
    }
    PrStringView fallback = intlZoneFormat(data, IntlZoneFormat_Fallback);
    appendFormat(out, fallback.data != nullptr ? fallback : PrStringView{"{1} ({0})"}, place, generic);
    prTextBufferReset(&city);
    return true;
}

} // namespace

PrStringView intlZoneFormat(uint16_t data, IntlZoneFormat which) {
    uint32_t key = uint32_t(IntlDateKind_ZoneFormat) << 22 | which;
    return intlLocaleText(kIntlDateTable, data, key);
}

bool intlZoneNameAppend(uint16_t data, PrRegion region, PrTimeZone zone,
        int64_t time, IntlZoneStyle style, PrTextBuffer* out) {
    switch (style) {
        case IntlZoneStyle_ShortSpecific:
        case IntlZoneStyle_LongSpecific: {
            uint32_t form = prTimeZoneOffset(zone, time).daylight ? Form_Daylight : Form_Standard;
            return appendSpecific(data, zone, time, (style == IntlZoneStyle_ShortSpecific ? Form_Short : 0) + form, out);
        }
        case IntlZoneStyle_ShortGeneric: return appendGeneric(data, region, zone, time, Form_Short, out);
        case IntlZoneStyle_LongGeneric: return appendGeneric(data, region, zone, time, 0, out);
        default: return appendLocation(data, zone, out);
    }
}

} // namespace pr_impl
