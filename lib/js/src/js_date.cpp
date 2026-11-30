// Date. A time value is milliseconds from the epoch, as a double, which the language's abstract operations take apart
// and put together: MakeDay (ecma262/#sec-makeday), MakeTime (ecma262/#sec-maketime), MakeDate (ecma262/#sec-makedate)
// and TimeClip (ecma262/#sec-timeclip). The days of the calendar are pr/date_time.h's, and the local time zone is the
// heap's (prJsHeapLocalTimeZone), whose offsets pr/time_zone.h gives, so that Date and Intl agree on every platform.
// Date.parse (ecma262/#sec-date.parse) reads RFC 5322's and HTTP's dates with them too.
//
// ecma262 - https://tc39.es/ecma262/#sec-date-objects

#include "js/src/js_date.h"

#include "pr/date_time.h"
#include "pr/float.h"
#include "pr/integer.h"
#include "pr/raw_string.h"
#include "pr/time_zone.h"

#include "js/src/js_interp.h"
#include "js/src/js_object.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

constexpr double kMsPerDay = 86400000.0;
constexpr double kMaxTime = 8.64e15;

constexpr const char* kWeekdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
constexpr const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// The fields of a time: year, month from 0, date from 1, hours, minutes, seconds and milliseconds.
enum {
    Field_Year,
    Field_Month,
    Field_Date,
    Field_Hours,
    Field_Minutes,
    Field_Seconds,
    Field_Milliseconds,
    Field_Count,
};
typedef uint8_t Field;

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

bool resultNumber(JsCallInfo* call, double value) {
    return result(call, jsNumber(value));
}

double floorDivide(double a, double b) {
    return prF64Floor(a / b);
}

// The whole seconds of a finite time in milliseconds, rounded down, held within what a zone's offsets reach: a time
// value is at most 8.64e15 milliseconds, and the local times that name one are within a day of that.
int64_t secondsOf(double t) {
    constexpr double kLimit = 1e13;
    double seconds = prF64Floor(t / 1000.0);
    return int64_t(seconds < -kLimit ? -kLimit : seconds > kLimit ? kLimit : seconds);
}

PrTimeZone localZoneOf(const JsHeap* heap) {
    return heap->localZone;
}

// The offset in milliseconds of the local time zone from UTC at the instant `t`.
double offsetAt(PrTimeZone zone, double t) {
    if (!prF64IsFinite(t))
        return 0;
    return 1000.0 * prTimeZoneOffsetSeconds(zone, secondsOf(t));
}

// LocalTime (ecma262/#sec-localtime): the local time at the instant `t`.
double localTime(PrTimeZone zone, double t) {
    return t + offsetAt(zone, t);
}

// UTC (ecma262/#sec-utc-t): the instant that the local time `t` names: the earlier of the two in an overlap, and in a
// gap, which no instant names, the one at the offset from before the transition, which holds a day before it, as no
// zone changes its offset twice within two days.
double utc(PrTimeZone zone, double t) {
    if (!prF64IsFinite(t))
        return kPrF64Nan;
    int32_t offsets[2];
    int64_t seconds = secondsOf(t);
    if (prTimeZoneLocalOffsets(zone, seconds, offsets) > 0)
        return t - 1000.0 * offsets[0];
    return t - 1000.0 * prTimeZoneOffsetSeconds(zone, seconds - 86400);
}

// TimeClip (ecma262/#sec-timeclip): a time value, or NaN outside the range of one.
double timeClip(double t) {
    if (!prF64IsFinite(t) || prF64Abs(t) > kMaxTime)
        return kPrF64Nan;
    return jsToIntegerOrInfinity(t);
}

// MakeDay (ecma262/#sec-makeday): the day of `date` in `month` of `year`, where a month past 11 or before 0 moves the
// year.
double makeDay(double year, double month, double date) {
    if (!prF64IsFinite(year) || !prF64IsFinite(month) || !prF64IsFinite(date))
        return kPrF64Nan;
    double y = jsToIntegerOrInfinity(year);
    double m = jsToIntegerOrInfinity(month);
    double dt = jsToIntegerOrInfinity(date);
    double ym = y + floorDivide(m, 12);
    // Past a million years no day is a time value, whatever the date adds.
    if (prF64Abs(ym) > 1e6)
        return kPrF64Nan;
    double mn = m - prF64Floor(m / 12) * 12;
    PrDateTime first = {.year = int64_t(ym), .month = uint8_t(mn + 1), .day = 1};
    return double(prDateTimeToDays(first)) + dt - 1;
}

// MakeTime (ecma262/#sec-maketime): the milliseconds of a time of day, which may run past a day.
double makeTime(double hour, double minute, double second, double millisecond) {
    if (!prF64IsFinite(hour) || !prF64IsFinite(minute) || !prF64IsFinite(second) || !prF64IsFinite(millisecond))
        return kPrF64Nan;
    return jsToIntegerOrInfinity(hour) * 3600000.0 + jsToIntegerOrInfinity(minute) * 60000.0 +
        jsToIntegerOrInfinity(second) * 1000.0 + jsToIntegerOrInfinity(millisecond);
}

// MakeDate (ecma262/#sec-makedate): the time value of a day and a time in it.
double makeDate(double day, double time) {
    if (!prF64IsFinite(day) || !prF64IsFinite(time))
        return kPrF64Nan;
    double t = day * kMsPerDay + time;
    return prF64IsFinite(t) ? t : kPrF64Nan;
}

