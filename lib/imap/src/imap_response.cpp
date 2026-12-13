// Helpers for IMAP response values: sequence sets, dates and mailbox names (RFC 9051 section 9).

#include "pr/imap_response.h"

#include "pr/ascii.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/utf8.h"

namespace pr_impl {

namespace {

// The modified base64 alphabet, which uses `,` in place of `/` (RFC 3501 section 5.1.3).
constexpr char kModifiedBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+,";

int modifiedBase64Value(char c) {
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == ',')
        return 63;
    return -1;
}

void appendCodePoint(PrTextBuffer* out, uint32_t codePoint) {
    char bytes[kPrUtf8MaxBytes];
    prTextBufferAppend(out, PrStringView(bytes, prUtf8Encode(codePoint, bytes)));
}

// Decodes a shifted run of modified base64 into UTF-16BE code units in `out`. Returns false and appends nothing if a
// character is outside the alphabet.
bool decodeShifted(PrStringView run, PrTextBuffer* out) {
    RawArray<uint16_t> units = {};
    uint32_t bits = 0;
    uint32_t count = 0;
    uint32_t byteCount = 0;
    uint8_t high = 0;
    for (char c : run) {
        int value = modifiedBase64Value(c);
        if (value < 0) {
            units.reset();
            return false;
        }
        bits = bits << 6 | uint32_t(value);
        count += 6;
        if (count < 8)
            continue;
        count -= 8;
        uint8_t byte = uint8_t(bits >> count);
        if (++byteCount % 2 == 1)
            high = byte;
        else
            units.push(uint16_t(high << 8 | byte));
    }
    for (uint32_t i = 0; i < units.count; ++i) {
        uint32_t unit = units.data[i];
        bool lead = unit >= 0xd800 && unit < 0xdc00;
        bool trail = i + 1 < units.count && units.data[i + 1] >= 0xdc00 && units.data[i + 1] < 0xe000;
        if (lead && trail) {
            appendCodePoint(out, 0x10000 + ((unit - 0xd800) << 10) + (units.data[i + 1] - 0xdc00));
            ++i;
        } else if (unit >= 0xd800 && unit < 0xe000) {
            appendCodePoint(out, 0xfffd);
        } else {
            appendCodePoint(out, unit);
        }
    }
    units.reset();
    return true;
}

// Appends the UTF-16BE `units` to `out` as a shifted run: `&`, modified base64 without padding, and `-`.
void appendShifted(const RawArray<uint16_t>& units, PrTextBuffer* out) {
    prTextBufferAppendChar(out, '&');
    uint32_t bits = 0;
    uint32_t count = 0;
    for (uint16_t unit : units) {
        for (uint32_t shift = 8;; shift -= 8) {
            bits = bits << 8 | uint32_t(unit >> shift & 0xff);
            count += 8;
            while (count >= 6) {
                count -= 6;
                prTextBufferAppendChar(out, kModifiedBase64[bits >> count & 63]);
            }
            if (shift == 0)
                break;
        }
    }
    if (count != 0)
        prTextBufferAppendChar(out, kModifiedBase64[bits << (6 - count) & 63]);
    prTextBufferAppendChar(out, '-');
}

constexpr PrStringView kMonths[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// Reads a number or `*` at `*at` and advances past it. Returns false if there is neither.
bool readSetNumber(PrStringView text, size_t* at, uint32_t* out) {
    if (*at < text.size && text.data[*at] == '*') {
        ++*at;
        *out = UINT32_MAX;
        return true;
    }
    size_t start = *at;
    uint64_t value = 0;
    while (*at < text.size && prAsciiIsDigit(text.data[*at]) && *at - start < 10)
        value = value * 10 + uint64_t(text.data[(*at)++] - '0');
    if (*at == start || value > UINT32_MAX)
        return false;
    *out = uint32_t(value);
    return true;
}

// Reads `count` digits at `*at` into `*out` and advances past them.
bool readDigits(PrStringView text, size_t* at, uint32_t count, uint32_t* out) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < count; ++i, ++*at) {
        if (*at >= text.size || !prAsciiIsDigit(text.data[*at]))
            return false;
        value = value * 10 + uint32_t(text.data[*at] - '0');
    }
    *out = value;
    return true;
}

