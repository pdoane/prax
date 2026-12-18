// The pages of regions: the conventions of the locale's region, and the time zones.

#include "examples/intl_features/pages_region.h"

#include "pr/ascii.h"
#include "pr/date_time.h"
#include "pr/intl_collation.h"
#include "pr/intl_region.h"
#include "pr/intl_time_zone.h"
#include "pr/locale.h"
#include "pr/locale_id.h"
#include "pr/locale_preferences.h"
#include "pr/text_buffer.h"
#include "pr/time.h"

#include "examples/intl_features/theme.h"

namespace intl_features {

namespace {

constexpr int64_t kSecondsPerDay = 86400;

constexpr PrStringView kWeekdays[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};

// Returns an offset from UTC as UTC+05:30 writes it, with its seconds where it has any, as local mean times do.
String offsetText(int32_t offset) {
    uint32_t magnitude = uint32_t(offset < 0 ? -offset : offset);
    char sign = offset < 0 ? '-' : '+';
    uint32_t hours = magnitude / 3600;
    uint32_t minutes = magnitude / 60 % 60;
    uint32_t seconds = magnitude % 60;
    String text = format("UTC{}{}{}:{}{}", sign, hours < 10 ? "0" : "", hours, minutes < 10 ? "0" : "", minutes);
    if (seconds != 0)
        text = format("{}:{}{}", text, seconds < 10 ? "0" : "", seconds);
    return text;
}

// Returns `time`, seconds since 1970-01-01 UTC, as a zone's clock `offset` seconds ahead of UTC shows it.
String clockText(int64_t time, int32_t offset) {
    int64_t local = time + offset;
    int64_t days = local / kSecondsPerDay - (local % kSecondsPerDay < 0 ? 1 : 0);
    int64_t second = local - days * kSecondsPerDay;
    PrDateTime date = prDateTimeFromDays(days);
    date.hour = uint8_t(second / 3600);
    date.minute = uint8_t(second / 60 % 60);
    date.second = uint8_t(second % 60);
    PrTextBuffer out = {};
    prDateTimeFormat(date, PrDateTimeFormat_Simple, &out);
    String text(prTextBufferView(&out));
    prTextBufferReset(&out);
    return text;
}

// Appends `item` to a list that commas join.
void appendItem(String& list, PrStringView item) {
    list = list.isEmpty() ? String(item) : format("{}, {}", list, item);
}

// Returns true if `name` holds `filter`, ASCII case folded.
bool matches(PrStringView name, PrStringView filter) {
    if (filter.size == 0)
        return true;
    for (size_t i = 0; i + filter.size <= name.size; ++i) {
        if (prAsciiEqualsFold(PrStringView{name.data + i, filter.size}, filter))
            return true;
    }
    return false;
}

// Returns the first second at or after `from`, and before `to`, at which the zone's offset is no longer its offset at
// `from`. The zone changes its offset at most once between them.
int64_t changeBetween(PrTimeZone zone, int64_t from, int64_t to) {
    int32_t before = prTimeZoneOffsetSeconds(zone, from);
    while (to - from > 1) {
        int64_t middle = from + (to - from) / 2;
        if (prTimeZoneOffsetSeconds(zone, middle) == before)
            from = middle;
        else
            to = middle;
    }
    return to;
}

// The zone's changes of offset in the year of `now`, each found where its offset differs from the day before's, which
// holds because no zone changes its offset twice within two days.
void yearChanges(UiBuilder& ui, PrLayoutNode parent, PrTimeZone zone, int64_t now) {
    int64_t year = prDateTimeFromDays(now / kSecondsPerDay).year;
    PrDateTime first = {.year = year, .month = 1, .day = 1};
    PrDateTime last = {.year = year + 1, .month = 1, .day = 1};
    int64_t start = prDateTimeToDays(first) * kSecondsPerDay;
    int64_t end = prDateTimeToDays(last) * kSecondsPerDay;
    uint32_t count = 0;
    for (int64_t day = start; day < end; day += kSecondsPerDay) {
        int64_t next = day + kSecondsPerDay;
        int32_t before = prTimeZoneOffsetSeconds(zone, day);
        int32_t after = prTimeZoneOffsetSeconds(zone, next);
        if (before == after)
            continue;
        int64_t at = changeBetween(zone, day, next);
        String change = format("{}  →  {}", offsetText(before), offsetText(after));
        fact(ui, parent, clockText(at, before), change);
        ++count;
    }
    if (count == 0)
        note(ui, parent, format("The zone keeps {} all year.", offsetText(prTimeZoneOffsetSeconds(zone, start))));
}

} // namespace

void pageRegion(Features& f, UiBuilder& ui, PrLayoutNode page) {
    PrLocalePreferences preferences = prLocalePreferencesFromId(f.canonical);
    PrRegion region = prLocalePreferencesRegion(f.canonical, &preferences);

    UiElement conventions = section(ui, page, "Region");
    fact(ui, conventions, "Region", prRegionSubtag(region));
    note(ui, conventions, "The region whose conventions the locale follows: a -u-rg override, else its region subtag, "
        "else a -u-sd subdivision's region, else the region that its likely subtags add, else the world (001).");
    PrCalendar calendars[16];
    uint32_t count = prIntlRegionCalendars(region, calendars, 16);
    String list;
    for (uint32_t i = 0; i < count && i < 16; ++i)
        appendItem(list, prCalendarType(calendars[i]));
    fact(ui, conventions, "Calendars", list);
    const PrStringView cycles[] = {"", "h11 (0–11)", "h12 (1–12)", "h23 (0–23)", "h24 (1–24)"};
    PrHourCycle cycle = prIntlRegionHourCycles(region, prLocaleLanguage(prLocaleFromId(f.canonical))).preferred;
    fact(ui, conventions, "Hour cycle", cycles[cycle < 5 ? cycle : 0]);
    PrIntlWeek week = prIntlRegionWeek(region);
    PrDateTimeWeekday firstDay = week.firstDay;
    if (preferences.firstDay != 0)
        firstDay = PrDateTimeWeekday(preferences.firstDay - 1);
    fact(ui, conventions, "First day of the week", kWeekdays[firstDay]);
    String weekend(kWeekdays[week.weekendStart]);
    if (week.weekendEnd != week.weekendStart)
        weekend = format("{} to {}", kWeekdays[week.weekendStart], kWeekdays[week.weekendEnd]);
    fact(ui, conventions, "Weekend", weekend);
    fact(ui, conventions, "First week's fewest days", format("{}", week.minimalDays));

    UiElement text = section(ui, page, "Text");
    PrTextBuffer likely = {};
    PrStringView script = prLocaleIdParts(f.canonical).script;
    if (script.size == 0) {
        prLocaleIdMaximize(f.canonical, &likely);
        script = prLocaleIdParts(prTextBufferView(&likely)).script;
    }
    const PrStringView directions[] = {"Unknown", "Left to right", "Right to left"};
    fact(ui, text, "Script", script);
    fact(ui, text, "Direction", directions[script.size > 0 ? prScriptDirection(prScriptFromCode(script)) : 0]);
    prTextBufferReset(&likely);
    fact(ui, text, "Numbering system", prNumberingSystemType(prIntlNumberingSystem(f.locale, PrNumberingSystem_None)));
    PrCollation collations[PrCollation_Count];
    uint32_t collationCount = prIntlLocaleCollations(f.locale, collations, PrCollation_Count);
    String collationList;
    for (uint32_t i = 0; i < collationCount; ++i)
        appendItem(collationList, prCollationType(collations[i]));
    fact(ui, text, "Collations", collationList);
    note(ui, text, "Beside each language's standard order and the order of searching, which every locale has.");

    UiElement zones = section(ui, page, "Time zones");
    UiElement chips = ui.div(zones).flexRow().flexWrap().gap(6);
    uint32_t shown = 0;
    for (uint32_t zone = 0; zone < prTimeZoneCount(); ++zone) {
        if (prIntlTimeZoneRegion(PrTimeZone(zone)) != region || region == PrRegion_None)
            continue;
        ++shown;
        if (chip(ui, chips, zone + 1, prTimeZoneName(PrTimeZone(zone)), false)) {
            f.zone = PrTimeZone(zone);
            f.page = Page_TimeZones;
        }
    }
    if (shown == 0)
        note(ui, zones, "No time zone keeps the time of this region.");
}

void pageTimeZones(Features& f, UiBuilder& ui, PrLayoutNode page) {
    int64_t now = prTimeSystemToUnixSeconds(prClockSystemNow(f.clock));

    UiElement local = section(ui, page, "Local");
    PrTimeZone here = f.localZone;
    // The list chooses the local zone until the user chooses another.
    if (f.zone == kPrTimeZoneMissing)
        f.zone = here;
    int32_t hereOffset = prTimeZoneOffsetSeconds(here, now);
    fact(ui, local, "Zone", prTimeZoneName(here));
    fact(ui, local, "Offset", offsetText(hereOffset));
    fact(ui, local, "Clock", clockText(now, hereOffset));
    note(ui, local, "The platform names the local zone, and the bundled IANA Time Zone Database gives its offsets, so "
        "every platform keeps the same time.");

    UiElement choose = section(ui, page, "Zones");
    textField(ui, choose, "zone-filter", "Filter", f.zoneFilter);
    UiElement list = ui.div(choose).flexRow().flexWrap().gap(6).maxH(240).overflowYScroll();
    for (uint32_t zone = 0; zone < prTimeZoneCount(); ++zone) {
        PrStringView name = prTimeZoneName(PrTimeZone(zone));
        if (!matches(name, f.zoneFilter))
            continue;
        if (chip(ui, list, zone + 1, name, f.zone == zone))
            f.zone = PrTimeZone(zone);
    }

    UiElement chosen = section(ui, page, prTimeZoneName(f.zone));
    int32_t offset = prTimeZoneOffsetSeconds(f.zone, now);
    fact(ui, chosen, "Region", prRegionSubtag(prIntlTimeZoneRegion(f.zone)));
    fact(ui, chosen, "Offset", offsetText(offset));
    fact(ui, chosen, "Clock", clockText(now, offset));
    UiElement names = section(ui, page, "Names");
    static const PrStringView kZoneNames[] = {
        "Short", "Long", "Short offset", "Long offset", "Short generic",
        "Long generic",
    };
    for (uint32_t style = PrIntlDateZoneName_Short; style <= PrIntlDateZoneName_LongGeneric; ++style) {
        PrIntlDateTimeFormatOptions options = {};
        options.timeZone = f.zone;
        options.timeZoneName = PrIntlDateZoneName(style);
        PrIntlDateTimeFormat* zoneNames = prIntlDateTimeFormatCreate(f.locale, &options);
        PrIntlFormatted out = {};
        prIntlDateTimeFormatAppend(zoneNames, double(now) * 1000, &out);
        PrStringView name = {};
        for (uint32_t i = 0; i < out.partCount; ++i) {
            if (out.parts[i].kind == PrIntlPartKind_TimeZoneName)
                name = prIntlFormattedPart(&out, i);
        }
        fact(ui, names, kZoneNames[style - 1], name);
        prIntlFormattedReset(&out);
        prIntlDateTimeFormatDestroy(zoneNames);
    }
    note(ui, names, "In the locale: the names of its metazone, standard or daylight as the moment is, or in general, "
        "its location's, or its offset where the locale names none.");
    UiElement changes = section(ui, page, "Changes this year");
    yearChanges(ui, changes, f.zone, now);
    note(ui, changes, "Each change is the moment that the zone's clock shows before it, and the offsets on either side.");
}

} // namespace intl_features