// Takes a finite time apart into its fields, and returns its weekday.
PrDateTimeWeekday fieldsOf(double t, double out[Field_Count]) {
    double day = floorDivide(t, kMsPerDay);
    double within = t - day * kMsPerDay;
    PrDateTime date = prDateTimeFromDays(int64_t(day));
    out[Field_Year] = double(date.year);
    out[Field_Month] = date.month - 1;
    out[Field_Date] = date.day;
    out[Field_Hours] = prF64Floor(within / 3600000.0);
    out[Field_Minutes] = prF64Fmod(prF64Floor(within / 60000.0), 60);
    out[Field_Seconds] = prF64Fmod(prF64Floor(within / 1000.0), 60);
    out[Field_Milliseconds] = prF64Fmod(within, 1000);
    return date.weekday;
}

double timeFromFields(const double fields[Field_Count]) {
    return makeDate(makeDay(fields[Field_Year], fields[Field_Month], fields[Field_Date]),
        makeTime(fields[Field_Hours], fields[Field_Minutes], fields[Field_Seconds], fields[Field_Milliseconds]));
}

// The time value of a Date receiver, which RequireInternalSlot (ecma262/#sec-requireinternalslot) asks for its
// [[DateValue]].
bool thisTime(JsCallInfo* call, JsObject** date, double* out) {
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr || object->objectClass != JsObjectClass_Date)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a Date");
    *date = object;
    *out = jsNumberOf(jsAs<JsInternalObject>(object)->primitive);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Text

void appendPadded(PrRawString* out, double value, uint32_t digits) {
    char text[24];
    size_t size = prU64FormatDecimal(uint64_t(prF64Abs(value)), text);
    for (size_t i = size; i < digits; ++i)
        prRawStringAppend(out, "0");
    prRawStringAppend(out, {text, size});
}

// A year as the strings of dates write it: a sign before a negative year, and at least four digits.
void appendYear(PrRawString* out, double year) {
    if (year < 0)
        prRawStringAppend(out, "-");
    appendPadded(out, year, 4);
}

void appendTime(PrRawString* out, const double fields[Field_Count]) {
    appendPadded(out, fields[Field_Hours], 2);
    prRawStringAppend(out, ":");
    appendPadded(out, fields[Field_Minutes], 2);
    prRawStringAppend(out, ":");
    appendPadded(out, fields[Field_Seconds], 2);
}

// The offset of a local time as "GMT+HHMM".
void appendZone(PrRawString* out, double offset) {
    prRawStringAppend(out, offset < 0 ? " GMT-" : " GMT+");
    double minutes = prF64Abs(offset) / 60000.0;
    appendPadded(out, prF64Floor(minutes / 60), 2);
    appendPadded(out, prF64Fmod(minutes, 60), 2);
}

// The strings of a date, by the magic: toString, toDateString, toTimeString, toUTCString and toISOString. A local one
// is DateString (ecma262/#sec-datestring), TimeString (ecma262/#sec-timestring) and TimeZoneString
// (ecma262/#sec-timezoneestring) as ToDateString (ecma262/#sec-todatestring) puts them together.
enum {
    DateText_Full,
    DateText_Date,
    DateText_Time,
    DateText_Utc,
    DateText_Iso,
};
typedef uint8_t DateText;

JsString* dateText(JsHeap* heap, double t, DateText kind) {
    if (t != t)
        return jsStringFromText(heap, "Invalid Date");
    double local = kind == DateText_Utc || kind == DateText_Iso ? t : localTime(localZoneOf(heap), t);
    double fields[Field_Count];
    PrDateTimeWeekday weekday = fieldsOf(local, fields);
    PrRawString out = prRawStringEmpty();
    switch (kind) {
        case DateText_Iso: {
            double year = fields[Field_Year];
            if (year >= 0 && year <= 9999) {
                appendPadded(&out, year, 4);
            } else {
                prRawStringAppend(&out, year < 0 ? "-" : "+");
                appendPadded(&out, year, 6);
            }
            prRawStringAppend(&out, "-");
            appendPadded(&out, fields[Field_Month] + 1, 2);
            prRawStringAppend(&out, "-");
            appendPadded(&out, fields[Field_Date], 2);
            prRawStringAppend(&out, "T");
            appendTime(&out, fields);
            prRawStringAppend(&out, ".");
            appendPadded(&out, fields[Field_Milliseconds], 3);
            prRawStringAppend(&out, "Z");
            break;
        }
        case DateText_Utc:
            prRawStringAppend(&out, kWeekdays[weekday]);
            prRawStringAppend(&out, ", ");
            appendPadded(&out, fields[Field_Date], 2);
            prRawStringAppend(&out, " ");
            prRawStringAppend(&out, kMonths[uint32_t(fields[Field_Month])]);
            prRawStringAppend(&out, " ");
            appendYear(&out, fields[Field_Year]);
            prRawStringAppend(&out, " ");
            appendTime(&out, fields);
            prRawStringAppend(&out, " GMT");
            break;
        default:
            if (kind != DateText_Time) {
                prRawStringAppend(&out, kWeekdays[weekday]);
                prRawStringAppend(&out, " ");
                prRawStringAppend(&out, kMonths[uint32_t(fields[Field_Month])]);
                prRawStringAppend(&out, " ");
                appendPadded(&out, fields[Field_Date], 2);
                prRawStringAppend(&out, " ");
                appendYear(&out, fields[Field_Year]);
            }
            if (kind == DateText_Full)
                prRawStringAppend(&out, " ");
            if (kind != DateText_Date) {
                appendTime(&out, fields);
                appendZone(&out, local - t);
            }
            break;
    }
    JsString* string = jsStringFromText(heap, prRawStringView(&out));
    prRawStringReset(&out);
    return string;
}

