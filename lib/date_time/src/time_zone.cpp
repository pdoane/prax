// Time zones: their names (time_zone_data.cpp), and their offsets, from the TZif files of the IANA Time Zone Database
// that the build includes (time_zone_tzif_data.cpp).

#include "pr/time_zone.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/date_time.h"
#include "pr/memory.h"
#include "pr/search.h"

#include "date_time/src/time_zone_data.h"
#include "date_time/src/time_zone_tzif.h"

namespace pr_impl {
namespace {

constexpr int64_t kSecondsPerDay = 86400;

// The offset time zones follow the zones of the database's range of values, from the greatest offset behind UTC.
constexpr uint32_t kFirstOffsetZone = 0x8000;
constexpr uint32_t kOffsetZoneCount = 2 * kPrTimeZoneMaxOffsetMinutes + 1;
static_assert(kTimeZoneCount <= kFirstOffsetZone && kFirstOffsetZone + kOffsetZoneCount <= kPrTimeZoneMissing,
    "the offset time zones are values of no other zone");

// The identifiers of the offset time zones, each of six bytes, as +05:30.
constexpr uint32_t kOffsetNameSize = 6;
struct OffsetNames {
    char text[kOffsetZoneCount * kOffsetNameSize];
};

constexpr OffsetNames offsetNames() {
    OffsetNames names = {};
    for (uint32_t i = 0; i < kOffsetZoneCount; ++i) {
        int32_t minutes = int32_t(i) - kPrTimeZoneMaxOffsetMinutes;
        int32_t magnitude = minutes < 0 ? -minutes : minutes;
        char* name = names.text + i * kOffsetNameSize;
        name[0] = minutes < 0 ? '-' : '+';
        name[1] = char('0' + magnitude / 600);
        name[2] = char('0' + magnitude / 60 % 10);
        name[3] = ':';
        name[4] = char('0' + magnitude % 60 / 10);
        name[5] = char('0' + magnitude % 10);
    }
    return names;
}

constexpr OffsetNames kOffsetNames = offsetNames();

// Reads an offset of hours and minutes, as +05, +0530 or +05:30, into `*minutes`. Returns false if `text` is not one.
bool readOffset(PrStringView text, int32_t* minutes) {
    if (text.size < 3 || (text.data[0] != '+' && text.data[0] != '-'))
        return false;
    auto digit = [&](size_t i) { return i < text.size && prAsciiIsDigit(text.data[i]); };
    if (!digit(1) || !digit(2))
        return false;
    int32_t hours = (text.data[1] - '0') * 10 + (text.data[2] - '0');
    int32_t rest = 0;
    size_t at = 3;
    if (at < text.size) {
        if (text.data[at] == ':')
            ++at;
        if (!digit(at) || !digit(at + 1) || at + 2 != text.size)
            return false;
        rest = (text.data[at] - '0') * 10 + (text.data[at + 1] - '0');
    }
    if (hours > 23 || rest > 59)
        return false;
    *minutes = (hours * 60 + rest) * (text.data[0] == '-' ? -1 : 1);
    return true;
}

PrStringView nameText(const TimeZoneName& name) {
    return PrStringView{kTimeZoneText + name.offset, name.size};
}

// The zones of the database once read from their TZif files, by PrTimeZone, or null. A thread that loses the race to
// publish one frees its own.
Atomic<TimeZoneTzif*> gZones[kTimeZoneCount];

// Returns a zone of the database, reading its TZif file on first use.
const TimeZoneTzif& zoneOf(PrTimeZone zone) {
    PR_ASSERT(zone < kTimeZoneCount);
    TimeZoneTzif* found = gZones[zone].load();
    if (found != nullptr)
        return *found;
    TimeZoneTzif* made = allocZeroed<TimeZoneTzif>();
    TimeZoneTzifSpan span = kTimeZoneTzifSpans[zone];
    bool read = timeZoneTzifRead(PrByteView{kTimeZoneTzif + span.offset, span.size}, made);
    PR_ASSERT(read);
    (void)read;
    TimeZoneTzif* expected = nullptr;
    if (gZones[zone].cas(expected, made))
        return *made;
    timeZoneTzifReset(made);
    prMemoryFree(made);
    return *expected;
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

uint32_t prTimeZoneCount(void) {
    return kTimeZoneCount;
}

PrTimeZone prTimeZoneFromOffset(int32_t minutes) {
    if (minutes < -kPrTimeZoneMaxOffsetMinutes || minutes > kPrTimeZoneMaxOffsetMinutes)
        return kPrTimeZoneMissing;
    return PrTimeZone(kFirstOffsetZone + uint32_t(minutes + kPrTimeZoneMaxOffsetMinutes));
}

bool prTimeZoneIsOffset(PrTimeZone zone, int32_t* PR_NULLABLE minutes) {
    if (zone < kFirstOffsetZone || zone >= kFirstOffsetZone + kOffsetZoneCount)
        return false;
    if (minutes != nullptr)
        *minutes = int32_t(zone - kFirstOffsetZone) - kPrTimeZoneMaxOffsetMinutes;
    return true;
}

PrStringView prTimeZoneName(PrTimeZone zone) {
    if (prTimeZoneIsOffset(zone, nullptr))
        return PrStringView{kOffsetNames.text + (zone - kFirstOffsetZone) * kOffsetNameSize, kOffsetNameSize};
    PR_ASSERT(zone < kTimeZoneCount);
    return nameText(kTimeZoneNames[kTimeZonePrimaryNames[zone]]);
}

PrTimeZone prTimeZoneFromName(PrStringView name, PrStringView* PR_NULLABLE spelled) {
    int32_t minutes = 0;
    if (readOffset(name, &minutes)) {
        PrTimeZone zone = prTimeZoneFromOffset(minutes);
        if (spelled != nullptr)
            *spelled = prTimeZoneName(zone);
        return zone;
    }
    uint32_t at = partitionPoint(0, kTimeZoneNameCount, [&](uint32_t i) {
        return prAsciiCompareFold(nameText(kTimeZoneNames[i]), name) < 0;
    });
    if (at == kTimeZoneNameCount || !prAsciiEqualsFold(nameText(kTimeZoneNames[at]), name))
        return kPrTimeZoneMissing;
    if (spelled != nullptr)
        *spelled = nameText(kTimeZoneNames[at]);
    return kTimeZoneNames[at].zone;
}

PrTimeZoneOffset prTimeZoneOffset(PrTimeZone zone, int64_t time) {
    int32_t minutes = 0;
    if (prTimeZoneIsOffset(zone, &minutes))
        return PrTimeZoneOffset{.seconds = minutes * 60};
    return timeZoneTzifOffset(zoneOf(zone), time);
}

int32_t prTimeZoneOffsetSeconds(PrTimeZone zone, int64_t time) {
    return prTimeZoneOffset(zone, time).seconds;
}

PrDateTime prTimeZoneDateTime(PrTimeZone zone, PrTimeSystem time) {
    return prDateTimeFromSystem(time, prTimeZoneOffsetSeconds(zone, prTimeSystemToUnixSeconds(time)));
}

uint32_t prTimeZoneLocalOffsets(PrTimeZone zone, int64_t local, int32_t out[PR_NONNULL 2]) {
    // The offsets a day before and after bound those that the clock may have at `local`, as no zone of the database
    // changes its offset twice within two days. Each is the clock's at `local` if the moment that it gives has it.
    int32_t candidates[2] = {
        prTimeZoneOffsetSeconds(zone, local - kSecondsPerDay),
        prTimeZoneOffsetSeconds(zone, local + kSecondsPerDay),
    };
    uint32_t count = 0;
    for (uint32_t i = 0; i < 2; ++i) {
        int32_t offset = candidates[i];
        if (i == 1 && offset == candidates[0])
            break;
        if (prTimeZoneOffsetSeconds(zone, local - offset) == offset)
            out[count++] = offset;
    }
    // The earlier moment is the one of the greater offset.
    if (count == 2 && out[0] < out[1]) {
        int32_t greater = out[1];
        out[1] = out[0];
        out[0] = greater;
    }
    return count;
}
