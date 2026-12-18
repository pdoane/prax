// The pages of dates: the moment now in the locale's patterns and calendars, ranges of moments, and relative times.

#include "examples/intl_features/pages_dates.h"

#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/intl_calendar.h"
#include "pr/text_buffer.h"
#include "pr/time.h"

#include "examples/intl_features/theme.h"

namespace intl_features {

namespace {

constexpr PrStringView kStyles[] = {"None", "Full", "Long", "Medium", "Short"};
constexpr PrStringView kHourCycles[] = {"Locale's", "h11", "h12", "h23", "h24"};

// Returns now, as a time value: milliseconds since 1970.
double now(const Features& f) {
    return prTimeSystemToUnixMilliseconds(prClockSystemNow(f.clock));
}

// Returns the options of the Dates page: in the local zone, with the styles or the fields that it chose.
PrIntlDateTimeFormatOptions dateOptions(const Features& f) {
    PrIntlDateTimeFormatOptions options = {};
    options.calendar = f.calendar;
    options.hourCycle = PrHourCycle(f.hourCycle);
    options.timeZone = f.localZone;
    if (!f.byFields) {
        options.dateStyle = PrIntlDateStyle(f.dateStyle);
        options.timeStyle = PrIntlDateStyle(f.timeStyle);
        return options;
    }
    options.weekday = PrIntlDateText(f.weekday);
    options.year = PrIntlDateNumeric_Numeric;
    options.month = PrIntlDateMonth(f.month + PrIntlDateMonth_Numeric);
    options.day = PrIntlDateNumeric_Numeric;
    if (f.hourField != 0) {
        options.hour = PrIntlDateNumeric(f.hourField);
        options.minute = PrIntlDateNumeric_TwoDigit;
    }
    options.timeZoneName = PrIntlDateZoneName(f.zoneName);
    return options;
}

// Writes `time` as `format` formats it, large, with its parts.
void formatDate(UiBuilder& ui, PrLayoutNode parent, const PrIntlDateTimeFormat* format, double time) {
    PrIntlFormatted out = {};
    prIntlDateTimeFormatAppend(format, time, &out);
    formatted(ui, parent, out, PartColors_ByKind);
    prIntlFormattedReset(&out);
}

// Chips of the available calendars, and of the locale's own, which set `*calendar` to the one that is pressed.
void calendarChips(UiBuilder& ui, PrLayoutNode parent, PrCalendar* calendar) {
    UiElement chips = ui.div(parent).flexRow().flexWrap().gap(6);
    if (chip(ui, chips, 1, "Locale's", *calendar == PrCalendar_None))
        *calendar = PrCalendar_None;
    for (uint32_t c = PrCalendar_None + 1; c < PrCalendar_Count; ++c) {
        if (!prIntlCalendarIsAvailable(PrCalendar(c)))
            continue;
        if (chip(ui, chips, c + 1, prCalendarType(PrCalendar(c)), *calendar == c))
            *calendar = PrCalendar(c);
    }
}

} // namespace

void pageDates(Features& f, UiBuilder& ui, PrLayoutNode page) {
    UiElement options = section(ui, page, "Options");
    UiElement mode = row(ui, options);
    check(ui, mode, "Choose the fields", &f.byFields);
    if (!f.byFields) {
        UiElement date = row(ui, options);
        ui.div(date).textSm().textColor(kTextDim).text("Date");
        segmented(ui, date, kStyles, countOf(kStyles), &f.dateStyle);
        UiElement time = row(ui, options);
        ui.div(time).textSm().textColor(kTextDim).text("Time");
        segmented(ui, time, kStyles, countOf(kStyles), &f.timeStyle);
    } else {
        static const PrStringView kTexts[] = {"None", "Narrow", "Short", "Long"};
        static const PrStringView kMonths[] = {"Numeric", "2-digit", "Narrow", "Short", "Long"};
        static const PrStringView kHours[] = {"None", "Numeric", "2-digit"};
        static const PrStringView kZones[] = {
            "None", "Short", "Long", "Short offset", "Long offset", "Short generic",
            "Long generic",
        };
        UiElement weekday = row(ui, options);
        ui.div(weekday).textSm().textColor(kTextDim).text("Weekday");
        segmented(ui, weekday, kTexts, countOf(kTexts), &f.weekday);
        UiElement month = row(ui, options);
        ui.div(month).textSm().textColor(kTextDim).text("Month");
        segmented(ui, month, kMonths, countOf(kMonths), &f.month);
        UiElement hour = row(ui, options);
        ui.div(hour).textSm().textColor(kTextDim).text("Hour");
        segmented(ui, hour, kHours, countOf(kHours), &f.hourField);
        UiElement zone = row(ui, options);
        ui.div(zone).textSm().textColor(kTextDim).text("Zone");
        segmented(ui, zone, kZones, countOf(kZones), &f.zoneName);
        note(ui, options, "The year and the day are always written. The locale's skeletons choose the pattern of the "
            "fields, which the format matches as UTS #35 does.");
    }
    UiElement cycles = row(ui, options);
    ui.div(cycles).textSm().textColor(kTextDim).text("Hour cycle");
    segmented(ui, cycles, kHourCycles, countOf(kHourCycles), &f.hourCycle);
    calendarChips(ui, options, &f.calendar);

    PrIntlDateTimeFormatOptions o = dateOptions(f);
    PrIntlDateTimeFormat* dates = prIntlDateTimeFormatCreate(f.locale, &o);
    UiElement result = section(ui, page, "Now");
    formatDate(ui, result, dates, now(f));
    const PrIntlDateTimeFormatOptions& resolved = *prIntlDateTimeFormatOptions(dates);
    fact(ui, result, "Pattern", prIntlDateTimeFormatPattern(dates));
    fact(ui, result, "Calendar", prCalendarType(resolved.calendar));
    fact(ui, result, "Numbering system", prNumberingSystemType(resolved.numbering));
    fact(ui, result, "Hour cycle", resolved.hourCycle != PrHourCycle_None ? kHourCycles[resolved.hourCycle] : "");
    fact(ui, result, "Time zone", prTimeZoneName(f.localZone));
    prIntlDateTimeFormatDestroy(dates);
    note(ui, result, "A calendar that the engine does not compute, as the Chinese, formats as the Gregorian calendar, "
        "and the Umm al-Qura calendar as the civil Islamic calendar.");
}

void pageDateRanges(Features& f, UiBuilder& ui, PrLayoutNode page) {
    static const PrStringView kSpans[] = {"10 minutes", "1 hour", "1 day", "1 month", "1 year"};
    static const double kMilliseconds[] = {6e5, 3.6e6, 8.64e7, 31 * 8.64e7, 365 * 8.64e7};
    UiElement options = section(ui, page, "Options");
    UiElement span = row(ui, options);
    ui.div(span).textSm().textColor(kTextDim).text("To");
    segmented(ui, span, kSpans, countOf(kSpans), &f.rangeSpan);
    UiElement date = row(ui, options);
    ui.div(date).textSm().textColor(kTextDim).text("Date");
    segmented(ui, date, kStyles, countOf(kStyles), &f.rangeDateStyle);
    UiElement time = row(ui, options);
    ui.div(time).textSm().textColor(kTextDim).text("Time");
    segmented(ui, time, kStyles, countOf(kStyles), &f.rangeTimeStyle);

    PrIntlDateTimeFormatOptions o = {};
    o.timeZone = f.localZone;
    o.dateStyle = PrIntlDateStyle(f.rangeDateStyle);
    o.timeStyle = PrIntlDateStyle(f.rangeTimeStyle);
    PrIntlDateTimeFormat* dates = prIntlDateTimeFormatCreate(f.locale, &o);
    UiElement result = section(ui, page, "From now");
    double start = now(f);
    PrIntlFormatted out = {};
    prIntlDateTimeFormatAppendRange(dates, start, start + kMilliseconds[f.rangeSpan], &out);
    formatted(ui, result, out, PartColors_BySource);
    prIntlFormattedReset(&out);
    prIntlDateTimeFormatDestroy(dates);
    note(ui, result, "The fields that both ends write alike are written once, and the rest in the locale's pattern of "
        "the interval, by the largest field that differs. Ends that differ in a field that the pattern does not write "
        "are one moment.");
}

void pageRelativeTimes(Features& f, UiBuilder& ui, PrLayoutNode page) {
    static const PrStringView kUnits[] = {"Year", "Quarter", "Month", "Week", "Day", "Hour", "Minute", "Second"};
    static const PrStringView kRelativeStyles[] = {"Long", "Short", "Narrow"};
    static const PrStringView kNumerics[] = {"Always", "Auto"};
    UiElement input = section(ui, page, "Relative time");
    textField(ui, input, "relative-value", "Number", f.relativeValue);
    uint32_t unit = f.relativeUnit - PrIntlTimeUnit_Year;
    segmented(ui, input, kUnits, countOf(kUnits), &unit);
    f.relativeUnit = unit + PrIntlTimeUnit_Year;
    UiElement choices = row(ui, input);
    segmented(ui, choices, kRelativeStyles, countOf(kRelativeStyles), &f.relativeStyle);
    segmented(ui, choices, kNumerics, countOf(kNumerics), &f.relativeNumeric);

    PrIntlRelativeTimeFormatOptions o = {
        .numbering = numberOptions(f).numbering,
        .style = PrIntlRelativeStyle(f.relativeStyle),
        .numeric = PrIntlRelativeNumeric(f.relativeNumeric),
    };
    PrIntlRelativeTimeFormat* times = prIntlRelativeTimeFormatCreate(f.locale, &o);
    UiElement result = section(ui, page, "Formatted");
    PrIntlNumber number = prIntlNumberFromString(f.relativeValue);
    PrStringView text = f.relativeValue;
    double value = prF64Parse(text.data, text.size);
    if (number.kind == PrIntlNumberKind_Finite) {
        PrIntlFormatted out = {};
        prIntlRelativeTimeFormatAppend(times, value, PrIntlTimeUnit(f.relativeUnit), &out);
        formatted(ui, result, out, PartColors_ByKind);
        prIntlFormattedReset(&out);
    } else {
        note(ui, result, "A relative time is a finite number.");
    }
    prIntlNumberReset(&number);

    UiElement near = section(ui, page, "Near now");
    for (int32_t offset = -2; offset <= 2; ++offset) {
        PrIntlFormatted out = {};
        prIntlRelativeTimeFormatAppend(times, double(offset), PrIntlTimeUnit(f.relativeUnit), &out);
        fact(ui, near, format("{}", offset), prTextBufferView(&out.text));
        prIntlFormattedReset(&out);
    }
    note(ui, near, "With numeric auto, a locale writes its phrase of a time near now where it has one, as "
        "\"yesterday\", and the number where it has none.");
    prIntlRelativeTimeFormatDestroy(times);
}

void pageDurations(Features& f, UiBuilder& ui, PrLayoutNode page) {
    static const PrStringView kLabels[] = {"Days", "Hours", "Minutes", "Seconds", "Milliseconds"};
    static const PrStringView kNames[] = {
        "duration-days", "duration-hours", "duration-minutes", "duration-seconds",
        "duration-milliseconds",
    };
    static const PrStringView kDurationStyles[] = {"Long", "Short", "Narrow", "Digital"};
    UiElement input = section(ui, page, "Duration");
    UiElement fields = row(ui, input);
    for (uint32_t i = 0; i < countOf(kLabels); ++i)
        textField(ui, fields, kNames[i], kLabels[i], f.durationParts[i]);
    segmented(ui, input, kDurationStyles, countOf(kDurationStyles), &f.durationStyle);
    PrIntlDuration duration = {};
    for (uint32_t i = 0; i < countOf(kLabels); ++i) {
        PrStringView text = f.durationParts[i];
        duration.values[PrIntlDurationUnit_Days + i] = text.size > 0 ? prF64Parse(text.data, text.size) : 0;
    }
    UiElement result = section(ui, page, "Formatted");
    if (!prIntlDurationIsValid(&duration)) {
        note(ui, result, "A duration is integers of one sign, short of 2^53 seconds.");
        return;
    }
    // Each style resolves its units' options as ECMA-402's GetDurationUnitOptions does with no options of units: the
    // style's lengths, and a digital style's clock with its subseconds as the clock's fraction.
    auto optionsOf = [&](uint32_t style) {
        PrIntlDurationFormatOptions options = {
            .numbering = numberOptions(f).numbering,
            .style = PrIntlDurationStyle(style),
            .fractionalDigits = -1,
        };
        for (uint32_t u = 0; u < PrIntlDurationUnit_Count; ++u) {
            bool clock = u >= PrIntlDurationUnit_Hours && u <= PrIntlDurationUnit_Seconds;
            PrIntlDurationUnitStyle unitStyle = PrIntlDurationUnitStyle(style);
            PrIntlDurationDisplay display = PrIntlDurationDisplay_Auto;
            if (style == PrIntlDurationStyle_Digital) {
                unitStyle = PrIntlDurationUnitStyle_Short;
                if (clock) {
                    unitStyle = PrIntlDurationUnitStyle_TwoDigit;
                    if (u == PrIntlDurationUnit_Hours)
                        unitStyle = PrIntlDurationUnitStyle_Numeric;
                    display = PrIntlDurationDisplay_Always;
                } else if (u > PrIntlDurationUnit_Seconds) {
                    unitStyle = PrIntlDurationUnitStyle_Fractional;
                }
            }
            options.units[u] = PrIntlDurationUnitOptions{.style = unitStyle, .display = display};
        }
        return options;
    };
    auto write = [&](uint32_t style, PrIntlFormatted* out) {
        PrIntlDurationFormatOptions options = optionsOf(style);
        PrIntlDurationFormat* durations = prIntlDurationFormatCreate(f.locale, &options);
        prIntlDurationFormatAppend(durations, &duration, out);
        prIntlDurationFormatDestroy(durations);
    };
    PrIntlFormatted out = {};
    write(f.durationStyle, &out);
    formatted(ui, result, out, PartColors_ByKind);
    prIntlFormattedReset(&out);
    UiElement every = section(ui, page, "Every style");
    for (uint32_t style = 0; style < countOf(kDurationStyles); ++style) {
        PrIntlFormatted each = {};
        write(style, &each);
        fact(ui, every, kDurationStyles[style], prTextBufferView(&each.text));
        prIntlFormattedReset(&each);
    }
}

} // namespace intl_features