// Reads `count` decimal digits at `*at`.
bool digits(PrStringView text, size_t* at, uint32_t count, double* out) {
    if (*at + count > text.size)
        return false;
    double value = 0;
    for (uint32_t i = 0; i < count; ++i) {
        char c = text.data[*at + i];
        if (c < '0' || c > '9')
            return false;
        value = value * 10 + (c - '0');
    }
    *at += count;
    *out = value;
    return true;
}

// Reads the Date Time String Format (ecma262/#sec-date-time-string-format), a profile of ISO 8601: a date, alone in
// UTC, or with a time, in UTC with Z or at an offset, and otherwise in local time.
bool parseIso(PrTimeZone zone, PrStringView text, double* out) {
    size_t at = 0;
    double year = 0;
    double month = 1;
    double day = 1;
    if (at < text.size && (text.data[at] == '+' || text.data[at] == '-')) {
        bool negative = text.data[at] == '-';
        ++at;
        if (!digits(text, &at, 6, &year))
            return false;
        if (negative && year == 0)
            return false;
        if (negative)
            year = -year;
    } else if (!digits(text, &at, 4, &year)) {
        return false;
    }
    if (at < text.size && text.data[at] == '-') {
        ++at;
        if (!digits(text, &at, 2, &month))
            return false;
        if (at < text.size && text.data[at] == '-') {
            ++at;
            if (!digits(text, &at, 2, &day))
                return false;
        }
    }
    if (month < 1 || month > 12 || day < 1 || day > prDateTimeDaysInMonth(int64_t(year), uint32_t(month)))
        return false;
    double hour = 0;
    double minute = 0;
    double second = 0;
    double millisecond = 0;
    bool hasTime = at < text.size && text.data[at] == 'T';
    bool local = hasTime;
    if (hasTime) {
        ++at;
        if (!digits(text, &at, 2, &hour) || at >= text.size || text.data[at++] != ':' || !digits(text, &at, 2, &minute))
            return false;
        if (at < text.size && text.data[at] == ':') {
            ++at;
            if (!digits(text, &at, 2, &second))
                return false;
            if (at < text.size && text.data[at] == '.') {
                ++at;
                size_t start = at;
                double scale = 100;
                while (at < text.size && text.data[at] >= '0' && text.data[at] <= '9') {
                    millisecond += (text.data[at] - '0') * scale;
                    scale /= 10;
                    ++at;
                }
                if (at == start)
                    return false;
                millisecond = prF64Floor(millisecond);
            }
        }
        if (hour > 24 || minute > 59 || second > 59 || (hour == 24 && (minute != 0 || second != 0 || millisecond != 0)))
            return false;
    }
    double offset = 0;
    if (hasTime && at < text.size && text.data[at] == 'Z') {
        ++at;
        local = false;
    } else if (hasTime && at < text.size && (text.data[at] == '+' || text.data[at] == '-')) {
        double sign = text.data[at] == '-' ? -1 : 1;
        ++at;
        double hours = 0;
        double minutes = 0;
        if (!digits(text, &at, 2, &hours) || at >= text.size || text.data[at++] != ':' ||
                !digits(text, &at, 2, &minutes) || hours > 23 || minutes > 59)
            return false;
        offset = sign * (hours * 3600000.0 + minutes * 60000.0);
        local = false;
    }
    if (at != text.size)
        return false;
    double t = makeDate(makeDay(year, month - 1, day), makeTime(hour, minute, second, millisecond));
    *out = local ? utc(zone, t) : t - offset;
    return true;
}

// Reads the strings that toString writes, as "Tue Jan 02 2024 03:04:05 GMT+0100 (zone)", and their date alone, and
// those that toUTCString writes, as "Tue, 02 Jan 2024 03:04:05 GMT", whose years may be negative as theirs are.
bool parseDateString(PrTimeZone zone, PrStringView text, double* out) {
    size_t at = 0;
    auto skipSpaces = [&] {
        while (at < text.size && text.data[at] == ' ')
            ++at;
    };
    auto word = [&](PrStringView* w) {
        size_t start = at;
        while (at < text.size && text.data[at] != ' ')
            ++at;
        *w = {text.data + start, at - start};
        skipSpaces();
    };
    auto monthOf = [](PrStringView name) {
        double month = -1;
        for (uint32_t i = 0; i < 12; ++i) {
            if (name == PrStringView(kMonths[i]))
                month = i;
        }
        return month;
    };
    PrStringView token = {};
    word(&token);
    // toUTCString's weekday ends in a comma, and its day comes before its month.
    bool dayFirst = token.size != 0 && token.data[token.size - 1] == ',';
    if (dayFirst)
        --token.size;
    bool weekday = false;
    for (const char* name : kWeekdays)
        weekday = weekday || token == PrStringView(name);
    if (dayFirst && !weekday)
        return false;
    double day = 0;
    double month = -1;
    if (dayFirst) {
        if (!digits(text, &at, 2, &day))
            return false;
        skipSpaces();
        word(&token);
        month = monthOf(token);
    } else {
        if (weekday)
            word(&token);
        month = monthOf(token);
        if (month < 0 || !digits(text, &at, 2, &day))
            return false;
        skipSpaces();
    }
    if (month < 0 || day < 1 || day > 31)
        return false;
    double year = 0;
    bool negative = at < text.size && text.data[at] == '-';
    if (negative)
        ++at;
    size_t yearStart = at;
    while (at < text.size && text.data[at] >= '0' && text.data[at] <= '9')
        year = year * 10 + (text.data[at++] - '0');
    if (at - yearStart < 4)
        return false;
    if (negative)
        year = -year;
    skipSpaces();
    double fields[Field_Count] = {year, month, day, 0, 0, 0, 0};
    bool local = true;
    double offset = 0;
    if (at < text.size) {
        if (!digits(text, &at, 2, &fields[Field_Hours]) || at >= text.size || text.data[at++] != ':' ||
                !digits(text, &at, 2, &fields[Field_Minutes]) || at >= text.size || text.data[at++] != ':' ||
                !digits(text, &at, 2, &fields[Field_Seconds]))
            return false;
        skipSpaces();
        // GMT alone is toUTCString's, and with an offset toString's.
        if (text.size - at >= 3 && PrStringView{text.data + at, 3} == "GMT") {
            at += 3;
            local = false;
            if (at < text.size && (text.data[at] == '+' || text.data[at] == '-')) {
                double sign = text.data[at++] == '-' ? -1 : 1;
                double hours = 0;
                double minutes = 0;
                if (!digits(text, &at, 2, &hours) || !digits(text, &at, 2, &minutes))
                    return false;
                offset = sign * (hours * 3600000.0 + minutes * 60000.0);
            }
            skipSpaces();
        }
        // The zone's name, in parentheses, says nothing that the offset does not.
        if (at < text.size && text.data[at] == '(') {
            while (at < text.size && text.data[at] != ')')
                ++at;
            if (at >= text.size)
                return false;
            ++at;
        }
        skipSpaces();
        if (at != text.size)
            return false;
    }
    double t = timeFromFields(fields);
    *out = local ? utc(zone, t) : t - offset;
    return true;
}

