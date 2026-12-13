#include "pr/mail_search.h"

#include "tools/harness/test.h"

using namespace pr_impl;

TEST_SUITE_BEGIN("mail search");

TEST_CASE("a search matches the messages that hold each of its words, folded, in their address fields or subject") {
    PrMailSearch* search = prMailSearchCreate("  \xC3\x89MILE  report ");
    REQUIRE(prMailSearchWordCount(search) == 2);
    CHECK(prMailSearchWord(search, 0) == "\xC3\xA9mile");
    CHECK(prMailSearchWord(search, 1) == "report");
    // A name in an encoded word matches by its decoded text.
    PrMailSummary message{.subject = "The Report", .from = "=?utf-8?Q?=C3=89mile?= <ez@example.com>"};
    CHECK(prMailSearchMatches(search, &message));
    message.subject = "Notes";
    CHECK_FALSE(prMailSearchMatches(search, &message));
    message.to = "reports@example.com";
    CHECK(prMailSearchMatches(search, &message));
    prMailSearchDestroy(search);

    // A blind copy, a sender and a reply address are searched too, though a reader may not show them.
    PrMailSummary hidden{
        .subject = "Notes",
        .sender = "list@example.org",
        .replyTo = "desk@example.net",
        .bcc = "quiet@example.com",
    };
    const char* const words[] = {"quiet", "list@example.org", "desk"};
    for (const char* word : words) {
        search = prMailSearchCreate(word);
        CHECK(prMailSearchMatches(search, &hidden));
        prMailSearchDestroy(search);
    }

    search = prMailSearchCreate(" ");
    CHECK(prMailSearchWordCount(search) == 0);
    CHECK(prMailSearchMatches(search, &message));
    prMailSearchDestroy(search);
}

TEST_SUITE_END();
