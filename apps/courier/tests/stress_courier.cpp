// Courier's stress test (./dev.sh stress courier_mail): a user reading, marking and deleting mail while the server cuts
// the connection, or refuses the command, at each line that it receives, which leaves nothing that the interface waits
// for waiting once the engine checks again.

#include "pr/command.h"
#include "pr/net_null.h"

#include "apps/courier/tests/courier_fixture.h"

#include "tools/harness/test.h"

using namespace courier;
using namespace harness;

namespace {

// Plays a user reading, marking and deleting mail while the server faults at line `at`, cutting the connection or
// refusing the command, and returns the lines that the server received. Once the owner connects or checks the engine
// again, as it does every few minutes, nothing that the interface waits for is left waiting: the folder is synced, the
// message shown is loaded, and each change reached the server or was reported.
uint32_t playFaulted(uint32_t at, bool cuts) {
    Window w(cuts ? "faulted-cut" : "faulted-refused");
    w.addFolder("INBOX");
    w.addFolder("Trash", "\\HasNoChildren \\Trash");
    w.addMessage("INBOX", 8, "Older", 1, kMessage, "\\Seen");
    w.addMessage("INBOX", 9, "Plans", 2, kMessage);
    w.server.faultAt = at;
    w.server.faultCuts = cuts;
    w.connect();
    for (uint32_t check = 0; check < 4 && w.c.reading.uid != 9; ++check)
        ownerPass(w);
    REQUIRE(w.c.reading.uid == 9);
    uint32_t problems = w.c.problems.count();
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.toggleRead") == PrStatus_Ok);
    w.run();
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.delete") == PrStatus_Ok);
    w.run();
    for (uint32_t check = 0; check < 4; ++check)
        ownerPass(w);
    if (at != 0)
        CHECK(w.server.faulted);
    CHECK(w.c.syncing == 0);
    CHECK(w.c.fetching == 0);
    CHECK(w.c.messageCount >= 1);
    CHECK(w.c.reading.uid != 0);
    CHECK(w.c.reading.loaded);
    // The deleted message reached Trash, or the server's refusal of the move was reported.
    bool trashed = false;
    for (const Served& message : w.server.messages)
        trashed = trashed || (message.folder == "Trash" && message.subject == "Plans");
    CHECK((trashed || (!cuts && w.c.problems.count() > problems)));
    return w.server.received;
}

} // namespace

TEST_CASE("Courier leaves nothing waiting, whichever command the server cuts or refuses, once the engine checks again") {
    uint32_t lines = playFaulted(0, false);
    REQUIRE(lines >= 10);
    for (uint32_t at = 1; at <= lines; ++at) {
        for (uint32_t cuts = 0; cuts < 2; ++cuts) {
            CAPTURE(at);
            CAPTURE(cuts);
            playFaulted(at, cuts != 0);
        }
    }
}

