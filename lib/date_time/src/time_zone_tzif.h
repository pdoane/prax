// A zone's offsets as a TZif file holds them, the form in which platforms keep the IANA Time Zone Database (RFC 9636):
// its transitions, the local time type that each begins, and the rule of its footer, a TZ string (POSIX's "Environment
// Variables", as RFC 9636 extends it), which holds past its last transition.
//
// RFC 9636 - https://www.rfc-editor.org/rfc/rfc9636

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/raw_array.h"
#include "pr/time_zone.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The kinds of a day of a TZ string's rule: the day of the year from 1 to 365 that never counts February 29 (Jn), the
// day of the year from 0 that counts it (n), or a weekday of a week of a month, the fifth week its last (Mm.w.d).
enum {
    TimeZoneTzifDay_Julian,
    TimeZoneTzifDay_Ordinal,
    TimeZoneTzifDay_Weekday,
};
typedef uint8_t TimeZoneTzifDay;

// A change of a TZ string's rule: its day, a day of the year or a weekday of a week of a month by its kind, and the
// time of day of the change, in seconds on the clock before it, which may be negative or past a day.
struct TimeZoneTzifChange {
    TimeZoneTzifDay kind;
    uint8_t month;
    uint8_t week;
    uint8_t weekday;
    uint16_t day;
    int32_t time;
};

// A TZ string's rule: its standard offset, and, if it changes, its other offset and the changes to it and back, each
// offset in seconds ahead of UTC.
struct TimeZoneTzifRule {
    int32_t standard;
    int32_t other;
    bool changes;
    TimeZoneTzifChange start;
    TimeZoneTzifChange end;
};

// A zone's offsets: the times of its transitions, sorted, the offset that each begins, the offset before the first, and
// the rule past the last, where the file has one. A clock keeps daylight time where its summer's time is: of a time
// type and the one beside it that the file marks otherwise, the one of the greater offset, as the zones that save less
// than none in winter call their summer's time standard time.
struct TimeZoneTzif {
    RawArray<int64_t> times;
    RawArray<PrTimeZoneOffset> offsets;
    PrTimeZoneOffset initial;
    TimeZoneTzifRule rule;
    bool hasRule;
};

// Reads a TZ string's rule, as `EST5EDT,M3.2.0,M11.1.0`, into `out`. Returns false if `text` is not one.
bool timeZoneTzifReadRule(PrStringView text, TimeZoneTzifRule* out);

// Reads the TZif file `bytes` into `out`, which is empty. Returns false, leaving it empty, if the bytes are no TZif
// file.
bool timeZoneTzifRead(PrByteView bytes, TimeZoneTzif* out);

// Frees the zone's offsets and empties it.
void timeZoneTzifReset(TimeZoneTzif* zone);

// Returns the zone's offset at `time`, in seconds since 1970-01-01 00:00 UTC.
PrTimeZoneOffset timeZoneTzifOffset(const TimeZoneTzif& zone, int64_t time);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
