// Courier's formats: dates, times and counts in the user's locale, and the addresses and fields of messages as the
// interface shows them.

#include "apps/courier/format.h"

#include "pr/ascii.h"
#include "pr/date_time.h"
#include "pr/locale_id.h"
#include "pr/locale_preferences.h"
#include "pr/mime_header.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/time.h"

#include "apps/courier/reader.h"

namespace courier {

String shownAddresses(PrStringView value, PrMimeAddressShow show) {
    PrTextBuffer out = {};
    prMimeHeaderAppendShown(value, show, &out);
    String shown(prTextBufferView(&out));
    prTextBufferReset(&out);
    return shown;
}

String firstAddress(PrStringView value) {
    PrTextBuffer out = {};
    prMimeHeaderFirstAddress(value, &out);
    String address(prTextBufferView(&out));
    prTextBufferReset(&out);
    return address;
}

String grouped(const Courier& c, uint64_t number) {
    PrIntlFormatted out = {};
    prIntlNumberFormatAppendDouble(c.formats.count, double(number), &out);
    String text = prTextBufferView(&out.text);
    prIntlFormattedReset(&out);
    return text;
}

PrDateTime localTime(const Courier& c, PrTimeSystem time) {
    return prDateTimeFromSystem(time, prTimeZoneOffsetSeconds(c.formats.zone, prTimeSystemToUnixSeconds(time)));
}

void destroyFormats(Formats& f) {
    PrIntlDateTimeFormat** formats[] = {&f.time, &f.seconds, &f.day, &f.date, &f.full};
    for (PrIntlDateTimeFormat** format : formats) {
        prIntlDateTimeFormatDestroy(*format);
        *format = nullptr;
    }
    prIntlNumberFormatDestroy(f.count);
    f.count = nullptr;
}

String formatted(const PrIntlDateTimeFormat* format, PrTimeSystem time) {
    PrIntlFormatted out = {};
    prIntlDateTimeFormatAppend(format, prTimeSystemToUnixMilliseconds(time), &out);
    String text = prTextBufferView(&out.text);
    prIntlFormattedReset(&out);
    return text;
}

String shortDate(const Courier& c, const PrDateTime& date, const PrDateTime& today) {
    if (date.month == 0)
        return "";
    PrTimeSystem time = prDateTimeToSystem(date);
    PrDateTime local = localTime(c, time);
    if (local.year == today.year && local.month == today.month && local.day == today.day)
        return formatted(c.formats.time, time);
    return formatted(local.year == today.year ? c.formats.day : c.formats.date, time);
}

String fullDate(const Courier& c, const PrDateTime& date) {
    return date.month != 0 ? formatted(c.formats.full, prDateTimeToSystem(date)) : String();
}

String decodedField(const PrMimePart& part, PrStringView name) {
    PrTextBuffer text = {};
    prMimeHeaderDecodeText(prMimePartField(&part, name), &text);
    String out = prTextBufferView(&text);
    prTextBufferReset(&text);
    return out;
}

String subjectOf(PrByteView bytes) {
    PrMimeMessage* message = prMimeMessageCreate(prStringFromBytes(bytes));
    String subject = decodedField(prMimeMessageParts(message)[0], "subject");
    prMimeMessageDestroy(message);
    return subject;
}

PrStringView subjectShown(const PrMailSummary& message) {
    if (message.unreadable)
        return "(this message could not be read)";
    return message.subject.isEmpty() ? PrStringView("(no subject)") : message.subject;
}

String lowercase(PrStringView address) {
    String lower;
    for (char c : address)
        lower.append(prAsciiLower(c));
    return lower;
}

void readLocale(Courier& c) {
    Formats& f = c.formats;
    // The user's languages, canonical, and the preferences that the first of them carries, such as its hour cycle.
    PrTextBuffer platform = {};
    PrTextBuffer zoneName = {};
    if (c.app != nullptr) {
        prAppLanguages(c.app, &platform);
        prAppTimeZone(c.app, &zoneName);
    }
    PrTextBuffer languages = {};
    prLocaleIdListCanonicalize(prTextBufferView(&platform), &languages);
    PrStringView list = prTextBufferView(&languages);
    PrStringView first = prStringHead(list, prStringFindByte(list, ','));
    PrLocalePreferences preferences = prLocalePreferencesFromId(first);
    f.locale = prIntlDefaultLocale(list);
    PrTimeZone zone = prTimeZoneFromName(prTextBufferView(&zoneName), nullptr);
    f.zone = zone != kPrTimeZoneMissing ? zone : PrTimeZone(PrTimeZone_UTC);
    prTextBufferReset(&languages);
    prTextBufferReset(&zoneName);
    prTextBufferReset(&platform);

    destroyFormats(f);
    PrIntlDateTimeFormatOptions base = {
        .calendar = preferences.calendar,
        .numbering = preferences.numbering,
        .hourCycle = preferences.hourCycle,
        .timeZone = f.zone,
    };
    PrIntlDateTimeFormatOptions time = base;
    time.hour = PrIntlDateNumeric_Numeric;
    time.minute = PrIntlDateNumeric_TwoDigit;
    f.time = prIntlDateTimeFormatCreate(f.locale, &time);
    time.second = PrIntlDateNumeric_TwoDigit;
    f.seconds = prIntlDateTimeFormatCreate(f.locale, &time);
    PrIntlDateTimeFormatOptions day = base;
    day.month = PrIntlDateMonth_Short;
    day.day = PrIntlDateNumeric_Numeric;
    f.day = prIntlDateTimeFormatCreate(f.locale, &day);
    day.year = PrIntlDateNumeric_Numeric;
    f.date = prIntlDateTimeFormatCreate(f.locale, &day);
    PrIntlDateTimeFormatOptions full = base;
    full.dateStyle = PrIntlDateStyle_Full;
    full.timeStyle = PrIntlDateStyle_Short;
    f.full = prIntlDateTimeFormatCreate(f.locale, &full);
    PrIntlNumberFormatOptions count = prIntlNumberFormatOptionsDefault();
    count.numbering = preferences.numbering;
    f.count = prIntlNumberFormatCreate(f.locale, &count);
}

} // namespace courier
