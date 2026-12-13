#include "pr/imap_response.h"
#include "pr/string.h"

#include "tools/harness/test.h"

extern "C" int prTestImapCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

String ranges(PrStringView set) {
    String out;
    uint32_t first = 0;
    uint32_t last = 0;
    while (prImapSetNext(&set, &first, &last)) {
        if (!out.isEmpty())
            out.append(' ');
        out.append(format("{}-{}", first, last));
    }
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a set reads its ranges, the lower first, with * as the largest number") {
    CHECK(ranges("1:3,7,9:*") == "1-3 7-7 9-4294967295");
    CHECK(ranges("5:2") == "2-5");
    CHECK(ranges("") == "");
    CHECK(ranges("x") == "");
}

TEST_CASE("an internal date reads its day, its time and its zone") {
    PrDateTime date = {};
    REQUIRE(prImapDateTimeParse("17-Jul-1996 02:44:25 -0700", &date));
    CHECK(date.year == 1996);
    CHECK(date.month == 7);
    CHECK(date.day == 17);
    CHECK(date.hour == 2);
    CHECK(date.second == 25);
    CHECK(date.offset == -7 * 3600);
    CHECK(date.weekday == PrDateTimeWeekday_Wednesday);
    REQUIRE(prImapDateTimeParse(" 1-Feb-2026 23:00:00 +0530", &date));
    CHECK(date.day == 1);
    CHECK(date.offset == 5 * 3600 + 30 * 60);
    CHECK(!prImapDateTimeParse("31-Feb-2026 00:00:00 +0000", &date));
    CHECK(!prImapDateTimeParse("17-Jul-1996 02:44:25", &date));
}

TEST_CASE("mailbox names decode from modified UTF-7, and encode back to it") {
    auto decoded = [](PrStringView name) {
        PrTextBuffer out = {};
        prImapMailboxNameDecode(name, &out);
        String text = prTextBufferView(&out);
        prTextBufferReset(&out);
        return text;
    };
    auto encoded = [](PrStringView name) {
        PrTextBuffer out = {};
        prImapMailboxNameEncode(name, &out);
        String text = prTextBufferView(&out);
        prTextBufferReset(&out);
        return text;
    };
    // The example from RFC 3501 section 5.1.3.
    CHECK(decoded("~peter/mail/&U,BTFw-/&ZeVnLIqe-") ==
        "~peter/mail/\xE5\x8F\xB0\xE5\x8C\x97/\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E");
    CHECK(encoded("~peter/mail/\xE5\x8F\xB0\xE5\x8C\x97/\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E") ==
        "~peter/mail/&U,BTFw-/&ZeVnLIqe-");
    CHECK(decoded("[Gmail]/Sent Mail") == "[Gmail]/Sent Mail");
    CHECK(decoded("Tom &- Jerry") == "Tom & Jerry");
    CHECK(encoded("Tom & Jerry") == "Tom &- Jerry");
    CHECK(decoded("Caf&AOk-") == "Caf\xC3\xA9");
    // A code point beyond the Basic Multilingual Plane is a surrogate pair, and a lone surrogate decodes as U+FFFD.
    CHECK(decoded(encoded("mail \xF0\x9F\x93\xAC").view()) == "mail \xF0\x9F\x93\xAC");
    CHECK(decoded("&2D0-") == "\xEF\xBF\xBD");
    // A run that is not valid modified base64, or that is not terminated, is kept unchanged.
    CHECK(decoded("&a!b-") == "&a!b-");
    CHECK(decoded("open &abc") == "open &abc");
    CHECK(decoded("a&b&c&d") == "a&b&c&d");
    CHECK(decoded("&U,BTFw-&x") == "\xE5\x8F\xB0\xE5\x8C\x97&x");
    // A name of nothing but ampersands decodes in one pass over it.
    String ampersands;
    for (uint32_t i = 0; i < 65535; ++i)
        ampersands.append('&');
    CHECK(decoded(ampersands.view()) == ampersands);
}

TEST_CASE("imap's public headers compile as C") {
    CHECK(prTestImapCApi() == 0);
}
