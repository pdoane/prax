// TZif files (RFC 9636), and the rules of their TZ strings.

#include "date_time/src/time_zone_tzif.h"

#include "pr/ascii.h"
#include "pr/date_time.h"
#include "pr/memory.h"
#include "pr/search.h"
#include "pr/string_ops.h"

namespace pr_impl {
namespace {

constexpr int64_t kSecondsPerDay = 86400;

// Returns `value` divided by `divisor`, rounded toward negative infinity.
int64_t floorDivide(int64_t value, int64_t divisor) {
    int64_t quotient = value / divisor;
    return quotient - (value % divisor < 0 ? 1 : 0);
}

// Reads the file's big-endian integers, past whose end every read fails.
struct Reader {
    PrByteView bytes;
    size_t at;
    bool failed;

    const uint8_t* take(size_t count) {
        if (failed || bytes.size - at < count) {
            failed = true;
            return nullptr;
        }
        const uint8_t* taken = bytes.data + at;
        at += count;
        return taken;
    }

    uint32_t read32() {
        const uint8_t* b = take(4);
        return b != nullptr ? uint32_t(b[0]) << 24 | uint32_t(b[1]) << 16 | uint32_t(b[2]) << 8 | b[3] : 0;
    }

    int64_t read64() {
        uint64_t high = read32();
        uint64_t low = read32();
        return int64_t(high << 32 | low);
    }

    uint8_t readByte() {
        const uint8_t* b = take(1);
        return b != nullptr ? b[0] : 0;
    }
};

// The counts of a TZif header (RFC 9636, section 3.1).
struct Header {
    uint8_t version;
    uint32_t isutcnt;
    uint32_t isstdcnt;
    uint32_t leapcnt;
    uint32_t timecnt;
    uint32_t typecnt;
    uint32_t charcnt;
};

bool readHeader(Reader* r, Header* out) {
    const uint8_t* magic = r->take(4);
    if (magic == nullptr || magic[0] != 'T' || magic[1] != 'Z' || magic[2] != 'i' || magic[3] != 'f')
        return false;
    out->version = r->readByte();
    r->take(15);
    out->isutcnt = r->read32();
    out->isstdcnt = r->read32();
    out->leapcnt = r->read32();
    out->timecnt = r->read32();
    out->typecnt = r->read32();
    out->charcnt = r->read32();
    return !r->failed && out->typecnt != 0;
}

// The size of a data block whose times are `timeSize` bytes.
size_t blockSize(const Header& h, size_t timeSize) {
    return h.timecnt * timeSize + h.timecnt + h.typecnt * 6 + h.charcnt + h.leapcnt * (timeSize + 4) + h.isstdcnt + h.isutcnt;
}

// A TZ string's parts, read from its start.
struct RuleReader {
    PrStringView text;
    size_t at;

    bool atEnd() const { return at == text.size; }
    char peek() const { return at < text.size ? text.data[at] : '\0'; }

    // A designation: letters, or any text between < and >.
    bool name() {
        if (peek() == '<') {
            size_t close = prStringFindByte(prStringFrom(text, at), '>');
            if (at + close >= text.size)
                return false;
            at += close + 1;
            return true;
        }
        size_t start = at;
        while (prAsciiIsLetter(peek()))
            ++at;
        return at - start >= 3;
    }

    // [+-]hh[:mm[:ss]], in seconds, of at most `maxHours` hours.
    bool seconds(int32_t maxHours, int32_t* out) {
        int32_t sign = 1;
        if (peek() == '+' || peek() == '-')
            sign = text.data[at++] == '-' ? -1 : 1;
        int32_t parts[3] = {};
        for (uint32_t part = 0; part < 3; ++part) {
            if (part > 0) {
                if (peek() != ':')
                    break;
                ++at;
            }
            size_t start = at;
            int32_t value = 0;
            while (prAsciiIsDigit(peek()) && at - start < 3)
                value = value * 10 + (text.data[at++] - '0');
            if (at == start || (part > 0 && value > 59))
                return false;
            parts[part] = value;
        }
        if (parts[0] > maxHours)
            return false;
        *out = sign * (parts[0] * 3600 + parts[1] * 60 + parts[2]);
        return true;
    }

    uint32_t number(uint32_t max, bool* ok) {
        size_t start = at;
        uint32_t value = 0;
        while (prAsciiIsDigit(peek()) && value <= max)
            value = value * 10 + uint32_t(text.data[at++] - '0');
        *ok = *ok && at > start && value <= max;
        return value;
    }