// A North American zone's abbreviation, as RFC 5322's obsolete zones name them, and its hours from UTC.
struct NamedZone {
    const char* name;
    int32_t hours;
};

constexpr NamedZone kNorthAmericanZones[] = {
    {"est", -5}, {"edt", -4}, {"cst", -6}, {"cdt", -5}, {"mst", -7}, {"mdt", -6}, {"pst", -8}, {"pdt", -7},
};

// The hours from UTC of a North American zone's abbreviation, or 0 for a word that is none.
int32_t northAmericanZone(PrStringView word) {
    for (const NamedZone& zone : kNorthAmericanZones) {
        if (prAsciiEqualsFold(word, zone.name))
            return zone.hours;
    }
    return 0;
}

// Reads the other dates that pages write and depend on reading (ecma262/#sec-date.parse leaves them to the
// implementation): words, numbers and signs, apart from white space, commas and parenthesized comments. A month's name,
// its first three letters, names the month, and a weekday's name and words before the first number are ignored; AM and
// PM move the hours; UT, UTC, GMT and Z are UTC, and EST, EDT, CST, CDT, MST, MDT, PST and PDT the North American
// zones, which a sign and hours and minutes, as +0100 or +01:00, offset instead, and AM or PM without a time is no
// date. A date that is the text alone, of a year, month and day of four, two and two digits joined by hyphens, is UTC,
// as the Date Time String Format's date that it resembles is, whatever its day. Numbers joined by colons are the time,
// hours and minutes, seconds, and milliseconds after a period. The date's numbers are a year, month and day where the
// first is a year, of more than two digits or past 31, and otherwise month, day and year, or with a named month, day
// and year. A year of two digits is 1950 to 2049. A date without a zone is local.
bool parseLegacy(PrTimeZone zone, PrStringView text, double* out) {
    double numbers[3] = {};
    uint32_t numberDigits[3] = {};
    uint32_t numberCount = 0;
    double month = -1;
    double time[4] = {};
    uint32_t timeCount = 0;
    int32_t meridiem = 0;           // -1 for AM, 1 for PM
    bool utcZone = false;
    bool hasOffset = false;
    double offset = 0;
    bool seenNumber = false;
    size_t at = 0;
    auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
    auto isLetter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    auto readNumber = [&](uint32_t* count) {
        double value = 0;
        size_t start = at;
        while (at < text.size && isDigit(text.data[at]) && at - start < 12)
            value = value * 10 + (text.data[at++] - '0');
        *count = uint32_t(at - start);
        return value;
    };
    while (at < text.size) {
        char c = text.data[at];
        if (c == ' ' || c == ',' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f') {
            ++at;
        } else if (c == '(') {
            uint32_t depth = 0;
            do {
                depth += text.data[at] == '(' ? 1 : 0;
                depth -= text.data[at] == ')' ? 1 : 0;
                ++at;
            } while (at < text.size && depth != 0);
            if (depth != 0)
                return false;
        } else if (isDigit(c)) {
            uint32_t count = 0;
            double value = readNumber(&count);
            seenNumber = true;
            if (at < text.size && text.data[at] == ':') {
                // A time: hours, minutes and seconds joined by colons, and milliseconds after a period.
                if (timeCount != 0)
                    return false;
                time[timeCount++] = value;
                while (at < text.size && text.data[at] == ':' && timeCount < 3) {
                    ++at;
                    if (at >= text.size || !isDigit(text.data[at]))
                        return false;
                    time[timeCount++] = readNumber(&count);
                }
                if (timeCount == 3 && at < text.size && text.data[at] == '.') {
                    ++at;
                    size_t start = at;
                    double fraction = readNumber(&count);
                    if (at == start)
                        return false;
                    time[timeCount++] = prF64Floor(fraction * 1000 / prF64Pow(10, double(at - start)));
                }
            } else if (hasOffset && timeCount != 0 && numberCount >= 3) {
                return false;
            } else {
                if (numberCount == 3)
                    return false;
                numberDigits[numberCount] = count;
                numbers[numberCount++] = value;
                // A date's numbers are joined by slashes, hyphens or periods, as by spaces.
                if (at < text.size && (text.data[at] == '/' || text.data[at] == '.' ||
                        (text.data[at] == '-' && numberCount < 3)))
                    ++at;
            }
        } else if ((c == '+' || c == '-') && (utcZone || timeCount != 0) && at + 1 < text.size && isDigit(text.data[at + 1])) {
            // An offset from UTC: hours and minutes, as hhmm, hh:mm or hh.
            ++at;
            uint32_t count = 0;
            double value = readNumber(&count);
            double hours = value;
            double minutes = 0;
            if (at < text.size && text.data[at] == ':') {
                ++at;
                minutes = readNumber(&count);
            } else if (count > 2) {
                hours = prF64Floor(value / 100);
                minutes = value - hours * 100;
            }
            if (hours > 23 || minutes > 59)
                return false;
            hasOffset = true;
            utcZone = true;
            offset = (c == '-' ? -1 : 1) * (hours * 3600000.0 + minutes * 60000.0);
        } else if (c == '-' && month >= 0 && at > 0 && isLetter(text.data[at - 1]) && at + 1 < text.size &&
                isDigit(text.data[at + 1])) {
            // A named month joined to the year by a hyphen, as 02-Jan-2020.
            ++at;
        } else if (isLetter(c)) {
            size_t start = at;
            while (at < text.size && isLetter(text.data[at]))
                ++at;
            PrStringView word = {text.data + start, at - start};
            bool known = false;
            if (word.size >= 3) {
                PrStringView prefix = {word.data, 3};
                for (uint32_t i = 0; i < 12 && !known; ++i) {
                    if (prAsciiEqualsFold(prefix, PrStringView(kMonths[i]))) {
                        month = i;
                        known = true;
                    }
                }
                // A weekday names nothing, before the date, as other words there do.
                for (const char* weekday : kWeekdays)
                    known = known || (!seenNumber && prAsciiEqualsFold(prefix, PrStringView(weekday)));
                // An abbreviated month may end in a period.
                if (known && at < text.size && text.data[at] == '.')
                    ++at;
            }
            int32_t zoneHours = northAmericanZone(word);
            if (prAsciiEqualsFold(word, "am") || prAsciiEqualsFold(word, "pm")) {
                meridiem = (word.data[0] | 0x20) == 'a' ? -1 : 1;
                known = true;
            } else if (prAsciiEqualsFold(word, "ut") || prAsciiEqualsFold(word, "utc") ||
                    prAsciiEqualsFold(word, "gmt") || prAsciiEqualsFold(word, "z")) {
                utcZone = true;
                known = true;
            } else if (zoneHours != 0) {
                utcZone = true;
                offset = zoneHours * 3600000.0;
                known = true;
            } else if (prAsciiEqualsFold(word, "t") && numberCount == 3) {
                known = true;
            }
            // A word that names nothing is ignored before the first number, and is no date after it.
            if (!known && seenNumber)
                return false;
        } else {
            return false;
        }
    }
    // The date: a named month takes the day and the year, and otherwise the numbers are year, month and day where the
    // first is a year, or month, day and year.
    bool named = month >= 0;
    if (numberCount != (named ? 2u : 3u))
        return false;
    bool yearFirst = numberDigits[0] > 2 || numbers[0] > 31;
    uint32_t yearAt = yearFirst ? 0 : numberCount - 1;
    double year = numbers[yearAt];
    double day = named ? numbers[yearFirst ? 1 : 0] : numbers[yearFirst ? 2 : 1];
    if (!named)
        month = numbers[yearFirst ? 1 : 0] - 1;
    if (numberDigits[yearAt] <= 2)
        year += year < 50 ? 2000 : 1900;
    if (month < 0 || month > 11 || day < 1 || day > 31)
        return false;
    // The time: hours on a 12-hour clock with AM or PM, where 0 is 12, and otherwise 24 only for the day's end.
    if (meridiem != 0 && timeCount == 0)
        return false;
    double hours = time[0];
    if (meridiem != 0) {
        if (hours > 12)
            return false;
        hours = hours == 12 ? 0 : hours;
        hours += meridiem > 0 ? 12 : 0;
    }
    if (hours > 24 || time[1] > 59 || time[2] > 59 || (hours == 24 && (time[1] != 0 || time[2] != 0 || time[3] != 0)))
        return false;
    double fields[Field_Count] = {year, month, day, hours, time[1], time[2], time[3]};
    double local = timeFromFields(fields);
    bool isoDate = text.size == 10 && text.data[4] == '-' && text.data[7] == '-';
    for (size_t i = 0; i < text.size && isoDate; ++i)
        isoDate = i == 4 || i == 7 || isDigit(text.data[i]);
    *out = utcZone ? local - offset : isoDate ? local : utc(zone, local);
    return true;
}

