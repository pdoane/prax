#include "pr/array.h"
#include "pr/string.h"
#include "pr/time_zone.h"

#include "apps/browser/history.h"

#include "tools/harness/test.h"

using namespace browser;

namespace {

// Returns the system time `milliseconds` after the Unix epoch.
PrTimeSystem at(double milliseconds) {
    return prTimeSystemFromUnixMilliseconds(milliseconds);
}

// Returns the visit of `url`, titled `title`, at `milliseconds` after the Unix epoch.
Visit visit(const char* url, const char* title, double milliseconds) {
    return Visit{.url = url, .title = title, .time = at(milliseconds)};
}

} // namespace

TEST_CASE("the history keeps a URL's most recent visit, the most recent last, and no blank tab") {
    Array<Visit> history;
    historyRecord(&history, "https://a.example/", "A", at(1000));
    historyRecord(&history, "https://b.example/", "", at(2000));
    historyRecord(&history, "about:blank", "", at(2500));
    historyRecord(&history, "", "", at(2600));
    historyRecord(&history, "https://a.example/", "A again", at(3000));
    REQUIRE(history.count() == 2);
    CHECK(history[0].url == "https://b.example/");
    CHECK(history[1].url == "https://a.example/");
    CHECK(history[1].title == "A again");
    CHECK(history[1].time.ticks == at(3000).ticks);

    // A title that comes once the page loads names the visit, and an empty one leaves it.
    CHECK(historySetTitle(&history, "https://b.example/", "B"));
    CHECK_FALSE(historySetTitle(&history, "https://b.example/", "B"));
    CHECK_FALSE(historySetTitle(&history, "https://b.example/", ""));
    CHECK_FALSE(historySetTitle(&history, "https://c.example/", "C"));
    CHECK(history[0].title == "B");
    CHECK(history[0].time.ticks == at(2000).ticks);

    CHECK(historyRemove(&history, "https://b.example/"));
    CHECK_FALSE(historyRemove(&history, "https://b.example/"));
    REQUIRE(history.count() == 1);
    CHECK(history[0].url == "https://a.example/");
}

TEST_CASE("the history forgets its oldest visit past its limit") {
    Array<Visit> history;
    for (uint32_t i = 0; i < kHistoryMaxVisits; ++i)
        history.push(Visit{.url = format("https://example.com/{}", i), .time = at(double(i))});
    historyRecord(&history, "https://example.com/new", "", at(double(kHistoryMaxVisits)));
    REQUIRE(history.count() == kHistoryMaxVisits);
    CHECK(history[0].url == "https://example.com/1");
    CHECK(history[kHistoryMaxVisits - 1].url == "https://example.com/new");
}

TEST_CASE("a search finds visits by URL or title, ignoring case, the most recent first") {
    Array<Visit> history;
    history.push(visit("https://news.example/", "Morning News", 1));
    history.push(visit("https://shop.example/", "Shop", 2));
    history.push(visit("https://example.com/news", "", 3));
    CHECK(historySearch(history, "NEWS") == Array<uint32_t>({2u, 0u}));
    CHECK(historySearch(history, "") == Array<uint32_t>({2u, 1u, 0u}));
    CHECK(historySearch(history, "missing").isEmpty());
}

TEST_CASE("a day is headed by its name near today, and by its weekday and date further back") {
    CHECK(historyDayLabel(20468, 20468) == "Today");
    CHECK(historyDayLabel(20467, 20468) == "Yesterday");
    CHECK(historyDayLabel(20468, 20470) == "Thursday, January 15, 2026");
    CHECK(historyDayLabel(0, 20468) == "Thursday, January 1, 1970");
    CHECK(historyDayLabel(-1, 20468) == "Wednesday, December 31, 1969");
    // 2024-02-29, a leap day, and the day after it.
    CHECK(historyDayLabel(19782, 20468) == "Thursday, February 29, 2024");
    CHECK(historyDayLabel(19783, 20468) == "Friday, March 1, 2024");
}

TEST_CASE("a visit's time of day is local, on a 24-hour clock") {
    PrTimeSystem time = at(1768519800000.0);  // 2026-01-15 at 23:30 UTC
    CHECK(historyTimeLabel(time, prTimeZoneFromOffset(0)) == "23:30");
    CHECK(historyTimeLabel(time, prTimeZoneFromOffset(2 * 60)) == "01:30");
    CHECK(historyTimeLabel(time, prTimeZoneFromOffset(-5 * 60 - 30)) == "18:00");
}

TEST_CASE("the history survives being written and read back, and text that is not an array is refused") {
    Array<Visit> history;
    history.push(visit("https://example.com/", "Example", 1768478400000.5));
    history.push(visit("https://untitled.example/", "", 1768478500000));
    history.push(visit("https://example.com/?q=\"x\"", "Quotes \" and \\ and \xe2\x9c\x93", 1768478600000));
    Array<Visit> read;
    REQUIRE(historyParse(historyText(history), &read));
    REQUIRE(read.count() == history.count());
    for (uint32_t i = 0; i < history.count(); ++i) {
        CHECK(read[i].url == history[i].url);
        CHECK(read[i].title == history[i].title);
        CHECK(read[i].time.ticks == history[i].time.ticks);
    }

    // An entry without a URL is skipped, and a member of another type reads as missing.
    CHECK(historyParse(R"([{"title":"no url"},{"url":7},3,{"url":"https://a.example/","title":5,"time":"x"}])", &read));
    REQUIRE(read.count() == 1);
    CHECK(read[0].url == "https://a.example/");
    CHECK(read[0].title == "");
    CHECK(read[0].time.ticks == 0);

    Array<Visit> unchanged;
    unchanged.push(visit("https://kept.example/", "kept", 1));
    CHECK_FALSE(historyParse(R"({"url":"https://a.example/"})", &unchanged));
    CHECK_FALSE(historyParse("[", &unchanged));
    REQUIRE(unchanged.count() == 1);
    CHECK(unchanged[0].title == "kept");
}