    // A change: its day, and the time after a slash, 02:00 if it has none.
    bool change(TimeZoneTzifChange* out) {
        bool ok = true;
        *out = {.time = 2 * 3600};
        if (peek() == 'J') {
            ++at;
            out->kind = TimeZoneTzifDay_Julian;
            out->day = uint16_t(number(365, &ok));
            ok = ok && out->day >= 1;
        } else if (peek() == 'M') {
            ++at;
            out->kind = TimeZoneTzifDay_Weekday;
            out->month = uint8_t(number(12, &ok));
            ok = ok && out->month >= 1 && peek() == '.';
            ++at;
            out->week = uint8_t(number(5, &ok));
            ok = ok && out->week >= 1 && peek() == '.';
            ++at;
            out->weekday = uint8_t(number(6, &ok));
        } else {
            out->kind = TimeZoneTzifDay_Ordinal;
            out->day = uint16_t(number(365, &ok));
        }
        if (ok && peek() == '/') {
            ++at;
            ok = seconds(167, &out->time);
        }
        return ok;
    }
};

// Returns the days since 1970-01-01 of a change's day in `year`.
int64_t changeDays(const TimeZoneTzifChange& change, int64_t year) {
    int64_t first = prDateTimeToDays(PrDateTime{.year = year, .month = 1, .day = 1});
    if (change.kind == TimeZoneTzifDay_Ordinal)
        return first + change.day;
    if (change.kind == TimeZoneTzifDay_Julian) {
        bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
        return first + change.day - 1 + (leap && change.day >= 60 ? 1 : 0);
    }
    int64_t month = prDateTimeToDays(PrDateTime{.year = year, .month = change.month, .day = 1});
    int64_t next = prDateTimeToDays(PrDateTime{
        .year = year + change.month / 12,
        .month = uint8_t(change.month % 12 + 1),
        .day = 1,
    });
    int64_t day = month + (change.weekday - prDateTimeWeekdayFromDays(month) + 7) % 7 + (change.week - 1) * 7;
    while (day >= next)
        day -= 7;
    return day;
}

// Returns the offset of a rule at `time`: the offset of its latest change at or before it, of the changes of the year
// on its standard clock and of the years beside it. Of its two offsets, the greater is daylight time.
PrTimeZoneOffset ruleOffset(const TimeZoneTzifRule& rule, int64_t time) {
    if (!rule.changes)
        return PrTimeZoneOffset{.seconds = rule.standard, .daylight = false};
    int64_t year = prDateTimeFromDays(floorDivide(time + rule.standard, kSecondsPerDay)).year;
    int64_t latest = INT64_MIN;
    bool other = false;
    for (int64_t y = year - 1; y <= year + 1; ++y) {
        // The change to the other offset is read on the standard clock, and the change back on the other clock.
        int64_t start = changeDays(rule.start, y) * kSecondsPerDay + rule.start.time - rule.standard;
        int64_t end = changeDays(rule.end, y) * kSecondsPerDay + rule.end.time - rule.other;
        if (start <= time && start > latest) {
            latest = start;
            other = true;
        }
        if (end <= time && end > latest) {
            latest = end;
            other = false;
        }
    }
    int32_t seconds = other ? rule.other : rule.standard;
    int32_t counterpart = other ? rule.standard : rule.other;
    return PrTimeZoneOffset{.seconds = seconds, .daylight = seconds > counterpart};
}

} // namespace

bool timeZoneTzifReadRule(PrStringView text, TimeZoneTzifRule* out) {
    RuleReader r = {text, 0};
    int32_t standard = 0;
    *out = {};
    if (!r.name() || !r.seconds(24, &standard))
        return false;
    // The string's offsets are behind UTC, and the zone's ahead of it.
    out->standard = -standard;
    if (r.atEnd())
        return true;
    if (!r.name())
        return false;
    out->other = out->standard + 3600;
    if (r.peek() != ',' && !r.atEnd()) {
        int32_t other = 0;
        if (!r.seconds(24, &other))
            return false;
        out->other = -other;
    }
    out->changes = true;
    // Without changes, the other offset holds from the second Sunday of March to the first Sunday of November.
    out->start = {.kind = TimeZoneTzifDay_Weekday, .month = 3, .week = 2, .time = 2 * 3600};
    out->end = {.kind = TimeZoneTzifDay_Weekday, .month = 11, .week = 1, .time = 2 * 3600};
    if (r.atEnd())
        return true;
    if (r.peek() != ',')
        return false;
    ++r.at;
    if (!r.change(&out->start) || r.peek() != ',')
        return false;
    ++r.at;
    return r.change(&out->end) && r.atEnd();
}

bool timeZoneTzifRead(PrByteView bytes, TimeZoneTzif* out) {
    Reader r = {bytes, 0, false};
    Header header = {};
    if (!readHeader(&r, &header))
        return false;
    // A file of version 2 or later repeats its data with times of 64 bits after the first block, and ends with a TZ
    // string.
    size_t timeSize = 4;
    if (header.version >= '2') {
        r.take(blockSize(header, 4));
        if (!readHeader(&r, &header))
            return false;
        timeSize = 8;
    }
    if (r.failed || bytes.size - r.at < blockSize(header, timeSize))
        return false;
    TimeZoneTzif zone = {};
    for (uint32_t i = 0; i < header.timecnt; ++i)
        zone.times.push(timeSize == 8 ? r.read64() : int64_t(int32_t(r.read32())));
    RawArray<uint8_t> indices = {};
    for (uint32_t i = 0; i < header.timecnt; ++i)
        indices.push(r.readByte());
    struct Type {
        int32_t offset;
        bool dst;
    };
    RawArray<Type> types = {};
    for (uint32_t i = 0; i < header.typecnt; ++i) {
        int32_t offset = int32_t(r.read32());
        bool dst = r.readByte() != 0;
        r.readByte();
        types.push({offset, dst});
    }
    r.take(header.charcnt + header.leapcnt * (timeSize + 4) + header.isstdcnt + header.isutcnt);
    bool valid = !r.failed;
    for (uint32_t i = 0; valid && i < header.timecnt; ++i)
        valid = indices.data[i] < header.typecnt && (i == 0 || zone.times.data[i - 1] < zone.times.data[i]);
    // Each transition's offset, and whether it is daylight time: of its type and the nearest type beside it in the
    // transitions that the file marks otherwise, the one of the greater offset, or the file's mark where no type is
    // marked otherwise.
    for (uint32_t i = 0; valid && i < header.timecnt; ++i) {
        const Type& type = types.data[indices.data[i]];
        bool daylight = type.dst;
        for (uint32_t distance = 1; distance < header.timecnt; ++distance) {
            const Type* beside = nullptr;
            if (i >= distance && types.data[indices.data[i - distance]].dst != type.dst)
                beside = &types.data[indices.data[i - distance]];
            else if (i + distance < header.timecnt && types.data[indices.data[i + distance]].dst != type.dst)
                beside = &types.data[indices.data[i + distance]];
            if (beside != nullptr) {
                if (beside->offset != type.offset)
                    daylight = type.offset > beside->offset;
                break;
            }
        }
        zone.offsets.push({.seconds = type.offset, .daylight = daylight});
    }
    // Before the first transition, the first type holds.
    zone.initial = {.seconds = types.data[0].offset, .daylight = types.data[0].dst};
    if (valid && timeSize == 8) {
        const uint8_t* newline = r.take(1);
        size_t start = r.at;
        while (newline != nullptr && newline[0] == '\n' && r.at < bytes.size && bytes.data[r.at] != '\n')
            ++r.at;
        PrStringView footer = {reinterpret_cast<const char*>(bytes.data + start), r.at - start};
        zone.hasRule = newline != nullptr && newline[0] == '\n' && r.at < bytes.size && footer.size != 0 &&
            timeZoneTzifReadRule(footer, &zone.rule);
    }
    indices.reset();
    types.reset();
    if (!valid) {
        timeZoneTzifReset(&zone);
        return false;
    }
    *out = zone;
    return true;
}

void timeZoneTzifReset(TimeZoneTzif* zone) {
    zone->times.reset();
    zone->offsets.reset();
    *zone = {};
}

PrTimeZoneOffset timeZoneTzifOffset(const TimeZoneTzif& zone, int64_t time) {
    uint32_t count = zone.times.count;
    // The footer's rule holds past the last transition, and over all time in a file of none.
    if (zone.hasRule && (count == 0 || time >= zone.times.data[count - 1]))
        return ruleOffset(zone.rule, time);
    uint32_t at = partitionPoint(0, count, [&](uint32_t i) { return zone.times.data[i] <= time; });
    return at == 0 ? zone.initial : zone.offsets.data[at - 1];
}

} // namespace pr_impl