// Date.parse's (ecma262/#sec-date.parse) reading: the Date Time String Format, the strings that toString and
// toUTCString write, RFC 5322's dates, and the other dates that browsers read. Anything else is NaN.
double parseDate(PrTimeZone zone, const JsString* string) {
    PrStringView text = jsStringView(string);
    PrStringView view = text;
    double t = kPrF64Nan;
    PrDateTime date = {};
    if (parseIso(zone, view, &t) || parseDateString(zone, view, &t)) {
    } else if (prDateTimeParse(view, PrDateTimeFormat_Rfc5322, &date)) {
        double day = double(prDateTimeToDays(date));
        t = makeDate(day, makeTime(date.hour, date.minute, date.second, 0)) - 1000.0 * date.offset;
    } else if (!parseLegacy(zone, view, &t)) {
        t = kPrF64Nan;
    }
    return timeClip(t);
}

// ---------------------------------------------------------------------------------------------------------------------
// Date and its functions

// The time of the fields that Date(...) and Date.UTC(...) take, the month and those after it 0 or 1 if they are left
// out, and a year 0 through 99 is 1900 through 1999.
bool timeOfArguments(JsCallInfo* call, double* out) {
    double fields[Field_Count] = {0, 0, 1, 0, 0, 0, 0};
    for (uint32_t i = 0; i < call->argc && i < Field_Count; ++i) {
        if (!jsToNumber(call->realm, call->args[i], &fields[i]))
            return false;
    }
    if (call->argc == 0)
        fields[Field_Year] = kPrF64Nan;
    double year = fields[Field_Year];
    if (year == year) {
        double integer = jsToIntegerOrInfinity(year);
        if (integer >= 0 && integer <= 99)
            fields[Field_Year] = 1900 + integer;
    }
    *out = timeFromFields(fields);
    return true;
}

