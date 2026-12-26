// Date and time formats: options matched to a pattern of the locale's data (intl_date_data.cpp), as UTS #35's skeletons
// and ECMA-402's format matcher match them, and moments written in it.
//
// uts35 - https://www.unicode.org/reports/tr35/tr35-dates.html#Matching_Skeletons

#include "pr/intl_date_format.h"
#include "intl/src/intl_date_format.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/date_time.h"
#include "pr/float.h"
#include "pr/intl_calendar.h"
#include "pr/intl_number.h"
#include "pr/intl_region.h"
#include "pr/locale.h"
#include "pr/locale_id.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/search.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "intl/src/intl.h"
#include "intl/src/intl_date_data.h"
#include "intl/src/intl_locale_data.h"
#include "intl/src/intl_number_data.h"
#include "intl/src/intl_number_format.h"
#include "intl/src/intl_zone_names.h"

namespace pr_impl {
namespace {

constexpr int64_t kMillisecondsPerDay = 86400000;

// Returns `value` divided by `divisor`, rounded toward negative infinity.
int64_t floorDivide(int64_t value, int64_t divisor) {
    int64_t quotient = value / divisor;
    return quotient - ((value % divisor != 0) && ((value < 0) != (divisor < 0)) ? 1 : 0);
}

// ---------------------------------------------------------------------------------------------------------------------
// Data

// Returns the entry of `key` in a locale's dates, read through its parents, or the null view if none has it.
PrStringView localeText(uint16_t data, uint32_t key) {
    return intlLocaleText(kIntlDateTable, data, key);
}

bool isNameKind(IntlDateKind kind) {
    return kind == IntlDateKind_Month || kind == IntlDateKind_Day || kind == IntlDateKind_DayPeriod ||
        kind == IntlDateKind_Era;
}

// Writes the calendars whose data a calendar's lookup of `kind` reads, the calendar first, to `out`, and returns their
// number, as the generator decides a locale's entries (gen_intl.py, DATE_FALLBACKS). The generic calendar is None.
uint32_t calendarChain(PrCalendar calendar, IntlDateKind kind, PrCalendar out[4]) {
    uint32_t count = 0;
    out[count++] = calendar;
    switch (calendar) {
        case PrCalendar_Gregory: break;
        case PrCalendar_Iso8601: out[count++] = PrCalendar_Gregory; break;
        case PrCalendar_IslamicCivil:
        case PrCalendar_IslamicTbla: out[count++] = PrCalendar_Islamic; break;
        case PrCalendar_Ethioaa: out[count++] = PrCalendar_Ethiopic; break;
        default: break;
    }
    if (calendar != PrCalendar_Gregory && calendar != PrCalendar_Iso8601 && calendar != PrCalendar_None &&
            !isNameKind(kind))
        out[count++] = PrCalendar_None;
    if (calendar != PrCalendar_Gregory && calendar != PrCalendar_Iso8601)
        out[count++] = PrCalendar_Gregory;
    return count;
}

// Returns a locale's text of an entry of a calendar, read through the calendars after it, or the null view.
PrStringView dateText(uint16_t data, PrCalendar calendar, IntlDateKind kind, uint32_t index) {
    PrCalendar chain[4];
    uint32_t count = calendarChain(calendar, kind, chain);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t key = uint32_t(chain[i]) << 26 | uint32_t(kind) << 22 | index;
        PrStringView text = localeText(data, key);
        if (text.data != nullptr)
            return text;
    }
    return {};
}

// ---------------------------------------------------------------------------------------------------------------------
// Fields and skeletons

constexpr uint8_t kNoField = 0xff;
constexpr uint8_t kOtherField = 0xfe;

// Returns the field of a pattern letter, kOtherField for a letter of a field that the formats do not write, or kNoField
// for a character that is no letter.
uint8_t fieldOf(char letter) {
    switch (letter) {
        case 'G': return IntlDateField_Era;
        case 'y':
        case 'Y':
        case 'u':
        case 'U':
        case 'r': return IntlDateField_Year;
        case 'M':
        case 'L': return IntlDateField_Month;
        case 'E':
        case 'c':
        case 'e': return IntlDateField_Weekday;
        case 'd': return IntlDateField_Day;
        case 'a':
        case 'b':
        case 'B': return IntlDateField_DayPeriod;
        case 'h':
        case 'H':
        case 'K':
        case 'k':
        case 'j':
        case 'J':
        case 'C': return IntlDateField_Hour;
        case 'm': return IntlDateField_Minute;
        case 's': return IntlDateField_Second;
        case 'S': return IntlDateField_Fraction;
        case 'z':
        case 'Z':
        case 'O':
        case 'v':
        case 'V':
        case 'X':
        case 'x': return IntlDateField_Zone;
        default: return (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z') ? kOtherField : kNoField;
    }
}

bool hasDate(const IntlDateFields& s) {
    return s.count[IntlDateField_Weekday] || s.count[IntlDateField_Era] || s.count[IntlDateField_Year] ||
        s.count[IntlDateField_Month] || s.count[IntlDateField_Day];
}

bool hasTime(const IntlDateFields& s) {
    return s.count[IntlDateField_DayPeriod] || s.count[IntlDateField_Hour] || s.count[IntlDateField_Minute] ||
        s.count[IntlDateField_Second] || s.count[IntlDateField_Fraction] || s.count[IntlDateField_Zone];
}

// Calls `fn(letter, count)` for each field of a pattern, and `literal(text)` for the text between them, without the
// quotes that quote it.
template <typename FieldFn, typename LiteralFn>
void eachPart(PrStringView pattern, FieldFn&& fn, LiteralFn&& literal) {
    size_t i = 0;
    while (i < pattern.size) {
        char c = pattern.data[i];
        if (c == '\'') {
            // A quoted text, in which two quotes are one; and two quotes outside a quoted text are one.
            size_t j = i + 1;
            if (j < pattern.size && pattern.data[j] == '\'') {
                literal(PrStringView{pattern.data + j, 1});
                i = j + 1;
                continue;
            }
            while (j < pattern.size) {
                if (pattern.data[j] == '\'') {
                    if (j + 1 < pattern.size && pattern.data[j + 1] == '\'') {
                        literal(PrStringView{pattern.data + i + 1, j - i});
                        i = j + 1;
                        j = i + 1;
                        continue;
                    }
                    break;
                }
                ++j;
            }
            if (j > i + 1)
                literal(PrStringView{pattern.data + i + 1, j - i - 1});
            i = j + 1;
        } else if (fieldOf(c) != kNoField) {
            size_t j = i;
            while (j < pattern.size && pattern.data[j] == c)
                ++j;
            fn(c, uint32_t(j - i));
            i = j;
        } else {
            size_t j = i;
            while (j < pattern.size && pattern.data[j] != '\'' && fieldOf(pattern.data[j]) == kNoField)
                ++j;
            literal(PrStringView{pattern.data + i, j - i});
            i = j;
        }
    }
}

IntlDateFields skeletonOf(PrStringView pattern) {
    IntlDateFields s = {};
    eachPart(pattern, [&](char letter, uint32_t count) {
        uint8_t field = fieldOf(letter);
        if (field == kOtherField) {
            s.other = true;
        } else if (!(field == IntlDateField_DayPeriod && (letter == 'a' || letter == 'b') && s.count[field] != 0)) {
            s.letter[field] = letter;
            s.count[field] = uint8_t(count < 255 ? count : 255);
        }
    }, [](PrStringView) {});
    return s;
}

// Whether an hour letter counts a 12-hour clock.
bool twelveHour(char letter) {
    return letter == 'h' || letter == 'K';
}

// Returns what an interval skeleton of fields `s` matches a format's fields by: which fields it has, whether its month
// is text, whether its hour is of a 12-hour clock, whether its day period is a flexible one, and whether it has a field
// of another kind. Two skeletons whose signatures are the same have the same fields in the same forms. The generator
// gives the data's skeletons theirs alike (kIntlDateSkeletonSignatures).
uint32_t fieldSignature(const IntlDateFields& s) {
    uint32_t out = 0;
    for (uint32_t f = 0; f < IntlDateField_Count; ++f)
        out |= uint32_t(s.count[f] != 0) << f;
    out |= uint32_t(s.count[IntlDateField_Month] >= 3) << IntlDateField_Count;
    out |=
        uint32_t(s.count[IntlDateField_Hour] != 0 && twelveHour(s.letter[IntlDateField_Hour])) << (IntlDateField_Count + 1);
    out |= uint32_t(s.count[IntlDateField_DayPeriod] != 0 && s.letter[IntlDateField_DayPeriod] == 'B') <<
        (IntlDateField_Count + 2);
    out |= uint32_t(s.other) << (IntlDateField_Count + 3);
    return out;
}

// Returns the fields of the data's skeleton `i`.
const IntlDateFields& skeletonAt(uint32_t i) {
    return kIntlDateSkeletonFields[i];
}

// The values of ECMA-402's format matcher (#sec-basicformatmatcher), in the order that it measures a field's distance
// in.
enum {
    Value_None,
    Value_TwoDigit,
    Value_Numeric,
    Value_Narrow,
    Value_Short,
    Value_Long,
};
typedef uint32_t Value;

uint32_t valueOf(IntlDateField field, char letter, uint32_t count) {
    if (count == 0)
        return Value_None;
    switch (field) {
        case IntlDateField_Month:
            if (count <= 2)
                return count == 2 ? Value_TwoDigit : Value_Numeric;
            return count == 3 ? Value_Short : count == 4 ? Value_Long : Value_Narrow;
        case IntlDateField_Weekday:
        case IntlDateField_Era:
        case IntlDateField_DayPeriod:
            if (letter == 'a')
                return Value_Short;
            return count == 4 ? Value_Long : count == 5 ? Value_Narrow : Value_Short;
        case IntlDateField_Zone:
            // The zone's forms are told apart by their letters and counts, which the distance does not weigh.
            return Value_Short + (count >= 4 ? 1 : 0);
        default: return count == 2 ? Value_TwoDigit : Value_Numeric;
    }
}

// Returns ECMA-402's score of a format of fields `format` for the requested fields `want`, higher being better.
int32_t score(const IntlDateFields& want, const IntlDateFields& format) {
    constexpr int32_t kRemoval = 120;
    constexpr int32_t kAddition = 20;
    constexpr int32_t kLongLess = 8;
    constexpr int32_t kLongMore = 6;
    constexpr int32_t kShortLess = 6;
    constexpr int32_t kShortMore = 3;
    int32_t total = 0;
    for (uint32_t f = 0; f < IntlDateField_Count; ++f) {
        uint32_t a = valueOf(IntlDateField(f), want.letter[f], want.count[f]);
        uint32_t b = valueOf(IntlDateField(f), format.letter[f], format.count[f]);
        if (a == Value_None && b != Value_None) {
            total -= kAddition;
        } else if (a != Value_None && b == Value_None) {
            total -= kRemoval;
        } else if (f == IntlDateField_Fraction && want.count[f] != format.count[f]) {
            total -= kAddition;
        } else if (f == IntlDateField_Zone && (want.letter[f] != format.letter[f] || a != b)) {
            total -= kAddition;
        } else if (a != b) {
            int32_t delta = int32_t(b) - int32_t(a);
            delta = delta > 2 ? 2 : delta < -2 ? -2 : delta;
            total -= delta == 2 ? kLongMore : delta == 1 ? kShortMore : delta == -1 ? kShortLess : kLongLess;
        }
    }
    if (format.other)
        total -= 1000;
    return total;
}

// A candidate pattern: its skeleton's fields and its text.
struct Candidate {
    IntlDateFields fields;
    PrStringView pattern;
};

// Returns the locale's available formats of a calendar whose fields are among `fields`: date fields only, time fields
// only, or either.
enum {
    Pick_Any,
    Pick_Date,
    Pick_Time,
};
typedef uint32_t Pick;

void availableFormats(uint16_t data, PrCalendar calendar, uint32_t pick, RawArray<Candidate>* out) {
    for (uint32_t i = 0; i < kIntlDateSkeletonCount; ++i) {
        PrStringView pattern = dateText(data, calendar, IntlDateKind_Available, i);
        if (pattern.data == nullptr)
            continue;
        const IntlDateFields& s = skeletonAt(i);
        if ((pick == Pick_Date && hasTime(s)) || (pick == Pick_Time && hasDate(s)))
            continue;
        out->push(Candidate{s, pattern});
    }
    // A field alone is written as itself where the locale has no format of it, so that a skeleton of one field matches
    // a pattern of no other.
    static const char kCanonical[] = {'E', 'G', 'y', 'M', 'd', 'B', 0, 'm', 's', 0, 'v'};
    for (uint32_t f = 0; f < countOf(kCanonical); ++f) {
        if (kCanonical[f] == 0 || (pick == Pick_Date && f > IntlDateField_Day) ||
                (pick == Pick_Time && f <= IntlDateField_Day))
            continue;
        bool listed = false;
        for (const Candidate& c : out->span()) {
            uint32_t fields = 0;
            for (uint32_t k = 0; k < IntlDateField_Count; ++k)
                fields += c.fields.count[k] != 0;
            listed = listed || (fields == 1 && c.fields.count[f] != 0);
        }
        if (!listed)
            out->push(Candidate{skeletonOf(PrStringView{&kCanonical[f], 1}), PrStringView{&kCanonical[f], 1}});
    }
}

// Returns the best candidate for `want`, preferring a pattern whose hours are of the cycle's half that `want` asks for,
// or null if there is none.
const Candidate* PR_NULLABLE best(const RawArray<Candidate>& candidates, const IntlDateFields& want) {
    const Candidate* chosen = nullptr;
    int32_t chosenScore = 0;
    bool chosenCycle = false;
    for (const Candidate& c : candidates.span()) {
        int32_t s = score(want, c.fields);
        bool cycle = want.count[IntlDateField_Hour] == 0 || c.fields.count[IntlDateField_Hour] == 0 ||
            twelveHour(want.letter[IntlDateField_Hour]) == twelveHour(c.fields.letter[IntlDateField_Hour]);
        if (chosen == nullptr || (cycle && !chosenCycle) || (cycle == chosenCycle && s > chosenScore)) {
            chosen = &c;
            chosenScore = s;
            chosenCycle = cycle;
        }
    }
    return chosen;
}

// Appends `pattern` to `out`, with each field that `want` has widened or narrowed to `want`'s width, and its hour and
// zone letters made `want`'s, as UTS #35's matching adjusts a skeleton's pattern.
void appendAdjusted(PrTextBuffer* out, PrStringView pattern, const IntlDateFields& want) {
    size_t i = 0;
    while (i < pattern.size) {
        char c = pattern.data[i];
        if (c == '\'') {
            size_t j = i + 1;
            while (j < pattern.size && pattern.data[j] != '\'')
                ++j;
            prTextBufferAppend(out, PrStringView{pattern.data + i, j < pattern.size ? j - i + 1 : j - i});
            i = j + 1;
            continue;
        }
        uint8_t field = fieldOf(c);
        if (field == kNoField || field == kOtherField) {
            prTextBufferAppend(out, PrStringView{pattern.data + i, 1});
            ++i;
            continue;
        }
        size_t j = i;
        while (j < pattern.size && pattern.data[j] == c)
            ++j;
        uint32_t count = uint32_t(j - i);
        char letter = c;
        uint32_t wanted = want.count[field];
        if (wanted != 0) {
            bool text = count >= 3;
            bool wantedText = wanted >= 3;
            switch (field) {
                case IntlDateField_Month:
                case IntlDateField_Weekday:
                case IntlDateField_Era:
                    if (text == wantedText || field != IntlDateField_Month)
                        count = wanted;
                    break;
                case IntlDateField_Year:
                case IntlDateField_Day:
                    count = wanted;
                    break;
                // An hour keeps the pattern's width unless `want` is wider. A numeric hour is written as the locale's
                // pattern writes it, two digits for en-GB's HH, and resolves as "2-digit": ECMA-402
                // #sec-formatdatetimepattern takes a field's width from the format that the matcher chose, not from the
                // option. An asked "2-digit" widens a pattern's h, as tc39/ecma402#283 settled. The hour cycles of one
                // locale may differ in width (en-US's h and HH), which tc39/ecma402#454 leaves open.
                case IntlDateField_Hour:
                    letter = want.letter[field];
                    if (wanted > count)
                        count = wanted;
                    break;
                case IntlDateField_DayPeriod:
                    if (c == want.letter[field])
                        count = wanted;
                    break;
                case IntlDateField_Fraction: count = wanted; break;
                // A zone is written in the style that `want` asks for, whichever the pattern's is.
                case IntlDateField_Zone:
                    letter = want.letter[field];
                    count = wanted;
                    break;
                default:
                    // A minute and a second keep the pattern's width, which writes them of two digits after an hour.
                    if (wanted > count)
                        count = wanted;
                    break;
            }
        }
        for (uint32_t k = 0; k < count; ++k)
            prTextBufferAppend(out, PrStringView{&letter, 1});
        i = j;
    }
}

// Appends `glue` with `date` in place of {1} and `time` in place of {0}.
void appendJoined(PrTextBuffer* out, PrStringView glue, PrStringView date, PrStringView time) {
    for (size_t i = 0; i < glue.size; ++i) {
        if (glue.data[i] == '{' && i + 2 < glue.size && glue.data[i + 2] == '}') {
            prTextBufferAppend(out, glue.data[i + 1] == '1' ? date : time);
            i += 2;
        } else {
            prTextBufferAppend(out, PrStringView{glue.data + i, 1});
        }
    }
}

// Returns the length of the glue that joins a date's fields to a time's: full with a weekday and a long month, long
// with a long month, medium with a short month, and short otherwise (UTS #35, "Missing IntlDateFields Fields").
uint32_t glueLength(const IntlDateFields& date) {
    if (date.count[IntlDateField_Month] == 4)
        return date.count[IntlDateField_Weekday] != 0 ? 0 : 1;
    return date.count[IntlDateField_Month] == 3 ? 2 : 3;
}

PrStringView glueOf(uint16_t data, PrCalendar calendar, uint32_t length) {
    // The long lengths join a date and a time with a word, as "at", where the locale has one.
    if (length <= 1) {
        PrStringView at = dateText(data, calendar, IntlDateKind_AtTimeFormat, length);
        if (at.data != nullptr)
            return at;
    }
    return dateText(data, calendar, IntlDateKind_DateTimeFormat, length);
}

// Returns true if `field` is the one field of `s`.
bool isOnly(const IntlDateFields& s, IntlDateField field) {
    for (uint32_t f = 0; f < IntlDateField_Count; ++f) {
        if ((s.count[f] != 0) != (f == field))
            return false;
    }
    return true;
}

void appendRepeated(PrTextBuffer* out, char letter, uint32_t count) {
    for (uint32_t k = 0; k < count; ++k)
        prTextBufferAppend(out, PrStringView{&letter, 1});
}

// Appends the glue that joins the date's fields, in place of {1}, to a time's, in place of {0}. A date with only a time
// zone, which `isZone` says, and a time with only a weekday have joints of their own (UTS #35, "Missing Skeleton
// Fields").
void appendGlue(PrTextBuffer* out, uint16_t data, PrCalendar calendar, const IntlDateFields& date, bool isZone) {
    PrStringView own = {};
    if (isZone)
        own = dateText(data, calendar, IntlDateKind_Append, IntlDateAppend_DateTimezone);
    else if (isOnly(date, IntlDateField_Weekday))
        own = dateText(data, calendar, IntlDateKind_Append, IntlDateAppend_TimeDayOfWeek);
    if (own.data == nullptr)
        prTextBufferAppend(out, glueOf(data, calendar, glueLength(date)));
    else if (isZone)
        appendJoined(out, own, "{0}", "{1}");   // the date is {0} there
    else
        prTextBufferAppend(out, own);
}

// Appends to `out` the pattern of `want` from the locale's formats, and writes the date's and time's patterns where it
// joins them.
void matchPattern(IntlDateTimeFormat* format, const IntlDateFields& want) {
    PrCalendar calendar = format->options.calendar;
    RawArray<Candidate> candidates = {};
    availableFormats(format->data, calendar, Pick_Any, &candidates);
    const Candidate* whole = best(candidates, want);
    bool complete = whole != nullptr;
    for (uint32_t f = 0; whole != nullptr && f < IntlDateField_Count; ++f)
        complete = complete && (want.count[f] == 0 || whole->fields.count[f] != 0);
    PrTextBuffer pattern = {};
    if (complete || !hasDate(want) || !hasTime(want)) {
        if (whole != nullptr)
            appendAdjusted(&pattern, whole->pattern, want);
    } else {
        IntlDateFields dateWant = want;
        IntlDateFields timeWant = want;
        for (uint32_t f = 0; f < IntlDateField_Count; ++f) {
            bool dateField = f <= IntlDateField_Day;
            (dateField ? timeWant : dateWant).count[f] = 0;
        }
        RawArray<Candidate> dates = {};
        RawArray<Candidate> times = {};
        availableFormats(format->data, calendar, Pick_Date, &dates);
        availableFormats(format->data, calendar, Pick_Time, &times);
        const Candidate* date = best(dates, dateWant);
        const Candidate* time = best(times, timeWant);
        PrTextBuffer datePattern = {};
        PrTextBuffer timePattern = {};
        if (date != nullptr)
            appendAdjusted(&datePattern, date->pattern, dateWant);
        if (time != nullptr)
            appendAdjusted(&timePattern, time->pattern, timeWant);
        // A time zone alone has no format of its own.
        bool isZone = isOnly(timeWant, IntlDateField_Zone);
        if (time == nullptr && isZone)
            appendRepeated(&timePattern, timeWant.letter[IntlDateField_Zone], timeWant.count[IntlDateField_Zone]);
        PrTextBuffer joint = {};
        appendGlue(&joint, format->data, calendar, dateWant, isZone);
        PrStringView glue = prTextBufferView(&joint);
        appendJoined(&pattern, glue, prTextBufferView(&datePattern), prTextBufferView(&timePattern));
        format->datePattern = prRawStringCopy(prTextBufferView(&datePattern));
        format->timePattern = prRawStringCopy(prTextBufferView(&timePattern));
        format->glue = prRawStringCopy(glue);
        prTextBufferReset(&joint);
        prTextBufferReset(&datePattern);
        prTextBufferReset(&timePattern);
        dates.reset();
        times.reset();
    }
    // Fractional seconds follow the seconds after the locale's decimal separator (UTS #35, "Missing IntlDateFields
    // Fields").
    IntlDateFields have = skeletonOf(prTextBufferView(&pattern));
    if (want.count[IntlDateField_Fraction] != 0 && have.count[IntlDateField_Fraction] == 0 &&
            have.count[IntlDateField_Second] != 0) {
        PrStringView current = prTextBufferView(&pattern);
        size_t last = prStringFindLastByte(current, 's');
        uint16_t symbols = intlNumberComponent(format->data, format->options.numbering, IntlNumberComponent_Symbols);
        PrStringView decimal = intlNumberText(kIntlNumberSymbols[symbols].symbols[IntlNumberSymbol_Decimal]);
        PrTextBuffer joined = {};
        prTextBufferAppend(&joined, prStringSlice(current, 0, last + 1));
        prTextBufferAppend(&joined, "'");
        prTextBufferAppend(&joined, decimal);
        prTextBufferAppend(&joined, "'");
        for (uint32_t k = 0; k < want.count[IntlDateField_Fraction]; ++k)
            prTextBufferAppend(&joined, "S");
        prTextBufferAppend(&joined, prStringSlice(current, last + 1, current.size - last - 1));
        prTextBufferReset(&pattern);
        pattern = joined;
        have = skeletonOf(prTextBufferView(&pattern));
    }
    // A field that no format has is appended as the locale's append items say.
    static const IntlDateAppend kAppends[IntlDateField_Count] = {
        IntlDateAppend_DayOfWeek, IntlDateAppend_Era, IntlDateAppend_Year, IntlDateAppend_Month, IntlDateAppend_Day,
        IntlDateAppend_Hour, IntlDateAppend_Hour, IntlDateAppend_Minute, IntlDateAppend_Second, IntlDateAppend_Second,
        IntlDateAppend_Timezone,
    };
    for (uint32_t f = 0; f < IntlDateField_Count; ++f) {
        if (want.count[f] == 0 || have.count[f] != 0)
            continue;
        char field[8] = {};
        uint32_t count = want.count[f] < 8 ? want.count[f] : 8;
        for (uint32_t k = 0; k < count; ++k)
            field[k] = want.letter[f];
        PrStringView item = dateText(format->data, calendar, IntlDateKind_Append, kAppends[f]);
        if (item.data == nullptr || prStringFind(item, "{2}") != item.size)
            item = "{0} {1}";
        PrTextBuffer appended = {};
        for (size_t i = 0; i < item.size; ++i) {
            if (item.data[i] == '{' && i + 2 < item.size && item.data[i + 2] == '}') {
                prTextBufferAppend(&appended, item.data[i + 1] == '0' ? prTextBufferView(&pattern) : PrStringView{field, count});
                i += 2;
            } else {
                prTextBufferAppend(&appended, PrStringView{item.data + i, 1});
            }
        }
        prTextBufferReset(&pattern);
        pattern = appended;
    }
    format->pattern = prRawStringCopy(prTextBufferView(&pattern));
    prTextBufferReset(&pattern);
    candidates.reset();
}

// Returns the hour letter of an hour cycle.
char hourLetter(PrHourCycle cycle) {
    switch (cycle) {
        case PrHourCycle_H11: return 'K';
        case PrHourCycle_H12: return 'h';
        case PrHourCycle_H24: return 'k';
        default: return 'H';
    }
}

PrHourCycle cycleOf(char letter) {
    switch (letter) {
        case 'K': return PrHourCycle_H11;
        case 'h': return PrHourCycle_H12;
        case 'k': return PrHourCycle_H24;
        default: return PrHourCycle_H23;
    }
}

// Writes `count` of a letter to `out`, up to its capacity.
void setField(IntlDateFields* s, IntlDateField field, char letter, uint32_t count) {
    s->letter[field] = letter;
    s->count[field] = uint8_t(count);
}

// Returns the fields that `options` ask for.
IntlDateFields requested(const PrIntlDateTimeFormatOptions& o) {
    IntlDateFields s = {};
    static const uint8_t kTextCounts[] = {0, 5, 3, 4};
    if (o.weekday != PrIntlDateText_None)
        setField(&s, IntlDateField_Weekday, 'E', kTextCounts[o.weekday]);
    if (o.era != PrIntlDateText_None)
        setField(&s, IntlDateField_Era, 'G', o.era == PrIntlDateText_Short ? 1 : kTextCounts[o.era]);
    if (o.year != PrIntlDateNumeric_None)
        setField(&s, IntlDateField_Year, 'y', o.year == PrIntlDateNumeric_TwoDigit ? 2 : 1);
    static const uint8_t kMonthCounts[] = {0, 1, 2, 5, 3, 4};
    if (o.month != PrIntlDateMonth_None)
        setField(&s, IntlDateField_Month, 'M', kMonthCounts[o.month]);
    if (o.day != PrIntlDateNumeric_None)
        setField(&s, IntlDateField_Day, 'd', o.day == PrIntlDateNumeric_TwoDigit ? 2 : 1);
    if (o.dayPeriod != PrIntlDateText_None)
        setField(&s, IntlDateField_DayPeriod, 'B', o.dayPeriod == PrIntlDateText_Short ? 1 : kTextCounts[o.dayPeriod]);
    if (o.hour != PrIntlDateNumeric_None)
        setField(&s, IntlDateField_Hour, hourLetter(o.hourCycle), o.hour == PrIntlDateNumeric_TwoDigit ? 2 : 1);
    if (o.minute != PrIntlDateNumeric_None)
        setField(&s, IntlDateField_Minute, 'm', o.minute == PrIntlDateNumeric_TwoDigit ? 2 : 1);
    if (o.second != PrIntlDateNumeric_None)
        setField(&s, IntlDateField_Second, 's', o.second == PrIntlDateNumeric_TwoDigit ? 2 : 1);
    if (o.fractionalSecondDigits != 0)
        setField(&s, IntlDateField_Fraction, 'S', o.fractionalSecondDigits);
    static const char kZoneLetters[] = {0, 'z', 'z', 'O', 'O', 'v', 'v'};
    static const uint8_t kZoneCounts[] = {0, 1, 4, 1, 4, 1, 4};
    if (o.timeZoneName != PrIntlDateZoneName_None)
        setField(&s, IntlDateField_Zone, kZoneLetters[o.timeZoneName], kZoneCounts[o.timeZoneName]);
    return s;
}

// Sets the fields of `o` from the pattern's, as wide as it writes them.
void resolveFields(PrIntlDateTimeFormatOptions* o, const IntlDateFields& s) {
    auto text = [&](IntlDateField f) -> PrIntlDateText {
        switch (valueOf(f, s.letter[f], s.count[f])) {
            case Value_None: return PrIntlDateText_None;
            case Value_Narrow: return PrIntlDateText_Narrow;
            case Value_Long: return PrIntlDateText_Long;
            default: return PrIntlDateText_Short;
        }
    };
    auto numeric = [&](IntlDateField f) -> PrIntlDateNumeric {
        if (s.count[f] == 0)
            return PrIntlDateNumeric_None;
        return s.count[f] == 2 ? PrIntlDateNumeric_TwoDigit : PrIntlDateNumeric_Numeric;
    };
    o->weekday = text(IntlDateField_Weekday);
    o->era = text(IntlDateField_Era);
    o->year = numeric(IntlDateField_Year);
    uint32_t month = valueOf(IntlDateField_Month, s.letter[IntlDateField_Month], s.count[IntlDateField_Month]);
    static const PrIntlDateMonth kMonths[] = {
        PrIntlDateMonth_None, PrIntlDateMonth_TwoDigit, PrIntlDateMonth_Numeric,
        PrIntlDateMonth_Narrow, PrIntlDateMonth_Short, PrIntlDateMonth_Long,
    };
    o->month = kMonths[month];
    o->day = numeric(IntlDateField_Day);
    // A day period that a 12-hour clock writes as AM or PM is the hour's, not a field of its own.
    o->dayPeriod = s.letter[IntlDateField_DayPeriod] == 'B' ? text(IntlDateField_DayPeriod) : PrIntlDateText_None;
    o->hour = numeric(IntlDateField_Hour);
    o->minute = numeric(IntlDateField_Minute);
    o->second = numeric(IntlDateField_Second);
    o->fractionalSecondDigits = s.count[IntlDateField_Fraction];
    o->hourCycle = s.count[IntlDateField_Hour] != 0 ? cycleOf(s.letter[IntlDateField_Hour]) : PrHourCycle_None;
    PrIntlDateZoneName zone = PrIntlDateZoneName_None;
    char z = s.letter[IntlDateField_Zone];
    bool longZone = s.count[IntlDateField_Zone] >= 4;
    if (z == 'z')
        zone = longZone ? PrIntlDateZoneName_Long : PrIntlDateZoneName_Short;
    else if (z == 'O')
        zone = longZone ? PrIntlDateZoneName_LongOffset : PrIntlDateZoneName_ShortOffset;
    else if (z == 'v')
        zone = longZone ? PrIntlDateZoneName_LongGeneric : PrIntlDateZoneName_ShortGeneric;
    o->timeZoneName = zone;
}

// Returns the calendar that a locale's region prefers first, among those that lib/intl computes.
PrCalendar defaultCalendar(PrIntlLocale locale) {
    PrTextBuffer likely = {};
    prLocaleIdMaximize(prIntlLocaleTag(locale), &likely);
    PrRegion region = prRegionFromSubtag(prLocaleIdParts(prTextBufferView(&likely)).region);
    prTextBufferReset(&likely);
    PrCalendar calendar = PrCalendar_Gregory;
    prIntlRegionCalendars(region, &calendar, 1);
    return prIntlCalendarAvailable(calendar);
}

// Returns a locale's region and language, its likely ones where its tag names none.
PrRegion localeRegion(PrIntlLocale locale, PrLanguage* language) {
    PrTextBuffer likely = {};
    prLocaleIdMaximize(prIntlLocaleTag(locale), &likely);
    PrLocaleIdParts parts = prLocaleIdParts(prTextBufferView(&likely));
    PrRegion region = prRegionFromSubtag(parts.region);
    *language = prLanguageFromSubtag(parts.language);
    prTextBufferReset(&likely);
    return region;
}

// ---------------------------------------------------------------------------------------------------------------------
// Moments

// A moment in a format's time zone and calendar.
struct Moment {
    PrIntlCalendarDate date;
    uint32_t hour;
    uint32_t minute;
    uint32_t second;
    uint32_t millisecond;
    int32_t offset;             // seconds ahead of UTC
    int64_t time;               // seconds since 1970-01-01 00:00 UTC
};

Moment momentOf(const IntlDateTimeFormat& format, double time) {
    int64_t milliseconds = int64_t(prF64Floor(time));
    int32_t offset = prTimeZoneOffsetSeconds(format.options.timeZone, floorDivide(milliseconds, 1000));
    int64_t local = milliseconds + int64_t(offset) * 1000;
    int64_t days = floorDivide(local, kMillisecondsPerDay);
    int64_t ofDay = local - days * kMillisecondsPerDay;
    Moment m = {};
    m.date = prIntlCalendarDateFromDays(format.options.calendar, days);
    m.hour = uint32_t(ofDay / 3600000);
    m.minute = uint32_t(ofDay / 60000 % 60);
    m.second = uint32_t(ofDay / 1000 % 60);
    m.millisecond = uint32_t(ofDay % 1000);
    m.offset = offset;
    m.time = floorDivide(milliseconds, 1000);
    return m;
}

// Appends `value` in the format's digits, of at least `digits` digits, as a part of `kind`.
void appendNumber(PrIntlFormatted* out, PrIntlPartKind kind, uint64_t value, uint32_t digits,
        PrNumberingSystem numbering) {
    char ascii[24];
    uint32_t size = uint32_t(prU64FormatDecimal(value, ascii));
    PrTextBuffer text = {};
    for (uint32_t i = size; i < digits; ++i)
        prTextBufferAppendCodePoint(&text, kIntlNumberingDigits[numbering][0] != 0 ? kIntlNumberingDigits[numbering][0] : '0');
    for (uint32_t i = 0; i < size; ++i) {
        uint32_t codePoint = kIntlNumberingDigits[numbering][ascii[i] - '0'];
        prTextBufferAppendCodePoint(&text, codePoint != 0 ? codePoint : uint32_t(ascii[i]));
    }
    prIntlFormattedAppend(out, kind, prTextBufferView(&text));
    prTextBufferReset(&text);
}

// Returns the index of a name's width among abbreviated, narrow and wide, from a pattern field's count.
uint32_t nameWidth(uint32_t count) {
    return count == 4 ? 2 : count == 5 ? 1 : 0;
}

PrStringView periodName(const IntlDateTimeFormat& format, uint32_t context, uint32_t width, IntlDayPeriod period) {
    return dateText(format.data, format.options.calendar, IntlDateKind_DayPeriod, context * 36 + width * 12 + period);
}

// Appends a day period: AM or PM for `a`, or noon at that moment for `b`, or the locale's period of the hour for `B`,
// each falling back to AM or PM where the locale names none.
void appendDayPeriod(const IntlDateTimeFormat& format, PrIntlFormatted* out, const Moment& m, char letter, uint32_t count) {
    uint32_t width = nameWidth(count);
    IntlDayPeriod period = m.hour < 12 ? IntlDayPeriod_Am : IntlDayPeriod_Pm;
    const IntlDayPeriodRules& rules = kIntlDayPeriodRules[kIntlDayPeriodRuleOf[format.data]];
    if (letter == 'B')
        period = rules.hours[m.hour];
    // Noon is the hour of 12 whose minute and second, where the pattern writes them, are 0. Midnight could be the day's
    // start or its end, so it is written as the period that its hour is in.
    IntlDateFields fields = skeletonOf(prRawStringView(&format.pattern));
    bool exact = (fields.count[IntlDateField_Minute] == 0 || m.minute == 0) &&
        (fields.count[IntlDateField_Second] == 0 || m.second == 0);
    if (m.hour == 12 && exact && (letter == 'b' || rules.noon))
        period = IntlDayPeriod_Noon;
    PrStringView name = periodName(format, 0, width, period);
    if (name.data == nullptr)
        name = periodName(format, 1, width, period);
    if (name.data == nullptr)
        name = periodName(format, 0, width, m.hour < 12 ? IntlDayPeriod_Am : IntlDayPeriod_Pm);
    prIntlFormattedAppend(out, PrIntlPartKind_DayPeriod, name);
}

// Appends an offset in the locale's GMT format: short, as GMT-8 or GMT+5:30, or long, as GMT-08:00.
void appendOffset(const IntlDateTimeFormat& format, PrIntlFormatted* out, int32_t offset, bool longForm) {
    if (offset == 0) {
        prIntlFormattedAppend(out, PrIntlPartKind_TimeZoneName, intlZoneFormat(format.data, IntlZoneFormat_GmtZero));
        return;
    }
    PrStringView hourFormat = intlZoneFormat(format.data, IntlZoneFormat_Hour);
    size_t semicolon = prStringFindByte(hourFormat, ';');
    PrStringView form = prStringSlice(hourFormat, 0, semicolon);
    if (offset < 0)
        form = prStringSlice(hourFormat, semicolon + 1, hourFormat.size - semicolon - 1);
    uint32_t magnitude = uint32_t(offset < 0 ? -offset : offset);
    uint32_t hours = magnitude / 3600;
    uint32_t minutes = magnitude / 60 % 60;
    uint32_t seconds = magnitude % 60;
    PrIntlFormatted offsetText = {};
    for (size_t i = 0; i < form.size; ++i) {
        char c = form.data[i];
        size_t j = i;
        while (j < form.size && form.data[j] == c)
            ++j;
        if (c == 'H') {
            appendNumber(&offsetText, PrIntlPartKind_Literal, hours, longForm ? 2 : 1, format.options.numbering);
        } else if (c == 'm') {
            if (longForm || minutes != 0 || seconds != 0)
                appendNumber(&offsetText, PrIntlPartKind_Literal, minutes, 2, format.options.numbering);
            if (seconds != 0) {
                prIntlFormattedAppend(&offsetText, PrIntlPartKind_Literal, ":");
                appendNumber(&offsetText, PrIntlPartKind_Literal, seconds, 2, format.options.numbering);
            }
        } else if (c == ':' && !longForm && minutes == 0 && seconds == 0) {
            // The short form leaves out the separator of the minutes that it leaves out.
        } else {
            prIntlFormattedAppend(&offsetText, PrIntlPartKind_Literal, PrStringView{form.data + i, j - i});
        }
        i = j - 1;
    }
    PrStringView gmt = intlZoneFormat(format.data, IntlZoneFormat_Gmt);
    size_t placeholder = prStringFind(gmt, "{0}");
    PrTextBuffer name = {};
    prTextBufferAppend(&name, prStringSlice(gmt, 0, placeholder));
    prTextBufferAppend(&name, prTextBufferView(&offsetText.text));
    if (placeholder < gmt.size)
        prTextBufferAppend(&name, prStringSlice(gmt, placeholder + 3, gmt.size - placeholder - 3));
    prIntlFormattedAppend(out, PrIntlPartKind_TimeZoneName, prTextBufferView(&name));
    prTextBufferReset(&name);
    prIntlFormattedReset(&offsetText);
}

// Appends a field of a pattern to `out`.
void appendField(const IntlDateTimeFormat& format, PrIntlFormatted* out, const Moment& m, char letter, uint32_t count) {
    PrNumberingSystem numbering = format.options.numbering;
    PrCalendar calendar = format.options.calendar;
    switch (letter) {
        case 'G': {
            PrStringView name = dateText(format.data, calendar, IntlDateKind_Era, nameWidth(count) * 256 + m.date.era);
            prIntlFormattedAppend(out, PrIntlPartKind_Era, name);
            break;
        }
        case 'y':
        case 'Y':
        case 'u':
        case 'U':
        case 'r': {
            int64_t year = letter == 'y' || letter == 'Y' ? m.date.year : m.date.extendedYear;
            uint64_t magnitude = uint64_t(year < 0 ? -year : year);
            if (year < 0)
                prIntlFormattedAppend(out, PrIntlPartKind_Literal, "-");
            if (count == 2)
                appendNumber(out, PrIntlPartKind_Year, magnitude % 100, 2, numbering);
            else
                appendNumber(out, PrIntlPartKind_Year, magnitude, count, numbering);
            break;
        }
        case 'M':
        case 'L': {
            if (count <= 2) {
                appendNumber(out, PrIntlPartKind_Month, m.date.month, count, numbering);
                break;
            }
            uint32_t context = letter == 'L' ? 1 : 0;
            uint32_t name = m.date.monthName;
            if (calendar == PrCalendar_Hebrew && name == 7 && m.date.leapYear)
                name = 14;
            static const uint32_t kWidths[] = {0, 0, 0, 0, 2, 1};
            uint32_t width = kWidths[count < 6 ? count : 5];
            PrStringView text = dateText(format.data, calendar, IntlDateKind_Month, context * 45 + width * 15 + name);
            if (text.data == nullptr && name == 14)
                text = dateText(format.data, calendar, IntlDateKind_Month, context * 45 + width * 15 + 7);
            if (text.data == nullptr)
                text = dateText(format.data, calendar, IntlDateKind_Month, (1 - context) * 45 + width * 15 + name);
            prIntlFormattedAppend(out, PrIntlPartKind_Month, text);
            break;
        }
        case 'd': appendNumber(out, PrIntlPartKind_Day, m.date.day, count, numbering); break;
        case 'E':
        case 'c':
        case 'e': {
            uint32_t context = letter == 'c' ? 1 : 0;
            // Widths: abbreviated, narrow, short, wide.
            uint32_t width = count == 4 ? 3 : count == 5 ? 1 : count == 6 ? 2 : 0;
            PrStringView text = dateText(format.data, calendar, IntlDateKind_Day, context * 28 + width * 7 +
                m.date.weekday);
            if (text.data == nullptr)
                text =
                    dateText(format.data, calendar, IntlDateKind_Day, (1 - context) * 28 + width * 7 + m.date.weekday);
            prIntlFormattedAppend(out, PrIntlPartKind_Weekday, text);
            break;
        }
        case 'a':
        case 'b':
        case 'B': appendDayPeriod(format, out, m, letter, count); break;
        case 'h': appendNumber(out, PrIntlPartKind_Hour, m.hour % 12 == 0 ? 12 : m.hour % 12, count, numbering); break;
        case 'H': appendNumber(out, PrIntlPartKind_Hour, m.hour, count, numbering); break;
        case 'K': appendNumber(out, PrIntlPartKind_Hour, m.hour % 12, count, numbering); break;
        case 'k': appendNumber(out, PrIntlPartKind_Hour, m.hour == 0 ? 24 : m.hour, count, numbering); break;
        case 'm': appendNumber(out, PrIntlPartKind_Minute, m.minute, count, numbering); break;
        case 's': appendNumber(out, PrIntlPartKind_Second, m.second, count, numbering); break;
        case 'S': {
            // The fraction's first digits, truncated.
            uint32_t digits = count < 3 ? count : 3;
            uint32_t value = m.millisecond;
            for (uint32_t i = digits; i < 3; ++i)
                value /= 10;
            appendNumber(out, PrIntlPartKind_FractionalSecond, value, digits, numbering);
            break;
        }
        case 'z':
        case 'v':
        case 'V': {
            // A zone of the database has the locale's names, and an offset of the options only its GMT format.
            IntlZoneStyle style = count >= 4 ? IntlZoneStyle_LongSpecific : IntlZoneStyle_ShortSpecific;
            if (letter == 'v')
                style = count >= 4 ? IntlZoneStyle_LongGeneric : IntlZoneStyle_ShortGeneric;
            else if (letter == 'V')
                style = IntlZoneStyle_Location;
            PrTimeZone zone = format.options.timeZone;
            PrTextBuffer name = {};
            // An offset time zone has no name but its offset.
            if (zone < prTimeZoneCount() && intlZoneNameAppend(format.data, format.region, zone, m.time, style, &name))
                prIntlFormattedAppend(out, PrIntlPartKind_TimeZoneName, prTextBufferView(&name));
            else
                appendOffset(format, out, m.offset, count >= 4);
            prTextBufferReset(&name);
            break;
        }
        case 'Z':
        case 'O':
        case 'X':
        case 'x': appendOffset(format, out, m.offset, count >= 4); break;
        default: break;
    }
}

// Appends a moment in `pattern`.
void appendPattern(const IntlDateTimeFormat& format, PrIntlFormatted* out, PrStringView pattern, const Moment& m) {
    eachPart(pattern, [&](char letter, uint32_t count) {
        appendField(format, out, m, letter, count);
    }, [&](PrStringView text) {
        prIntlFormattedAppend(out, PrIntlPartKind_Literal, text);
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// Ranges

// The fields of a moment that an interval pattern's greatest difference names, coarsest first.
enum {
    Difference_Era,
    Difference_Year,
    Difference_Month,
    Difference_Day,
    Difference_DayPeriod,
    Difference_Hour,
    Difference_Minute,
    Difference_Second,
    Difference_Fraction,
    Difference_None,
};
typedef uint8_t Difference;

// Returns the coarsest field of `pattern` in which two moments differ, or Difference_None.
Difference greatestDifference(const IntlDateFields& s, const Moment& a, const Moment& b) {
    if (a.date.era != b.date.era && (s.count[IntlDateField_Era] != 0 || s.count[IntlDateField_Year] != 0))
        return Difference_Era;
    if (a.date.extendedYear != b.date.extendedYear && (s.count[IntlDateField_Year] != 0 || s.count[IntlDateField_Era] != 0))
        return Difference_Year;
    if ((a.date.month != b.date.month || a.date.extendedYear != b.date.extendedYear) && s.count[IntlDateField_Month] != 0)
        return Difference_Month;
    bool sameDay =
        a.date.extendedYear == b.date.extendedYear && a.date.month == b.date.month && a.date.day == b.date.day;
    if (!sameDay && (s.count[IntlDateField_Day] != 0 || s.count[IntlDateField_Weekday] != 0))
        return Difference_Day;
    if (!sameDay && !hasTime(s))
        return Difference_None;
    if ((a.hour < 12) != (b.hour < 12) && s.count[IntlDateField_DayPeriod] != 0)
        return Difference_DayPeriod;
    // A 12-hour clock's hours that differ in their half differ in AM or PM first.
    bool halves = twelveHour(s.letter[IntlDateField_Hour]) && (a.hour < 12) != (b.hour < 12);
    if ((a.hour != b.hour || !sameDay) && s.count[IntlDateField_Hour] != 0)
        return halves ? Difference_DayPeriod : Difference_Hour;
    if (a.minute != b.minute && s.count[IntlDateField_Minute] != 0)
        return Difference_Minute;
    if (a.second != b.second && s.count[IntlDateField_Second] != 0)
        return Difference_Second;
    if (a.millisecond != b.millisecond && s.count[IntlDateField_Fraction] != 0)
        return Difference_Fraction;
    return Difference_None;
}

// Returns the pattern letter of an interval's greatest difference, as kIntlDateIntervalFields has it, for a pattern of
// `s`'s fields, or 0 for a difference that the data names no interval of.
char differenceLetter(Difference d, const IntlDateFields& s) {
    switch (d) {
        case Difference_Era: return 'G';
        case Difference_Year: return 'y';
        case Difference_Month: return 'M';
        case Difference_Day: return 'd';
        case Difference_DayPeriod: return s.letter[IntlDateField_DayPeriod] == 'B' ? 'B' : 'a';
        case Difference_Hour: return twelveHour(s.letter[IntlDateField_Hour]) ? 'h' : 'H';
        case Difference_Minute: return 'm';
        case Difference_Second: return 's';
        default: return 0;
    }
}

// Returns the signature that a format of fields `fields` matches interval skeletons by: a 12-hour clock's AM or PM is
// its hour's, which an interval skeleton does not name apart, and no skeleton of a field of another kind matches.
uint32_t intervalSignature(const IntlDateFields& fields) {
    IntlDateFields s = fields;
    if (s.letter[IntlDateField_DayPeriod] != 'B')
        s.count[IntlDateField_DayPeriod] = 0;
    s.other = false;
    return fieldSignature(s);
}

// Returns the interval skeletons of a format of fields `fields` (IntlDateIntervals).
IntlDateIntervals intervalSkeletons(const IntlDateFields& fields) {
    uint32_t signature = intervalSignature(fields);
    IntlDateIntervals out = {};
    uint32_t first = partitionPoint(0, kIntlDateSkeletonCount, [&](uint32_t k) {
        return kIntlDateSkeletonSignatures[kIntlDateSkeletonsBySignature[k]] < signature;
    });
    for (uint32_t k = first; k < kIntlDateSkeletonCount && out.count != kIntlDateSkeletonCount; ++k) {
        uint32_t i = kIntlDateSkeletonsBySignature[k];
        if (kIntlDateSkeletonSignatures[i] != signature)
            break;
        if (out.count == kIntlDateIntervalSkeletons)
            out.count = kIntlDateSkeletonCount;
        else
            out.skeletons[out.count++] = uint8_t(i);
    }
    return out;
}

// Resolves the format's interval skeletons, of its pattern, whose fields are `fields`, and of its time's
// (IntlDateTimeFormat).
void resolveIntervals(IntlDateTimeFormat* format, const IntlDateFields& fields) {
    format->intervals = intervalSkeletons(fields);
    PrStringView timePattern = prRawStringView(&format->timePattern);
    if (timePattern.size > 0)
        format->timeIntervals = intervalSkeletons(skeletonOf(timePattern));
}

// Returns the locale's interval pattern of a format whose interval skeletons are `intervals`, for a range whose
// greatest difference is `letter`: that of the first skeleton that has one, or the null view.
PrStringView intervalOf(const IntlDateTimeFormat& format, const IntlDateIntervals& intervals, const IntlDateFields& fields,
        char letter) {
    size_t field = prStringFindByte(PrStringView(kIntlDateIntervalFields), letter);
    if (field >= kIntlDateIntervalFieldCount)
        return {};
    uint32_t signature = intervalSignature(fields);
    bool every = intervals.count == kIntlDateSkeletonCount;
    uint32_t count = every ? kIntlDateSkeletonCount : intervals.count;
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t i = every ? k : intervals.skeletons[k];
        if (every && kIntlDateSkeletonSignatures[i] != signature)
            continue;
        PrStringView pattern = dateText(format.data, format.options.calendar, IntlDateKind_Interval,
            i * 16 + uint32_t(field));
        if (pattern.data != nullptr)
            return pattern;
    }
    return {};
}

// Appends a range in an interval pattern: its fields before the first field that repeats are the start's, and the rest
// the end's. A field that only one of the two halves writes is shared, and so is a text between parts of different
// sources.
void appendInterval(const IntlDateTimeFormat& format, PrIntlFormatted* out, PrStringView interval, const Moment& a,
        const Moment& b, const IntlDateFields& want) {
    PrTextBuffer adjusted = {};
    appendAdjusted(&adjusted, interval, want);
    PrStringView pattern = prTextBufferView(&adjusted);
    // The fields of each half of the pattern.
    bool halves[2][IntlDateField_Count] = {};
    bool second = false;
    eachPart(pattern, [&](char letter, uint32_t) {
        uint8_t field = fieldOf(letter);
        if (field < IntlDateField_Count) {
            second = second || halves[0][field];
            halves[second][field] = true;
        }
    }, [](PrStringView) {});
    // The pieces of the pattern, each a field with its source or a text.
    struct Piece {
        PrIntlFormatted value;
        PrIntlPartSource source;
        bool field;
    };
    RawArray<Piece> pieces = {};
    bool seen[IntlDateField_Count] = {};
    second = false;
    eachPart(pattern, [&](char letter, uint32_t count) {
        uint8_t field = fieldOf(letter);
        if (field < IntlDateField_Count) {
            second = second || seen[field];
            seen[field] = true;
        }
        PrIntlPartSource source = second ? PrIntlPartSource_EndRange : PrIntlPartSource_StartRange;
        if (field >= IntlDateField_Count || !halves[!second][field])
            source = PrIntlPartSource_Shared;
        Piece piece = {{}, source, true};
        appendField(format, &piece.value, second ? b : a, letter, count);
        pieces.push(piece);
    }, [&](PrStringView text) {
        Piece piece = {{}, PrIntlPartSource_Shared, false};
        prIntlFormattedAppend(&piece.value, PrIntlPartKind_Literal, text);
        pieces.push(piece);
    });
    for (uint32_t i = 0; i < pieces.count; ++i) {
        Piece& piece = pieces.data[i];
        if (!piece.field) {
            PrIntlPartSource before = PrIntlPartSource_Shared;
            PrIntlPartSource after = PrIntlPartSource_Shared;
            for (uint32_t j = i; j-- > 0;) {
                if (pieces.data[j].field) {
                    before = pieces.data[j].source;
                    break;
                }
            }
            for (uint32_t j = i + 1; j < pieces.count; ++j) {
                if (pieces.data[j].field) {
                    after = pieces.data[j].source;
                    break;
                }
            }
            piece.source = before == after ? before : PrIntlPartSource_Shared;
        }
        prIntlFormattedAppendParts(out, &piece.value, piece.source, PrIntlTimeUnit_None);
        prIntlFormattedReset(&piece.value);
    }
    pieces.reset();
    prTextBufferReset(&adjusted);
}

// Appends a range joined by the locale's fallback: each end written whole in `pattern`, the glue's text shared.
void appendFallback(const IntlDateTimeFormat& format, PrIntlFormatted* out, PrStringView pattern, const Moment& a,
        const Moment& b) {
    PrStringView fallback = dateText(format.data, format.options.calendar, IntlDateKind_IntervalFallback, 0);
    if (fallback.data == nullptr)
        fallback = "{0} – {1}";
    for (size_t i = 0; i < fallback.size; ++i) {
        if (fallback.data[i] == '{' && i + 2 < fallback.size && fallback.data[i + 2] == '}') {
            bool start = fallback.data[i + 1] == '0';
            PrIntlFormatted end = {};
            appendPattern(format, &end, pattern, start ? a : b);
            prIntlFormattedAppendParts(out, &end, start ? PrIntlPartSource_StartRange : PrIntlPartSource_EndRange,
                PrIntlTimeUnit_None);
            prIntlFormattedReset(&end);
            i += 2;
            continue;
        }
        size_t j = i + 1;
        while (j < fallback.size && fallback.data[j] != '{')
            ++j;
        PrIntlFormatted text = {};
        prIntlFormattedAppend(&text, PrIntlPartKind_Literal, PrStringView{fallback.data + i, j - i});
        prIntlFormattedAppendParts(out, &text, PrIntlPartSource_Shared, PrIntlTimeUnit_None);
        prIntlFormattedReset(&text);
        i = j - 1;
    }
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

PrIntlDateTimeFormat* prIntlDateTimeFormatCreate(PrIntlLocale locale, const PrIntlDateTimeFormatOptions* options) {
    PrIntlDateTimeFormat* format = allocZeroed<PrIntlDateTimeFormat>();
    format->locale = locale;
    format->data = intlDataLocale(locale);
    PrLanguage language = PrLanguage_None;
    format->region = localeRegion(locale, &language);
    PrIntlDateTimeFormatOptions& o = format->options;
    o = *options;
    o.calendar = o.calendar == PrCalendar_None ? defaultCalendar(locale) : prIntlCalendarAvailable(o.calendar);
    o.numbering = prIntlNumberingSystem(locale, o.numbering);
    if (o.hourCycle == PrHourCycle_None)
        o.hourCycle = prIntlRegionHourCycles(format->region, language).preferred;
    bool styled = o.dateStyle != PrIntlDateStyle_None || o.timeStyle != PrIntlDateStyle_None;
    if (styled) {
        PrStringView date = {};
        PrStringView time = {};
        if (o.dateStyle != PrIntlDateStyle_None)
            date = dateText(format->data, o.calendar, IntlDateKind_DateFormat, o.dateStyle - 1);
        if (o.timeStyle != PrIntlDateStyle_None)
            time = dateText(format->data, o.calendar, IntlDateKind_TimeFormat, o.timeStyle - 1);
        // A time style in another hour cycle than its pattern's is the pattern's fields in that cycle.
        PrTextBuffer timePattern = {};
        IntlDateFields timeFields = skeletonOf(time);
        if (time.size > 0 && timeFields.count[IntlDateField_Hour] != 0 &&
                cycleOf(timeFields.letter[IntlDateField_Hour]) != o.hourCycle) {
            timeFields.letter[IntlDateField_Hour] = hourLetter(o.hourCycle);
            timeFields.count[IntlDateField_DayPeriod] = 0;
            IntlDateTimeFormat scratch = *format;
            scratch.pattern = {};
            matchPattern(&scratch, timeFields);
            prTextBufferAppend(&timePattern, prRawStringView(&scratch.pattern));
            prRawStringReset(&scratch.pattern);
        } else {
            prTextBufferAppend(&timePattern, time);
        }
        PrTextBuffer pattern = {};
        if (date.size > 0 && time.size > 0) {
            PrStringView glue = glueOf(format->data, o.calendar, o.dateStyle - 1);
            appendJoined(&pattern, glue, date, prTextBufferView(&timePattern));
            format->datePattern = prRawStringCopy(date);
            format->timePattern = prRawStringCopy(prTextBufferView(&timePattern));
            format->glue = prRawStringCopy(glue);
        } else {
            prTextBufferAppend(&pattern, date.size > 0 ? date : prTextBufferView(&timePattern));
        }
        format->pattern = prRawStringCopy(prTextBufferView(&pattern));
        prTextBufferReset(&pattern);
        prTextBufferReset(&timePattern);
        IntlDateFields fields = skeletonOf(prRawStringView(&format->pattern));
        o.hourCycle =
            fields.count[IntlDateField_Hour] != 0 ? cycleOf(fields.letter[IntlDateField_Hour]) : PrHourCycle_None;
        resolveIntervals(format, fields);
        return format;
    }
    IntlDateFields want = requested(o);
    bool any = false;
    for (uint32_t f = 0; f < IntlDateField_Count; ++f)
        any = any || want.count[f] != 0;
    if (!any) {
        setField(&want, IntlDateField_Year, 'y', 1);
        setField(&want, IntlDateField_Month, 'M', 1);
        setField(&want, IntlDateField_Day, 'd', 1);
    }
    matchPattern(format, want);
    IntlDateFields fields = skeletonOf(prRawStringView(&format->pattern));
    resolveFields(&o, fields);
    resolveIntervals(format, fields);
    return format;
}

void prIntlDateTimeFormatDestroy(PrIntlDateTimeFormat* PR_NULLABLE format) {
    if (format == nullptr)
        return;
    prRawStringReset(&format->pattern);
    prRawStringReset(&format->datePattern);
    prRawStringReset(&format->timePattern);
    prRawStringReset(&format->glue);
    prMemoryFree(format);
}

PrIntlLocale prIntlDateTimeFormatLocale(const PrIntlDateTimeFormat* format) {
    return format->locale;
}

const PrIntlDateTimeFormatOptions* prIntlDateTimeFormatOptions(const PrIntlDateTimeFormat* format) {
    return &format->options;
}

PrStringView prIntlDateTimeFormatPattern(const PrIntlDateTimeFormat* format) {
    return prRawStringView(&format->pattern);
}

void prIntlDateTimeFormatAppend(const PrIntlDateTimeFormat* format, double time, PrIntlFormatted* out) {
    appendPattern(*format, out, prRawStringView(&format->pattern), momentOf(*format, time));
}

void prIntlDateTimeFormatAppendRange(const PrIntlDateTimeFormat* format, double start, double end, PrIntlFormatted* out) {
    Moment a = momentOf(*format, start);
    Moment b = momentOf(*format, end);
    PrStringView pattern = prRawStringView(&format->pattern);
    IntlDateFields fields = skeletonOf(pattern);
    Difference difference = greatestDifference(fields, a, b);
    if (difference == Difference_None) {
        PrIntlFormatted whole = {};
        appendPattern(*format, &whole, pattern, a);
        prIntlFormattedAppendParts(out, &whole, PrIntlPartSource_Shared, PrIntlTimeUnit_None);
        prIntlFormattedReset(&whole);
        return;
    }
    // A pattern that joins a date and a time shares the date where only the time differs, and the time's interval
    // writes the rest.
    PrStringView timePattern = prRawStringView(&format->timePattern);
    if (timePattern.size > 0 && difference >= Difference_DayPeriod) {
        IntlDateFields timeFields = skeletonOf(timePattern);
        PrStringView interval =
            intervalOf(*format, format->timeIntervals, timeFields, differenceLetter(difference, timeFields));
        if (interval.data != nullptr) {
            PrStringView glue = prRawStringView(&format->glue);
            for (size_t i = 0; i < glue.size; ++i) {
                if (glue.data[i] == '{' && i + 2 < glue.size && glue.data[i + 2] == '}') {
                    if (glue.data[i + 1] == '1') {
                        PrIntlFormatted date = {};
                        appendPattern(*format, &date, prRawStringView(&format->datePattern), a);
                        prIntlFormattedAppendParts(out, &date, PrIntlPartSource_Shared, PrIntlTimeUnit_None);
                        prIntlFormattedReset(&date);
                    } else {
                        appendInterval(*format, out, interval, a, b, timeFields);
                    }
                    i += 2;
                    continue;
                }
                size_t j = i + 1;
                while (j < glue.size && glue.data[j] != '{')
                    ++j;
                PrIntlFormatted text = {};
                eachPart(PrStringView{glue.data + i, j - i}, [](char, uint32_t) {}, [&](PrStringView literal) {
                    prIntlFormattedAppend(&text, PrIntlPartKind_Literal, literal);
                });
                prIntlFormattedAppendParts(out, &text, PrIntlPartSource_Shared, PrIntlTimeUnit_None);
                prIntlFormattedReset(&text);
                i = j - 1;
            }
            return;
        }
    }
    char letter = differenceLetter(difference, fields);
    PrStringView interval = {};
    if (letter != 0 && prRawStringView(&format->timePattern).size == 0)
        interval = intervalOf(*format, format->intervals, fields, letter);
    if (interval.data != nullptr)
        appendInterval(*format, out, interval, a, b, fields);
    else
        appendFallback(*format, out, pattern, a, b);
}