bool expect(PrStringView text, size_t* at, char c) {
    if (*at >= text.size || text.data[*at] != c)
        return false;
    ++*at;
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

bool prImapSetNext(PrStringView* rest, uint32_t* first, uint32_t* last) {
    PrStringView text = *rest;
    size_t at = 0;
    while (at < text.size && (text.data[at] == ',' || text.data[at] == ' '))
        ++at;
    uint32_t low = 0;
    if (!readSetNumber(text, &at, &low)) {
        *rest = prStringFrom(text, text.size);
        return false;
    }
    uint32_t high = low;
    if (at < text.size && text.data[at] == ':') {
        ++at;
        if (!readSetNumber(text, &at, &high)) {
            *rest = prStringFrom(text, text.size);
            return false;
        }
    }
    *first = low < high ? low : high;
    *last = low < high ? high : low;
    *rest = prStringFrom(text, at);
    return true;
}

bool prImapDateTimeParse(PrStringView text, PrDateTime* out) {
    // date-time = DQUOTE date-day-fixed "-" date-month "-" date-year SP time SP zone DQUOTE, without the quotes.
    size_t at = 0;
    uint32_t day = 0;
    if (at < text.size && text.data[at] == ' ')
        ++at;
    size_t dayStart = at;
    while (at < text.size && prAsciiIsDigit(text.data[at]) && at - dayStart < 2)
        day = day * 10 + uint32_t(text.data[at++] - '0');
    if (at == dayStart || !expect(text, &at, '-') || at + 3 > text.size)
        return false;
    PrStringView monthName = prStringSlice(text, at, 3);
    uint32_t month = 0;
    for (uint32_t i = 0; i < 12 && month == 0; ++i)
        month = prAsciiEqualsFold(kMonths[i], monthName) ? i + 1 : 0;
    at += 3;
    uint32_t year = 0;
    uint32_t hour = 0;
    uint32_t minute = 0;
    uint32_t second = 0;
    uint32_t zone = 0;
    if (month == 0 || !expect(text, &at, '-') || !readDigits(text, &at, 4, &year) || !expect(text, &at, ' ') ||
            !readDigits(text, &at, 2, &hour) || !expect(text, &at, ':') || !readDigits(text, &at, 2, &minute) ||
            !expect(text, &at, ':') || !readDigits(text, &at, 2, &second) || !expect(text, &at, ' ') || at >= text.size)
        return false;
    char sign = text.data[at++];
    if ((sign != '+' && sign != '-') || !readDigits(text, &at, 4, &zone) || at != text.size)
        return false;
    if (day == 0 || day > prDateTimeDaysInMonth(year, month) || hour > 23 || minute > 59 || second > 60 || zone % 100 > 59)
        return false;
    PrDateTime dateTime = {
        .year = year,
        .month = uint8_t(month),
        .day = uint8_t(day),
        .hour = uint8_t(hour),
        .minute = uint8_t(minute),
        .second = uint8_t(second),
        .weekday = 0,
        .nanosecond = 0,
        .offset = int32_t(zone / 100 * 3600 + zone % 100 * 60) * (sign == '-' ? -1 : 1),
    };
    dateTime.weekday = prDateTimeWeekdayFromDays(prDateTimeToDays(dateTime));
    *out = dateTime;
    return true;
}

void prImapMailboxNameDecode(PrStringView name, PrTextBuffer* out) {
    for (size_t at = 0; at < name.size;) {
        char c = name.data[at];
        if (c != '&') {
            prTextBufferAppendChar(out, c);
            ++at;
            continue;
        }
        // Without a '-' after it, no '&' that follows has one either, so the rest is as it is.
        size_t end = at + 1 + prStringFindByte(prStringFrom(name, at + 1), '-');
        if (end >= name.size) {
            prTextBufferAppend(out, prStringFrom(name, at));
            break;
        }
        // "&-" encodes a literal ampersand.
        PrStringView run = prStringSlice(name, at + 1, end - at - 1);
        if (run.isEmpty())
            prTextBufferAppendChar(out, '&');
        else if (!decodeShifted(run, out))
            prTextBufferAppend(out, prStringSlice(name, at, end - at + 1));
        at = end + 1;
    }
}

void prImapMailboxNameEncode(PrStringView name, PrTextBuffer* out) {
    RawArray<uint16_t> units = {};
    for (size_t at = 0; at < name.size;) {
        uint32_t codePoint = 0;
        at += prUtf8Decode(name, at, &codePoint);
        bool printable = codePoint >= 0x20 && codePoint < 0x7f;
        if (!printable) {
            if (codePoint >= 0x10000) {
                units.push(uint16_t(0xd800 + ((codePoint - 0x10000) >> 10)));
                units.push(uint16_t(0xdc00 + ((codePoint - 0x10000) & 0x3ff)));
            } else {
                units.push(uint16_t(codePoint));
            }
            continue;
        }
        if (units.count != 0) {
            appendShifted(units, out);
            units.clear();
        }
        if (codePoint == '&')
            prTextBufferAppend(out, "&-");
        else
            prTextBufferAppendChar(out, char(codePoint));
    }
    if (units.count != 0)
        appendShifted(units, out);
    units.reset();
}