// Date (ecma262/#sec-date).
bool dateConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    if (!call->construct)
        return result(call, jsCellValue(dateText(heap, jsDateNow(realm), DateText_Full)));
    double t = 0;
    if (call->argc == 0) {
        t = jsDateNow(realm);
    } else if (call->argc == 1) {
        JsObject* object = jsObjectOf(call->args[0]);
        if (object != nullptr && object->objectClass == JsObjectClass_Date) {
            t = jsNumberOf(jsAs<JsInternalObject>(object)->primitive);
        } else {
            PrJsValue primitive = kJsUndefined;
            if (!jsToPrimitive(realm, call->args[0], PrJsPreferredType_Default, &primitive))
                return false;
            if (const JsString* string = jsStringOf(primitive))
                t = parseDate(localZoneOf(heap), string);
            else if (!jsToNumber(realm, primitive, &t))
                return false;
            t = timeClip(t);
        }
    } else {
        if (!timeOfArguments(call, &t))
            return false;
        t = timeClip(utc(localZoneOf(heap), t));
    }
    JsObject* proto = nullptr;
    if (!jsPrototypeFromConstructor(realm, call->newTarget, [](const JsRealm* r) { return r->datePrototype; }, &proto))
        return false;
    JsInternalObject* date = jsObjectCreateAs<JsInternalObject>(heap, proto, JsObjectClass_Date);
    date->primitive = jsNumber(t);
    return result(call, jsCellValue(date));
}

// Date.now (ecma262/#sec-date.now).
bool dateNow(JsCallInfo* call) {
    return resultNumber(call, jsDateNow(call->realm));
}

// Date.parse (ecma262/#sec-date.parse).
bool dateParse(JsCallInfo* call) {
    JsString* string = nullptr;
    return jsToString(call->realm, jsArg(call, 0), &string) && resultNumber(call, parseDate(localZoneOf(call->heap), string));
}

// Date.UTC (ecma262/#sec-date.utc).
bool dateUtc(JsCallInfo* call) {
    double t = 0;
    return timeOfArguments(call, &t) && resultNumber(call, timeClip(t));
}

// ---------------------------------------------------------------------------------------------------------------------
// Date.prototype (ecma262/#sec-date.prototype)

// The getters of the fields, from getFullYear (ecma262/#sec-date.prototype.getfullyear) to getUTCMilliseconds
// (ecma262/#sec-date.prototype.getutcmilliseconds), by the magic: the field, with kGetUtc in UTC, or kGetDay for the
// weekday.
constexpr uint32_t kGetDay = Field_Count;
constexpr uint32_t kGetUtc = 1 << 4;

bool dateGet(JsCallInfo* call) {
    JsObject* date = nullptr;
    double t = 0;
    if (!thisTime(call, &date, &t))
        return false;
    if (t != t)
        return resultNumber(call, kPrF64Nan);
    uint32_t magic = call->callee->magic;
    double fields[Field_Count];
    PrDateTimeWeekday weekday = fieldsOf((magic & kGetUtc) != 0 ? t : localTime(localZoneOf(call->heap), t), fields);
    uint32_t field = magic & ~uint32_t(kGetUtc);
    return resultNumber(call, field == kGetDay ? double(weekday) : fields[field]);
}

// Date.prototype.getTime (ecma262/#sec-date.prototype.gettime) and Date.prototype.valueOf
// (ecma262/#sec-date.prototype.valueof).
bool dateGetTime(JsCallInfo* call) {
    JsObject* date = nullptr;
    double t = 0;
    return thisTime(call, &date, &t) && resultNumber(call, t);
}

// Date.prototype.getTimezoneOffset (ecma262/#sec-date.prototype.gettimezoneoffset).
bool dateGetTimezoneOffset(JsCallInfo* call) {
    JsObject* date = nullptr;
    double t = 0;
    if (!thisTime(call, &date, &t))
        return false;
    return resultNumber(call, t != t ? t : (t - localTime(localZoneOf(call->heap), t)) / 60000.0);
}

// Date.prototype.getYear (ecma262/#sec-date.prototype.getyear).
bool dateGetYear(JsCallInfo* call) {
    JsObject* date = nullptr;
    double t = 0;
    if (!thisTime(call, &date, &t))
        return false;
    if (t != t)
        return resultNumber(call, t);
    double fields[Field_Count];
    fieldsOf(localTime(localZoneOf(call->heap), t), fields);
    return resultNumber(call, fields[Field_Year] - 1900);
}

