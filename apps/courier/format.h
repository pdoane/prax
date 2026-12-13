// Courier's formats: dates, times and counts in the user's locale, and the addresses and fields of messages as the
// interface shows them.

#pragma once

#include "apps/courier/courier.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

// Returns the mailboxes in the address list `value`, formatted for display with `show` (prMimeHeaderAppendShown).
String shownAddresses(PrStringView value, PrMimeAddressShow show);

// Returns the address of the first mailbox in the address list `value`, or empty.
String firstAddress(PrStringView value);

// Returns `number` with its digits grouped as the locale groups them, as in "98,214".
String grouped(const Courier& c, uint64_t number);

// Returns `time` on the clock of the zone that times are shown in.
PrDateTime localTime(const Courier& c, PrTimeSystem time);

// Destroys the formats, leaving them null.
void destroyFormats(Formats& f);

// Returns `time` written in `format`.
String formatted(const PrIntlDateTimeFormat* format, PrTimeSystem time);

// Formats a date for the message list: the time for today's messages, the month and day for this year's, and the whole
// date otherwise, each as the locale writes it. `today` is now on the local clock.
String shortDate(const Courier& c, const PrDateTime& date, const PrDateTime& today);

// Formats a date for the reader's header: the date and time in full, as the locale writes them.
String fullDate(const Courier& c, const PrDateTime& date);

// Returns the value of `part`'s field `name`, with its encoded words decoded (RFC 2047).
String decodedField(const PrMimePart& part, PrStringView name);

// Returns the decoded subject of the message `bytes`.
String subjectOf(PrByteView bytes);

// Returns the subject that a message shows: its own, or what says that it has none, or that it cannot be read.
PrStringView subjectShown(const PrMailSummary& message);

// Returns `address` in lowercase, as the profile lists trusted senders.
String lowercase(PrStringView address);

// Sets the formats of dates, times and counts to the user's: in the locale of the first of the app's languages that has
// one, or en-US, and in the system's time zone, or UTC where the app names none of the database's. The owner calls this
// again for each LocaleChanged and TimeZoneChanged event.
void readLocale(Courier& c);

} // namespace courier

PR_ASSUME_NONNULL_END
