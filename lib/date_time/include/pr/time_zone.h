// Time zones, as the IANA Time Zone Database defines them: each zone's offset from UTC through its history, and the
// rule that repeats past the years that the database lists. The zones, their names and their offsets are those of the
// release of the database that the build includes, so that every platform keeps the same time; the platform names only
// the local zone (lib/app's prAppTimeZone). pr/time_zones.h names the zones' values. Any thread may call these.
//
// A zone is a zone of the database, or an offset time zone, which keeps one offset from UTC, in minutes, as ECMA-262's
// offset time zone identifiers such as +05:30 name them.
//
// A zone of the database has a primary identifier and other names, which ECMA-402 takes from CLDR: a link of the
// database to a zone of the same country, such as Australia/Canberra to Australia/Sydney, names that zone, and a link
// to a zone of another country, such as Europe/Bratislava to Europe/Prague, is a zone of its own that keeps its
// target's offsets. UTC is the primary identifier of Etc/UTC, Etc/GMT and their links.
//
// Times are seconds since 1970-01-01 00:00 UTC, without leap seconds, as Unix time counts them, and local times are
// seconds since 1970-01-01 00:00 on the zone's clock.
//
// ECMA-402 - https://tc39.es/ecma402/#sec-time-zone-names
// tz - https://data.iana.org/time-zones/tz-link.html

#pragma once

#include "pr/base.h"
#include "pr/date_time.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A time zone: a zone of the database, by the index of its primary identifier among the zones' primary identifiers,
// sorted, below prTimeZoneCount(); or an offset time zone (prTimeZoneFromOffset).
typedef uint16_t PrTimeZone;

// No zone.
enum { kPrTimeZoneMissing = 0xffff };

// The greatest offset of an offset time zone, in minutes, either side of UTC (ECMA-262 #sec-time-zone-offset-strings).
enum { kPrTimeZoneMaxOffsetMinutes = 23 * 60 + 59 };

// Returns the number of zones of the database.
uint32_t prTimeZoneCount(void);

// Returns the offset time zone of `minutes` ahead of UTC, or kPrTimeZoneMissing for an offset greater than
// kPrTimeZoneMaxOffsetMinutes.
PrTimeZone prTimeZoneFromOffset(int32_t minutes);

// Returns true if `zone` is an offset time zone, and sets `*minutes` to its offset.
bool prTimeZoneIsOffset(PrTimeZone zone, int32_t* PR_NULLABLE minutes);

// Returns a zone's identifier: a zone of the database's primary identifier, or an offset time zone's, as +05:30.
PrStringView prTimeZoneName(PrTimeZone zone);

// Returns the zone that `name` names: a zone of the database by any of its names, matched ASCII case-insensitively, or
// an offset time zone by an offset of hours and minutes, as +05, +0530 or +05:30 (ECMA-262
// #sec-time-zone-offset-strings). Sets `*spelled` to the name as the database spells it, such as Asia/Calcutta for
// asia/calcutta, or to an offset time zone's identifier. Returns kPrTimeZoneMissing for a name of no zone.
PrTimeZone prTimeZoneFromName(PrStringView name, PrStringView* PR_NULLABLE spelled);

// A zone's offset at a time: the seconds that its clock is ahead of UTC, and whether its clock keeps daylight time,
// which a summer's saving is, as the names of zones call it (UTS #35, "Time Zone Names"). Where the database writes a
// winter's time as a saving less than none, as Ireland's, the summer's time is daylight time and the winter's standard
// time.
typedef struct PrTimeZoneOffset {
    int32_t seconds;
    bool daylight;
} PrTimeZoneOffset;

// Returns a zone's offset at `time`. An offset time zone keeps its own offset.
PrTimeZoneOffset prTimeZoneOffset(PrTimeZone zone, int64_t time);

// Returns a zone's offset from UTC at `time`, in seconds, which the zone's clock is ahead of UTC.
int32_t prTimeZoneOffsetSeconds(PrTimeZone zone, int64_t time);

// Returns the date and time that a zone's clock shows at `time`.
PrDateTime prTimeZoneDateTime(PrTimeZone zone, PrTimeSystem time);

// Writes the offsets that a zone's clock has when it shows `local` to `out`, the earlier moment's first, and returns
// their number: one, two where the clock goes back and shows the time twice, or none where it skips the time.
uint32_t prTimeZoneLocalOffsets(PrTimeZone zone, int64_t local, int32_t out[PR_NONNULL 2]);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