// The setters of the fields, from setFullYear (ecma262/#sec-date.prototype.setfullyear) to setUTCMilliseconds
// (ecma262/#sec-date.prototype.setutcmilliseconds), by the magic: the first field that they set, the count of those
// that they may set in the bits above 4, and kSetUtc in UTC. The arguments convert first, and a Date that is not a time
// stays one, except for setFullYear, which starts from +0.
constexpr uint32_t kSetUtc = 1 << 8;

constexpr uint32_t setMagic(Field first, uint32_t count, bool inUtc) {
    return first | (count << 4) | (inUtc ? kSetUtc : 0);
}

bool dateSet(JsCallInfo* call) {
    JsObject* date = nullptr;
    double tv = 0;
    if (!thisTime(call, &date, &tv))
        return false;
    uint32_t magic = call->callee->magic;
    uint32_t first = magic & 0xf;
    uint32_t count = (magic >> 4) & 0xf;
    bool inUtc = (magic & kSetUtc) != 0;
    double t = inUtc ? tv : localTime(localZoneOf(call->heap), tv);
    if (first == Field_Year && t != t)
        t = 0;
    double fields[Field_Count] = {kPrF64Nan, kPrF64Nan, kPrF64Nan, kPrF64Nan, kPrF64Nan, kPrF64Nan, kPrF64Nan};
    if (t == t)
        fieldsOf(t, fields);
    uint32_t given = call->argc < count ? call->argc : count;
    if (given == 0)
        given = 1;
    for (uint32_t i = 0; i < given; ++i) {
        if (!jsToNumber(call->realm, jsArg(call, i), &fields[first + i]))
            return false;
    }
    if (t != t)
        return resultNumber(call, t);
    double updated = timeFromFields(fields);
    double u = timeClip(inUtc ? updated : utc(localZoneOf(call->heap), updated));
    jsAs<JsInternalObject>(date)->primitive = jsNumber(u);
    return resultNumber(call, u);
}

// Date.prototype.setTime (ecma262/#sec-date.prototype.settime).
bool dateSetTime(JsCallInfo* call) {
    JsObject* date = nullptr;
    double t = 0;
    double time = 0;
    if (!thisTime(call, &date, &t) || !jsToNumber(call->realm, jsArg(call, 0), &time))
        return false;
    double u = timeClip(time);
    jsAs<JsInternalObject>(date)->primitive = jsNumber(u);
    return resultNumber(call, u);
}

// Date.prototype.setYear (ecma262/#sec-date.prototype.setyear).
bool dateSetYear(JsCallInfo* call) {
    JsObject* date = nullptr;
    double tv = 0;
    double year = 0;
    if (!thisTime(call, &date, &tv) || !jsToNumber(call->realm, jsArg(call, 0), &year))
        return false;
    if (year != year) {
        jsAs<JsInternalObject>(date)->primitive = jsNumber(kPrF64Nan);
        return resultNumber(call, kPrF64Nan);
    }
    double integer = jsToIntegerOrInfinity(year);
    if (integer >= 0 && integer <= 99)
        year = 1900 + integer;
    double t = tv != tv ? 0 : localTime(localZoneOf(call->heap), tv);
    double fields[Field_Count];
    fieldsOf(t, fields);
    fields[Field_Year] = year;
    double u = timeClip(utc(localZoneOf(call->heap), timeFromFields(fields)));
    jsAs<JsInternalObject>(date)->primitive = jsNumber(u);
    return resultNumber(call, u);
}

// Date.prototype.toString (ecma262/#sec-date.prototype.tostring), toDateString
// (ecma262/#sec-date.prototype.todatestring), toTimeString (ecma262/#sec-date.prototype.totimestring), toUTCString
// (ecma262/#sec-date.prototype.toutcstring) and toISOString (ecma262/#sec-date.prototype.toisostring), by the magic, a
// DateText. The locale's strings (ecma262/#sec-date.prototype.tolocalestring) are the same as the others.
bool dateToText(JsCallInfo* call) {
    JsObject* date = nullptr;
    double t = 0;
    if (!thisTime(call, &date, &t))
        return false;
    DateText kind = DateText(call->callee->magic);
    if (kind == DateText_Iso && t != t)
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "toISOString of an invalid Date");
    return result(call, jsCellValue(dateText(call->heap, t, kind)));
}

// Date.prototype[%Symbol.toPrimitive%] (ecma262/#sec-date.prototype-%symbol.toprimitive%).
bool dateToPrimitive(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (jsObjectOf(call->receiver) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not an object");
    const JsString* hint = jsStringOf(jsArg(call, 0));
    PrStringView view = hint != nullptr ? jsStringView(hint) : PrStringView{};
    bool preferString = view == "string" || view == "default";
    bool valid = preferString || view == "number";
    if (!valid)
        return jsThrow(realm, PrJsErrorKind_TypeError, "an invalid hint of Symbol.toPrimitive");
    return jsOrdinaryToPrimitive(realm, call->receiver, preferString, &call->result);
}

// Date.prototype.toJSON (ecma262/#sec-date.prototype.tojson).
bool dateToJson(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* object = nullptr;
    if (!jsToObject(realm, call->receiver, &object))
        return false;
    PrJsValue primitive = kJsUndefined;
    if (!jsToPrimitive(realm, jsCellValue(object), PrJsPreferredType_Number, &primitive))
        return false;
    if (jsIsNumber(primitive) && !prF64IsFinite(jsNumberOf(primitive)))
        return result(call, kJsNull);
    PrJsValue toIso = kJsUndefined;
    if (!jsGetNamed(realm, jsCellValue(object), "toISOString", &toIso))
        return false;
    return jsCall(realm, toIso, jsCellValue(object), nullptr, 0, &call->result);
}

void method(JsRealm* realm, JsObject* target, PrStringView name, uint32_t length, JsNativeFn fn, uint32_t magic = 0) {
    jsDefineNamed(realm, target, name, jsCellValue(jsNativeCreate(realm, name, length, fn, magic)),
        JsPropertyFlag_Hidden);
}

} // namespace

void jsDateInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsObject* prototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    realm->datePrototype = prototype;
    JsObject* constructor = jsNativeCreate(realm, "Date", 7, dateConstruct);
    constructor->isConstructor = true;
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    jsDefineOwn(heap, prototype, jsKeyName(heap->nameConstructor), jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, realm->global, "Date", jsCellValue(constructor), JsPropertyFlag_Hidden);
    method(realm, constructor, "now", 0, dateNow);
    method(realm, constructor, "parse", 1, dateParse);
    method(realm, constructor, "UTC", 7, dateUtc);

    struct Getter {
        PrStringView name;
        uint32_t magic;
    };
    const Getter getters[] = {
        {"getFullYear", Field_Year},
        {"getMonth", Field_Month},
        {"getDate", Field_Date},
        {"getDay", kGetDay},
        {"getHours", Field_Hours},
        {"getMinutes", Field_Minutes},
        {"getSeconds", Field_Seconds},
        {"getMilliseconds", Field_Milliseconds},
        {"getUTCFullYear", Field_Year | kGetUtc},
        {"getUTCMonth", Field_Month | kGetUtc},
        {"getUTCDate", Field_Date | kGetUtc},
        {"getUTCDay", kGetDay | kGetUtc},
        {"getUTCHours", Field_Hours | kGetUtc},
        {"getUTCMinutes", Field_Minutes | kGetUtc},
        {"getUTCSeconds", Field_Seconds | kGetUtc},
        {"getUTCMilliseconds", Field_Milliseconds | kGetUtc},
    };
    for (const Getter& g : getters)
        method(realm, prototype, g.name, 0, dateGet, g.magic);
    method(realm, prototype, "getTime", 0, dateGetTime);
    method(realm, prototype, "valueOf", 0, dateGetTime);
    method(realm, prototype, "getTimezoneOffset", 0, dateGetTimezoneOffset);
    method(realm, prototype, "getYear", 0, dateGetYear);

    struct Setter {
        PrStringView name;
        uint32_t length;
        uint32_t magic;
    };
    const Setter setters[] = {
        {"setFullYear", 3, setMagic(Field_Year, 3, false)},
        {"setMonth", 2, setMagic(Field_Month, 2, false)},
        {"setDate", 1, setMagic(Field_Date, 1, false)},
        {"setHours", 4, setMagic(Field_Hours, 4, false)},
        {"setMinutes", 3, setMagic(Field_Minutes, 3, false)},
        {"setSeconds", 2, setMagic(Field_Seconds, 2, false)},
        {"setMilliseconds", 1, setMagic(Field_Milliseconds, 1, false)},
        {"setUTCFullYear", 3, setMagic(Field_Year, 3, true)},
        {"setUTCMonth", 2, setMagic(Field_Month, 2, true)},
        {"setUTCDate", 1, setMagic(Field_Date, 1, true)},
        {"setUTCHours", 4, setMagic(Field_Hours, 4, true)},
        {"setUTCMinutes", 3, setMagic(Field_Minutes, 3, true)},
        {"setUTCSeconds", 2, setMagic(Field_Seconds, 2, true)},
        {"setUTCMilliseconds", 1, setMagic(Field_Milliseconds, 1, true)},
    };
    for (const Setter& s : setters)
        method(realm, prototype, s.name, s.length, dateSet, s.magic);
    method(realm, prototype, "setTime", 1, dateSetTime);
    method(realm, prototype, "setYear", 1, dateSetYear);

    struct Text {
        PrStringView name;
        DateText kind;
    };
    const Text texts[] = {
        {"toString", DateText_Full},
        {"toDateString", DateText_Date},
        {"toTimeString", DateText_Time},
        {"toUTCString", DateText_Utc},
        {"toISOString", DateText_Iso},
        {"toLocaleString", DateText_Full},
        {"toLocaleDateString", DateText_Date},
        {"toLocaleTimeString", DateText_Time},
    };
    for (const Text& t : texts)
        method(realm, prototype, t.name, 0, dateToText, t.kind);
    // Annex B's toGMTString is the same function as toUTCString.
    PrJsValue utcString = kJsUndefined;
    jsGetNamed(realm, jsCellValue(prototype), "toUTCString", &utcString);
    jsDefineNamed(realm, prototype, "toGMTString", utcString, JsPropertyFlag_Hidden);
    method(realm, prototype, "toJSON", 1, dateToJson);
    jsDefineOwn(heap, prototype, jsWellKnownKey(heap, JsWellKnown_ToPrimitive),
        jsCellValue(jsNativeCreate(realm, "[Symbol.toPrimitive]", 1, dateToPrimitive)), JsPropertyFlag_Configurable);
}

JsObject* jsDateCreate(JsRealm* realm, double time) {
    JsInternalObject* date = jsObjectCreateAs<JsInternalObject>(realm->heap, realm->datePrototype, JsObjectClass_Date);
    date->primitive = jsNumber(timeClip(time));
    return date;
}

double jsDateNow(const JsRealm* realm) {
    if (realm->clockFn != nullptr)
        return timeClip(prF64Floor(realm->clockFn(realm->clockContext)));
    return prF64Floor(prTimeSystemToUnixMilliseconds(prTimeSystemNow()));
}

} // namespace pr_impl
