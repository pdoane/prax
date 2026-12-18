// Tests a mail engine and its store against an IMAP server that the test scripts over the null network.

#include "pr/array.h"
#include "pr/file.h"
#include "pr/mail_session.h"
#include "pr/mail_store.h"
#include "pr/net_null.h"
#include "pr/storage_database.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "mail/src/mail_engine.h"
#include "mail/src/mail_model.h"
#include "mail/src/mail_store.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/simulated_disk.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// The account id in each test's store.
constexpr PrMailAccountId kAccount = 1;

// Returns the numbering of `folder`'s UIDs in the store now (PrMailFolder::uidValidity), which changes to its messages
// name.
uint32_t numberingOf(PrMailStore* store, PrStringView folder) {
    PrMailView* view = prMailStoreView(store);
    PrMailFolder found{};
    uint32_t numbering = prMailViewFindFolder(view, kAccount, folder, &found) ? found.uidValidity : 0;
    prMailViewRelease(view);
    return numbering;
}

// Changes the flags of, moves, or fetches the body of a single message, numbered as the store numbers its folder.
PrMailOperation setFlagsOf(MailEngine* engine, PrMailStore* store, PrStringView folder, uint32_t uid, PrMailFlags add,
        PrMailFlags remove) {
    return mailEngineSetFlags(engine, folder, numberingOf(store, folder), &uid, 1, add, remove);
}

PrMailOperation moveOf(MailEngine* engine, PrMailStore* store, PrStringView folder, uint32_t uid, PrStringView to) {
    return mailEngineMove(engine, folder, numberingOf(store, folder), &uid, 1, to);
}

PrMailOperation fetchBodyOf(MailEngine* engine, PrStringView folder, uint32_t uid, PrMailPriority priority) {
    return mailEngineFetchBodies(engine, folder, &uid, 1, priority);
}

void removeEntry(void* PR_NULLABLE context, const PrFileDirectoryEntry* entry) {
    prFileRemove(systemFiles(), format("{}/{}", *static_cast<const String*>(context), entry->name));
}

// Returns the directory for store `name`, emptied.
String freshDirectory(const char* name) {
    String directory = format("{}/engine-{}", PR_MAIL_TEST_DIR, name);
    prFileDirectoryEachEntry(systemFiles(), directory, removeEntry, &directory);
    return directory;
}

// An engine event, with copies of its strings.
struct Seen {
    PrMailEventKind kind;
    PrMailState state;
    PrStatus status;
    String text;
    String folder;
    uint32_t uid;
    PrMailOperation operation;
    PrMailPhase phase;
    uint32_t done;
    uint32_t total;
    uint32_t tries;
    PrMailWork work;
};

// An engine on the null network, with the server end that the test scripts, its store, and the events it reported.
struct Served {
    PrNet* net = prNetNullCreate(manualClock());
    PrMailStore* store = nullptr;
    PrNetStream* server = nullptr;
    MailEngine* engine = nullptr;
    String sent;
    Array<Seen> events;
    uint32_t connects = 0;
    PrMailSignIn signInBy = PrMailSignIn_Password;
    String secret = "secret";               // the secret the engine signs in with; may change between sign-ins
    String watch;                           // the folder that the engine waits in; empty for INBOX
    bool destroys = false;                  // the owner destroys the engine when it reports `destroyOn`
    PrMailState destroyOn = PrMailState_Ready;

    explicit Served(const char* name, PrMailSignIn by = PrMailSignIn_Password, PrStringView first = "secret",
            PrStringView watched = {}) {
        signInBy = by;
        secret = first;
        watch = watched;
        REQUIRE(prMailStoreOpen(systemFiles(), freshDirectory(name), nullptr, &store) == PrStatus_Ok);
        start();
    }

    // Serves an engine whose store is on `disk`.
    explicit Served(SimulatedDisk* disk) {
        REQUIRE(prMailStoreOpen(disk, "/store", nullptr, &store) == PrStatus_Ok);
        start();
    }

    void start() {
        MailEngineDesc desc{
            .net = net,
            .store = store,
            .account = kAccount,
            .connect = [](void* PR_NULLABLE context) -> PrNetStream* {
                Served* served = static_cast<Served*>(context);
                ++served->connects;
                prNetStreamDestroy(served->server);
                PrNetStream* client = nullptr;
                prNetNullCreatePair(served->net, onServer, served, nullptr, &served->server, &client);
                return client;
            },
            .connectContext = this,
            .username = "user",
            .signIn = signInBy,
            .secret = [](void* PR_NULLABLE context, PrTextBuffer* out) {
                prTextBufferAppend(out, static_cast<Served*>(context)->secret.view());
            },
            .secretContext = this,
            .event = [](void* PR_NULLABLE context, const PrMailEvent* event) {
                Served* served = static_cast<Served*>(context);
                if (served->destroys && event->kind == PrMailEventKind_State && event->state == served->destroyOn) {
                    mailEngineDestroy(served->engine);
                    served->engine = nullptr;
                    return;
                }
                served->events.push(Seen{
                    event->kind, event->state, event->status,
                    String(event->text), String(event->folder), event->uid, event->operation,
                    event->phase, event->done, event->total, event->tries, event->work,
                });
            },
            .eventContext = this,
            .watch = watch.view(),
        };
        engine = mailEngineCreate(desc);
        mailEngineConnect(engine);
        prNetNullRun(net);
    }

    ~Served() {
        mailEngineDestroy(engine);
        prNetStreamDestroy(server);
        prNetNullRun(net);
        prNetDestroy(net);
        prMailStoreClose(store);
    }

    Served(const Served&) = delete;
    Served& operator=(const Served&) = delete;

    void serve(PrStringView text) {
        prNetStreamWrite(server, prStringBytes(text));
        prNetNullRun(net);
    }

    String take() {
        prNetNullRun(net);
        String text = sent;
        sent.clear();
        return text;
    }

    bool saw(PrMailEventKind kind, PrStringView folder = {}) const {
        for (const Seen& seen : events) {
            if (seen.kind == kind && (folder.isEmpty() || seen.folder == folder))
                return true;
        }
        return false;
    }

    const Seen* finished(PrMailOperation operation) const {
        for (const Seen& seen : events) {
            if (seen.kind == PrMailEventKind_Finished && seen.operation == operation)
                return &seen;
        }
        return nullptr;
    }

    // Returns the last Finished event of `work`, as of the appends that the engine makes itself, or null.
    const Seen* finishedWork(PrMailWork work) const {
        const Seen* last = nullptr;
        for (const Seen& seen : events) {
            if (seen.kind == PrMailEventKind_Finished && seen.work == work)
                last = &seen;
        }
        return last;
    }

    static void onServer(void* PR_NULLABLE context, PrNetStream* stream, PrNetStreamEvent event) {
        Served* served = static_cast<Served*>(context);
        if (event != PrNetStreamEvent_Readable)
            return;
        uint8_t buffer[512];
        for (size_t size; (size = prNetStreamRead(stream, buffer, sizeof(buffer))) != 0;)
            served->sent.append(PrStringView(reinterpret_cast<const char*>(buffer), size));
    }
};

// Plays an IMAP4rev2 server through the engine's PLAIN sign-in, returning `capabilities` in its OK, and answers the
// engine's ENABLE and LIST, which names INBOX and Trash, and Drafts too if `drafts`.
void signIn(Served& s, PrStringView capabilities = "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE IDLE MOVE UIDPLUS",
        bool drafts = false) {
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
    s.serve(format("A1 OK [CAPABILITY {}] signed in\r\n", capabilities));
    CHECK(s.take() == "A2 ENABLE IMAP4rev2\r\nA3 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* ENABLED IMAP4rev2\r\nA2 OK enabled\r\n");
    s.serve(format("* LIST (\\HasNoChildren) \"/\" INBOX\r\n"
        "* STATUS INBOX (MESSAGES 2 UNSEEN 1)\r\n"
        "* LIST (\\HasNoChildren \\Trash) \"/\" Trash\r\n"
        "* STATUS Trash (MESSAGES 0 UNSEEN 0)\r\n"
        "{}A3 OK listed\r\n", drafts ? "* LIST (\\Drafts) \"/\" Drafts\r\n" : ""));
}

// Plays the server opening an empty INBOX for the engine's command `command`: the folder that the engine waits in once
// it has nothing to do.
void openWatched(Served& s, uint32_t command) {
    CHECK(s.take() == format("A{} SELECT \"INBOX\"\r\n", command));
    s.serve(format("* 0 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\nA{} OK selected\r\n", command));
}

// The FETCH response for a message summary at sequence number `sequence`.
String summaryOf(uint32_t sequence, uint32_t uid, PrStringView flags, PrStringView subject, uint32_t day) {
    return format("* {} FETCH (UID {} FLAGS ({}) INTERNALDATE \"0{}-Dec-2026 09:00:00 +0000\" RFC822.SIZE 100 "
        "ENVELOPE (NIL \"{}\" ((\"Ann\" NIL \"ann\" \"example.com\")) NIL NIL ((\"Bob\" NIL \"bob\" \"example.com\")"
        "(NIL NIL \"cy\" \"example.com\")) NIL NIL NIL \"<{}@example.com>\"))\r\n",
        sequence, uid, flags, day, subject, uid);
}

// Plays a first sync of INBOX, which the store has nothing of: two messages, the newer one unseen. The engine requests
// the summaries immediately, by sequence number, newest first.
void syncInbox(Served& s, uint32_t command) {
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == format("A{} SELECT \"INBOX\"\r\n", command));
    s.serve(format("* 2 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 12] ok\r\nA{} OK selected\r\n", command));
    CHECK(s.take() == format("A{} FETCH 1:2 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n", command + 1));
    s.serve(format("{}{}A{} OK fetched\r\n", summaryOf(2, 11, "", "newer", 2), summaryOf(1, 10, "\\Seen", "older", 1),
        command + 1));
}

// Plays the engine of `s` connecting again, as its owner asks once it went Offline: signing in, listing INBOX and
// Trash, and opening INBOX as syncInbox left it, for command 4.
void reconnect(Served& s) {
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
    s.serve("A1 OK [CAPABILITY IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE IDLE MOVE UIDPLUS] signed in\r\n");
    CHECK(s.take() == "A2 ENABLE IMAP4rev2\r\nA3 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n"
        "A4 SELECT \"INBOX\"\r\n");
    s.serve("* ENABLED IMAP4rev2\r\nA2 OK enabled\r\n* LIST () \"/\" INBOX\r\n* LIST (\\Trash) \"/\" Trash\r\n"
        "A3 OK listed\r\n");
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 12] ok\r\nA4 OK selected\r\n");
}

// Returns the last State event that `s` reported, or one of Offline with no text if there is none.
Seen lastState(const Served& s) {
    Seen last{};
    for (const Seen& seen : s.events) {
        if (seen.kind == PrMailEventKind_State)
            last = seen;
    }
    return last;
}

// Returns the subjects of the stored messages in `folder`, newest first, with "*" before each unseen one.
String subjectsOf(PrMailStore* store, PrStringView folder) {
    PrMailView* view = prMailStoreView(store);
    uint32_t count = prMailViewMessageCount(view, kAccount, folder);
    Array<PrMailSummary> summaries(count);
    uint32_t read = prMailViewMessages(view, kAccount, folder, 0, count, summaries.data());
    String subjects;
    for (uint32_t i = 0; i < read; ++i) {
        if (!subjects.isEmpty())
            subjects.append(' ');
        if ((summaries[i].flags & PrMailFlag_Seen) == 0)
            subjects.append('*');
        subjects.append(summaries[i].subject);
    }
    prMailViewRelease(view);
    return subjects;
}

PrMailFolder folderOf(PrMailStore* store, PrStringView name, PrMailView** view) {
    *view = prMailStoreView(store);
    PrMailFolder folder{};
    prMailViewFindFolder(*view, kAccount, name, &folder);
    return folder;
}

// Damages the store of the engine that Served(`name`) serves. Another handle on the store's database, as another
// process would, commits, and then every page of the database past its roots is damaged: the store's handle reads the
// new commit's pages from the file, so every read of the store finds damage, and so does every write, which reads it
// first.
void damageStore(const char* name) {
    String directory = format("{}/engine-{}", PR_MAIL_TEST_DIR, name);
    PrStorageDatabase* other = nullptr;
    REQUIRE(prStorageDatabaseOpen(systemFiles(), directory, nullptr, &other) == PrStatus_Ok);
    PrStorageBatch* batch = prStorageBatchCreate();
    prStorageBatchPut(batch, prStringBytes("other"), prStringBytes("1"));
    REQUIRE(prStorageDatabaseCommit(other, batch) == PrStatus_Ok);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(other);
    PrFileHandle* data = nullptr;
    REQUIRE(prFileHandleOpen(systemFiles(), format("{}/data", directory), PrFileAccess_Write, &data) == PrStatus_Ok);
    uint64_t size = 0;
    REQUIRE(prFileHandleSize(data, &size));
    for (uint64_t page = 4; page * 4096 < size; ++page) {
        uint8_t byte = 0;
        size_t read = 0;
        REQUIRE(prFileHandleRead(data, page * 4096 + 100, &byte, 1, &read));
        byte ^= 0xff;
        REQUIRE(prFileHandleWrite(data, page * 4096 + 100, PrByteView{&byte, 1}));
    }
    prFileHandleClose(data);
}

// Plays the server answering a listing of the folders, asked for at command `command`, that names INBOX, Trash, Drafts
// and Sent.
void listWithRoles(Served& s, uint32_t command) {
    mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    CHECK(s.take() == format("A{} LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n", command));
    s.serve(format("* LIST () \"/\" INBOX\r\n* LIST (\\Trash) \"/\" Trash\r\n* LIST (\\Drafts) \"/\" Drafts\r\n"
        "* LIST (\\Sent) \"/\" Sent\r\nA{} OK listed\r\n", command));
}

// Writes a handoff of `kind` of the message `bytes`, which has a Message-ID field, to the store.
void putHandoff(PrMailStore* store, PrMailHandoffKind kind, PrStringView bytes) {
    PrMailHandoffDesc desc{.account = kAccount, .kind = kind, .bytes = prStringBytes(bytes)};
    REQUIRE(prMailStoreHandoff(store, &desc));
}

// Returns the account's handoffs in `store`, one line each: the part of the Message-ID before its '@', its kind
// (submit, draft or sent), and "held" and the reason if it is held.
String handoffsOf(PrMailStore* store) {
    static const char* const kKinds[] = {"submit", "draft", "sent"};
    PrMailView* view = prMailStoreView(store);
    Array<PrMailHandoff> handoffs(prMailViewHandoffs(view, kAccount, nullptr, 0));
    prMailViewHandoffs(view, kAccount, handoffs.data(), handoffs.count());
    String lines;
    for (const PrMailHandoff& handoff : handoffs) {
        PrStringView id = handoff.messageId;
        lines.append(format("{} {}", prStringHead(id, prStringFindByte(id, '@')), kKinds[handoff.kind]));
        if (handoff.held)
            lines.append(format(" held {}", handoff.reason));
        lines.append("\n");
    }
    prMailViewRelease(view);
    return lines;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an engine signs in, keeps the folders that LIST reports, and their counts") {
    Served s("folders");
    signIn(s);
    CHECK(s.saw(PrMailEventKind_Folders));
    PrMailView* view = prMailStoreView(s.store);
    REQUIRE(prMailViewFolderCount(view, kAccount) == 2);
    PrMailFolder inbox = prMailViewFolder(view, kAccount, 0);
    CHECK(inbox.name == "INBOX");
    CHECK(inbox.role == PrMailRole_Inbox);
    CHECK(inbox.messages == 2);
    CHECK(inbox.unseen == 1);
    CHECK(!inbox.kept);
    CHECK(prMailViewFolder(view, kAccount, 1).role == PrMailRole_Trash);
    prMailViewRelease(view);

    // A folder missing from a later LIST is removed.
    mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    // The engine opened INBOX to wait in after signing in, and lists while it opens.
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\nA5 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* LIST () \"/\" INBOX\r\nA5 OK listed\r\n");
    view = prMailStoreView(s.store);
    CHECK(prMailViewFolderCount(view, kAccount) == 1);
    prMailViewRelease(view);
}

TEST_CASE("an engine waits in the folder that it watches, and syncs it when mail arrives there") {
    Served s("watch", PrMailSignIn_Password, "secret", "Trash");
    signIn(s);
    CHECK(s.take() == "A4 SELECT \"Trash\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\nA4 OK selected\r\n");
    CHECK(s.take() == "A5 IDLE\r\n");
    s.serve("+ idling\r\n");
    // New mail in the watched folder, which the store has nothing of yet, ends IDLE for a sync.
    s.serve("* 1 EXISTS\r\n");
    CHECK(s.take() == "DONE\r\n");
    s.serve("A5 OK\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A6 FETCH 1:1 "));

    // A server that will not open the folder leaves the engine where it is, without asking again.
    Served refused("watch-refused");
    signIn(refused);
    CHECK(refused.take() == "A4 SELECT \"INBOX\"\r\n");
    refused.serve("A4 NO no such folder\r\n");
    CHECK(refused.take() == "");
}

TEST_CASE("an engine ignores a folder whose name is longer than the store keeps") {
    Served s("folder-long");
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    s.take();
    s.serve("A1 OK [CAPABILITY IMAP4rev2 LIST-STATUS] signed in\r\n");
    s.take();
    String name;
    for (uint32_t i = 0; i < 0x10001; ++i)
        name.append('X');
    s.serve(format("* ENABLED IMAP4rev2\r\nA2 OK\r\n* LIST () \"/\" INBOX\r\n* LIST () \"/\" {{{}}}\r\n{}\r\n"
        "* STATUS {{{}}}\r\n{} (MESSAGES 3 UNSEEN 1)\r\nA3 OK\r\n", name.view().size, name, name.view().size, name));
    PrMailView* view = prMailStoreView(s.store);
    CHECK(prMailViewFolderCount(view, kAccount) == 1);
    prMailViewRelease(view);
}

TEST_CASE("an engine's owner may destroy it during any of its events") {
    PrMailState states[] = {PrMailState_Offline, PrMailState_Connecting, PrMailState_SigningIn, PrMailState_Ready};
    for (PrMailState state : states) {
        CAPTURE(state);
        Served s("destroyed-in-event");
        signIn(s);
        s.destroys = true;
        s.destroyOn = state;
        mailEngineReconnect(s.engine);
        prNetNullRun(s.net);
        s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
        s.serve("A1 OK [CAPABILITY IMAP4rev2 LIST-STATUS] signed in\r\n");
        CHECK(s.engine == nullptr);
    }
}

TEST_CASE("an engine fails what a failing disk could not keep, and connects again to read it once more") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    Served s(&disk);
    signIn(s);
    disk.failAfter = 1;
    PrMailOperation listing = mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\nA5 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* LIST () \"/\" INBOX\r\nA5 OK listed\r\n");
    const Seen* finished = s.finished(listing);
    REQUIRE(finished != nullptr);
    CHECK(finished->status == PrStatus_Io);
    CHECK(finished->text == "the store could not keep what the server reported");
    // The engine drops the connection, to read once more what the store lacks, but leaves when to connect again to its
    // owner, so that a disk that keeps failing does not make it reconnect without end.
    prNetNullRun(s.net);
    CHECK(s.connects == 1);
    bool offline = false;
    for (const Seen& seen : s.events)
        offline = offline || (seen.kind == PrMailEventKind_State && seen.state == PrMailState_Offline);
    CHECK(offline);
    // Work that waits does not make it connect. Its owner does, as once the disk takes writes again.
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Background);
    prNetNullRun(s.net);
    CHECK(s.connects == 1);
    disk.failed = false;
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    CHECK(s.connects == 2);
}

TEST_CASE("an engine whose store fails as its connection is lost counts one failure, and waits for its owner") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    Served s(&disk);
    signIn(s);
    mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\nA5 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* 3 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\nA4 OK selected\r\n");
    // The server reports on the listing, and goes, while the disk fails: the store cannot keep what the engine learned,
    // as it goes or as the connection is lost.
    uint32_t before = s.events.count();
    disk.failAfter = 1;
    s.serve("* LIST () \"/\" Trash\r\n* STATUS Trash (MESSAGES 4 UNSEEN 1)\r\n* 4 EXISTS\r\n* BYE going\r\n");
    CHECK(disk.failed);
    // The engine waits for its owner to connect again, even once the disk takes writes and work waits.
    disk.failed = false;
    disk.failAfter = 0;
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Background);
    prNetNullRun(s.net);
    CHECK(s.connects == 1);
    // The loss is one failure, reported once.
    uint32_t states = 0;
    for (uint32_t i = before; i < s.events.count(); ++i) {
        if (s.events[i].kind == PrMailEventKind_State) {
            ++states;
            CHECK(s.events[i].state == PrMailState_Offline);
            CHECK(s.events[i].status == PrStatus_Io);
        }
    }
    CHECK(states == 1);
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    CHECK(s.connects == 2);
}

TEST_CASE("an engine starts nothing on a connection that a failed write of its store drops before it checks for bodies") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    Served s(&disk);
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    fetchBodyOf(s.engine, "INBOX", 11, PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    // The server reports a flag as the IDLE ends, which the store fails to write, though its reads do not fail: the
    // connection drops, and the fetch waits for the next.
    disk.failAfter = 1;
    disk.failsOnce = true;
    s.serve("* 2 FETCH (UID 11 FLAGS (\\Seen))\r\nA6 OK\r\n");
    CHECK(disk.failed);
    CHECK(s.take() == "");
}

TEST_CASE("an engine reports no body that the store failed to keep") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    Served s(&disk);
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    PrMailOperation fetch = fetchBodyOf(s.engine, "INBOX", 11, PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 UID FETCH 11 BODY.PEEK[]\r\n");
    disk.failAfter = 1;
    s.serve("* 2 FETCH (UID 11 BODY[] {5}\r\nhello)\r\nA7 OK\r\n");
    prNetNullRun(s.net);
    CHECK(!s.saw(PrMailEventKind_Body, "INBOX"));
    const Seen* done = s.finished(fetch);
    REQUIRE(done != nullptr);
    CHECK(done->status != PrStatus_Ok);
}

TEST_CASE("an engine stops at damage in the store, until its owner connects it again") {
    Served s("store-fails");
    signIn(s);
    damageStore("store-fails");
    PrMailOperation listing = mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    // The engine opened INBOX to wait in after signing in, and lists while it opens.
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\nA5 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* LIST () \"/\" INBOX\r\nA5 OK listed\r\n");
    const Seen* finished = s.finished(listing);
    REQUIRE(finished != nullptr);
    CHECK(finished->status == PrStatus_InvalidData);
    CHECK(finished->text == "the store could not keep what the server reported");
    // Damage stays until the owner repairs the store, so the engine stops: reading the store again would fail again.
    prNetNullRun(s.net);
    CHECK(s.connects == 1);
    REQUIRE(!s.events.isEmpty());
    CHECK(s.events.last().kind == PrMailEventKind_State);
    CHECK(s.events.last().state == PrMailState_Damaged);
    // Neither work that waits nor the owner's checks make it connect. The owner's request does.
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Background);
    mailEngineCheck(s.engine);
    prNetNullRun(s.net);
    CHECK(s.connects == 1);
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    CHECK(s.connects == 2);
}

TEST_CASE("an engine that cannot read the store sends nothing on what it could not read") {
    Served s("store-unread");
    signIn(s);
    openWatched(s, 4);
    CHECK(s.take() == "A5 IDLE\r\n");
    s.serve("+ idling\r\n");
    prNetNullRun(s.net);
    damageStore("store-unread");
    mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A5 OK\r\n");
    CHECK(s.take() == "A6 SELECT \"Trash\"\r\n");
    // Whether the store knows Trash's UIDVALIDITY cannot be read, so the folder stays closed: nothing is synchronized
    // under a UIDVALIDITY that the store may not have.
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 9] ok\r\nA6 OK selected\r\n");
    CHECK(s.take() == "");
    prNetNullRun(s.net);
    CHECK(s.take() == "");
    REQUIRE(!s.events.isEmpty());
    CHECK(s.events.last().state == PrMailState_Damaged);
}

TEST_CASE("an engine knows a folder's role by its special use, or by its name where the server marks none") {
    // Returns the role of each folder, other than INBOX, that a server of `capabilities` lists as `listed`.
    auto rolesOf = [](const char* name, PrStringView capabilities, PrStringView listed) {
        Served s(name);
        s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
        CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
        s.serve(format("A1 OK [CAPABILITY {}] signed in\r\n", capabilities));
        s.take();
        s.serve(format("A2 OK\r\n* LIST () \".\" INBOX\r\n{}A3 OK listed\r\n", listed));
        PrMailView* view = prMailStoreView(s.store);
        String roles;
        for (uint32_t i = 0; i < prMailViewFolderCount(view, kAccount); ++i) {
            PrMailFolder folder = prMailViewFolder(view, kAccount, i);
            if (folder.role != PrMailRole_Inbox)
                roles.append(format("{}={} ", folder.name, uint32_t(folder.role)));
        }
        prMailViewRelease(view);
        return roles;
    };
    String listed = "* LIST () \".\" \"INBOX.Sent Items\"\r\n* LIST () \".\" Trash\r\n* LIST () \".\" Notes\r\n";
    CHECK(rolesOf("roles-named", "IMAP4rev1 IMAP4rev2 LIST-STATUS", listed) ==
        format("INBOX.Sent Items={} Notes={} Trash={} ", uint32_t(PrMailRole_Sent), uint32_t(PrMailRole_Other),
            uint32_t(PrMailRole_Trash)));
    // A server with SPECIAL-USE names its folders' roles itself.
    CHECK(rolesOf("roles-marked", "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE", listed) ==
        format("INBOX.Sent Items={} Notes={} Trash={} ", uint32_t(PrMailRole_Other), uint32_t(PrMailRole_Other),
            uint32_t(PrMailRole_Other)));
}

TEST_CASE("an engine reads mailbox names as UTF-8 only once the server says that it enabled UTF-8") {
    // Returns the label of the one folder, other than INBOX, that a server lists as `listed` after `enabled`.
    auto labelOf = [](const char* name, PrStringView enabled, PrStringView listed) {
        Served s(name);
        s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
        CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
        s.serve("A1 OK [CAPABILITY IMAP4rev1 IMAP4rev2 LIST-STATUS] signed in\r\n");
        CHECK(s.take() == "A2 ENABLE IMAP4rev2\r\nA3 LIST \"\" \"*\" RETURN (STATUS (MESSAGES UNSEEN))\r\n");
        s.serve(format("{}A2 OK\r\n* LIST () \"/\" INBOX\r\n* LIST () \"/\" {}\r\nA3 OK listed\r\n", enabled, listed));
        PrMailView* view = prMailStoreView(s.store);
        String label;
        for (uint32_t i = 0; i < prMailViewFolderCount(view, kAccount); ++i) {
            PrMailFolder folder = prMailViewFolder(view, kAccount, i);
            if (folder.name != "INBOX")
                label = String(folder.label);
        }
        prMailViewRelease(view);
        return label;
    };
    CHECK(labelOf("enabled-utf8", "* ENABLED IMAP4rev2\r\n", "\"\xC3\xA9t\xC3\xA9\"") == "\xC3\xA9t\xC3\xA9");
    // A server that did not enable UTF-8 writes names in modified UTF-7 (RFC 3501 section 5.1.3).
    CHECK(labelOf("enabled-none", "", "&AOk-t&AOk-") == "\xC3\xA9t\xC3\xA9");
}

TEST_CASE("an engine asks a server without LIST-STATUS for each folder's counts, except the selected folder's") {
    Served s("folders-status");
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
    s.serve("A1 OK [CAPABILITY IMAP4rev1 IMAP4rev2 SPECIAL-USE MOVE UIDPLUS] signed in\r\n");
    CHECK(s.take() == "A2 ENABLE IMAP4rev2\r\nA3 LIST \"\" \"*\" RETURN (SPECIAL-USE)\r\n");
    String listed = "* LIST () \"/\" INBOX\r\n* LIST (\\Trash) \"/\" Trash\r\n";
    s.serve(format("A2 OK\r\n{}A3 OK listed\r\n", listed));
    CHECK(s.take() == "A4 STATUS \"INBOX\" (MESSAGES UNSEEN)\r\nA5 STATUS \"Trash\" (MESSAGES UNSEEN)\r\n");
    s.serve("* STATUS INBOX (MESSAGES 0 UNSEEN 0)\r\nA4 OK\r\n* STATUS Trash (MESSAGES 3 UNSEEN 1)\r\nA5 OK\r\n");
    openWatched(s, 6);
    // With INBOX selected, a listing asks only for Trash's counts.
    mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    CHECK(s.take() == "A7 LIST \"\" \"*\" RETURN (SPECIAL-USE)\r\n");
    s.serve(format("{}A7 OK listed\r\n", listed));
    CHECK(s.take() == "A8 STATUS \"Trash\" (MESSAGES UNSEEN)\r\n");
    s.serve("* STATUS Trash (MESSAGES 3 UNSEEN 1)\r\nA8 OK\r\n");
    PrMailView* view = prMailStoreView(s.store);
    CHECK(prMailViewFolderCount(view, kAccount) == 2);
    prMailViewRelease(view);
    // A folder whose counts the server refuses, as one removed since the listing, keeps the counts that it had: the
    // listing is whole, and what it reports holds.
    PrMailOperation listing = mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    String more = "* LIST () \"/\" INBOX\r\n* LIST (\\Trash) \"/\" Trash\r\n* LIST () \"/\" Gone\r\n";
    CHECK(s.take() == "A9 LIST \"\" \"*\" RETURN (SPECIAL-USE)\r\n");
    s.serve(format("{}A9 OK listed\r\n", more));
    CHECK(s.take() == "A10 STATUS \"Trash\" (MESSAGES UNSEEN)\r\nA11 STATUS \"Gone\" (MESSAGES UNSEEN)\r\n");
    s.serve("* STATUS Trash (MESSAGES 4 UNSEEN 2)\r\nA10 OK\r\nA11 NO [NONEXISTENT] no such folder\r\n");
    const Seen* seen = s.finished(listing);
    REQUIRE(seen != nullptr);
    CHECK(seen->status == PrStatus_Ok);
    view = prMailStoreView(s.store);
    REQUIRE(prMailViewFolderCount(view, kAccount) == 3);
    for (uint32_t i = 0; i < 3; ++i) {
        PrMailFolder folder = prMailViewFolder(view, kAccount, i);
        CAPTURE(folder.name);
        if (folder.name == "Trash")
            CHECK(folder.messages == 4);
        if (folder.name == "Gone")
            CHECK(folder.messages == 0);
    }
    prMailViewRelease(view);
}

TEST_CASE("a folder whose name is too long for the store's keys is none, to a listing, a request or an edit") {
    Served s("long-name");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    String name;
    for (uint32_t i = 0; i < 1100; ++i)
        name.append('x');
    // A listing that names it records the rest.
    openWatched(s, 4);
    mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    CHECK(prStringStartsWith(s.take().view(), "A5 LIST "));
    s.serve(format("* LIST () \"/\" INBOX\r\n* LIST () \"/\" {}\r\n* STATUS {} (MESSAGES 1 UNSEEN 1)\r\nA5 OK listed\r\n",
        name, name));
    PrMailView* view = prMailStoreView(s.store);
    CHECK(prMailViewFolderCount(view, kAccount) == 1);
    CHECK(prMailViewMessageCount(view, kAccount, name) == 0);
    prMailViewRelease(view);
    // A request for it ends without opening it, and an edit of its messages too.
    PrMailOperation sync = mailEngineSync(s.engine, name, PrMailPriority_Interactive);
    PrMailOperation edit = setFlagsOf(s.engine, s.store, name, 1, PrMailFlag_Seen, 0);
    prNetNullRun(s.net);
    CHECK(s.take() == "");
    uint32_t notFound = 0;
    for (const Seen& seen : s.events) {
        bool asked = seen.operation == sync || seen.operation == edit;
        if (seen.kind == PrMailEventKind_Finished && asked && seen.status == PrStatus_NotFound)
            ++notFound;
    }
    CHECK(notFound == 2);
}

TEST_CASE("an engine lists folders afresh after a connection drops partway through a listing") {
    Served s("folders-dropped");
    signIn(s);
    // The server reports Trash, then goes away before it finishes the listing.
    mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\nA5 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* LIST () \"/\" Trash\r\n");
    prNetStreamDestroy(s.server);
    s.server = nullptr;
    prNetNullRun(s.net);
    // After the next sign-in, a listing without Trash removes it.
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
    s.serve("A1 OK [CAPABILITY IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE IDLE MOVE UIDPLUS] signed in\r\n");
    String commands = s.take();
    CHECK(prStringStartsWith(commands.view(), "A2 ENABLE IMAP4rev2\r\nA3 LIST "));
    s.serve("* ENABLED IMAP4rev2\r\nA2 OK enabled\r\n* LIST () \"/\" INBOX\r\nA3 OK listed\r\n");
    String more = s.take();
    if (prStringStartsWith(more.view(), "A4 LIST "))
        s.serve("* LIST () \"/\" INBOX\r\nA4 OK listed\r\n");
    PrMailView* view = prMailStoreView(s.store);
    CHECK(prMailViewFolderCount(view, kAccount) == 1);
    prMailViewRelease(view);
}

TEST_CASE("an engine brings a folder up to date from the newest, and keeps what the server reports of it after") {
    Served s("sync");
    signIn(s);
    syncInbox(s, 4);
    CHECK(subjectsOf(s.store, "INBOX") == "*newer older");
    PrMailView* view = nullptr;
    PrMailFolder inbox = folderOf(s.store, "INBOX", &view);
    CHECK(inbox.kept);
    // The summary stores the envelope's fields as header text.
    PrMailSummary newer{};
    REQUIRE(prMailViewMessage(view, kAccount, "INBOX", 11, &newer));
    CHECK(newer.from == "Ann <ann@example.com>");
    CHECK(newer.to == "Bob <bob@example.com>, cy@example.com");
    CHECK(newer.replyTo.isEmpty());
    CHECK(newer.messageId == "<11@example.com>");
    CHECK(inbox.messages == 2);
    CHECK(inbox.unseen == 1);
    prMailViewRelease(view);
    CHECK(s.saw(PrMailEventKind_Messages, "INBOX"));
    // The sync reported progress as it fetched each summary, then finished with the same number that its progress
    // events used.
    String steps;
    PrMailOperation reported = 0;
    for (const Seen& seen : s.events) {
        if (seen.kind != PrMailEventKind_Progress)
            continue;
        CHECK(seen.folder == "INBOX");
        reported = seen.operation;
        steps.append(format("{}{}/{} ", seen.phase == PrMailPhase_Checking ? "c" : "f", seen.done, seen.total));
    }
    CHECK(steps == "f0/2 f2/2 ");
    CHECK(s.finished(reported) != nullptr);
    // With nothing left to do, the engine idles on the open folder.
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");

    // When a message arrives, the engine ends IDLE and requests the messages after the last one it knows.
    s.serve("* 3 EXISTS\r\n");
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK idle done\r\n");
    CHECK(s.take() == "A7 UID FETCH 12:* (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}A7 OK\r\n", summaryOf(3, 12, "", "newest", 3)));
    CHECK(subjectsOf(s.store, "INBOX") == "*newest *newer older");
    CHECK(s.take() == "A8 IDLE\r\n");
    s.serve("+ idling\r\n");

    // Another client marks one message read and expunges another; the server reports both by sequence number.
    s.serve("* 3 FETCH (FLAGS (\\Seen))\r\n* 1 EXPUNGE\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "newest *newer");
    view = nullptr;
    inbox = folderOf(s.store, "INBOX", &view);
    CHECK(inbox.messages == 2);
    CHECK(inbox.unseen == 1);
    prMailViewRelease(view);
}

TEST_CASE("an engine keeps a message's bytes, and removes what the server no longer has when it syncs again") {
    Served s("body");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    PrMailOperation fetch = fetchBodyOf(s.engine, "INBOX", 11, PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 UID FETCH 11 BODY.PEEK[]\r\n");
    s.serve("* 2 FETCH (UID 11 BODY[] {5}\r\nhello)\r\nA7 OK\r\n");
    const Seen* done = s.finished(fetch);
    REQUIRE(done != nullptr);
    CHECK(done->status == PrStatus_Ok);
    CHECK(s.saw(PrMailEventKind_Body, "INBOX"));
    PrMailView* view = prMailStoreView(s.store);
    PrByteView body{};
    REQUIRE(prMailViewBody(view, kAccount, "INBOX", 11, &body));
    CHECK(prStringFromBytes(body) == "hello");
    PrMailSummary summary;
    REQUIRE(prMailViewMessage(view, kAccount, "INBOX", 11, &summary));
    CHECK(summary.bodyKept);
    prMailViewRelease(view);

    // Message 10 disappeared from the server while the engine was offline, and a sync removes it.
    CHECK(s.take() == "A8 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Background);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A8 OK\r\n");
    CHECK(s.take() == "A9 FETCH 1:2 (UID FLAGS)\r\n");
    s.serve("* 1 FETCH (UID 11 FLAGS (\\Seen))\r\nA9 OK\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "newer");
}

TEST_CASE("an engine edits messages on the server, and the store shows an edit once the server reports it") {
    Served s("edits");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");

    // Marking a message read asks the server, and the store keeps what the server says until it reports the flags.
    PrMailOperation read = setFlagsOf(s.engine, s.store, "INBOX", 11, PrMailFlag_Seen, 0);
    CHECK(read != 0);
    CHECK(s.take() == "DONE\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "*newer older");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 UID STORE 11 +FLAGS (\\Seen)\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "*newer older");
    s.serve("* 2 FETCH (UID 11 FLAGS (\\Seen))\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "newer older");
    s.serve("A7 OK stored\r\n");
    bool done = false;
    for (const Seen& seen : s.events) {
        done = done || (seen.kind == PrMailEventKind_Finished && seen.operation == read && seen.status == PrStatus_Ok &&
            seen.folder == "INBOX");
    }
    CHECK(done);

    // A message moved to the trash leaves the folder once the server reports it gone.
    CHECK(s.take() == "A8 IDLE\r\n");
    s.serve("+ idling\r\n");
    CHECK(moveOf(s.engine, s.store, "INBOX", 10, "Trash") != 0);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A8 OK\r\n");
    CHECK(s.take() == "A9 UID MOVE 10 \"Trash\"\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "newer older");
    s.serve("* 1 EXPUNGE\r\nA9 OK moved\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "newer");
}
TEST_CASE("an engine of a server without MOVE fails a move, and says why") {
    Served s("no-move");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE IDLE UIDPLUS");
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    // The engine sends the server nothing of it, and the store keeps the message where it is.
    PrMailOperation moved = moveOf(s.engine, s.store, "INBOX", 10, "Trash");
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    const Seen* finished = nullptr;
    for (const Seen& seen : s.events) {
        if (seen.kind == PrMailEventKind_Finished && seen.operation == moved)
            finished = &seen;
    }
    REQUIRE(finished != nullptr);
    CHECK(finished->status != PrStatus_Ok);
    CHECK(finished->work == PrMailWork_Move);
    CHECK(finished->text == "the server cannot move messages");
    CHECK(subjectsOf(s.store, "INBOX") == "*newer older");
    // A deletion, which needs no MOVE, goes as ever.
    CHECK(s.take() == "A7 IDLE\r\n");
    s.serve("+ idling\r\n");
    CHECK(moveOf(s.engine, s.store, "INBOX", 11, "") != 0);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A7 OK\r\n");
    CHECK(s.take() == "A8 UID STORE 11 +FLAGS.SILENT (\\Deleted)\r\nA9 UID EXPUNGE 11\r\n");
}
TEST_CASE("an engine of a server without UIDPLUS fails a deletion, and says why") {
    Served s("no-uidplus");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE IDLE MOVE");
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    // An EXPUNGE would remove every message marked deleted, another client's among them: the engine sends the server
    // nothing of it, and the store keeps the message where it is.
    PrMailOperation deleted = moveOf(s.engine, s.store, "INBOX", 11, "");
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    REQUIRE(s.finished(deleted) != nullptr);
    CHECK(s.finished(deleted)->status != PrStatus_Ok);
    CHECK(s.finished(deleted)->work == PrMailWork_Move);
    CHECK(s.finished(deleted)->text == "the server cannot delete messages alone");
    CHECK(subjectsOf(s.store, "INBOX") == "*newer older");
    // A move, which needs no UIDPLUS, goes as ever.
    CHECK(s.take() == "A7 IDLE\r\n");
    s.serve("+ idling\r\n");
    CHECK(moveOf(s.engine, s.store, "INBOX", 11, "Trash") != 0);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A7 OK\r\n");
    CHECK(s.take() == "A8 UID MOVE 11 \"Trash\"\r\n");
}

TEST_CASE("an engine's long sync gives way between chunks to a change that waits for another folder") {
    Served s("sync-yields");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE IDLE MOVE UIDPLUS", true);
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 250 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 251] ok\r\nA4 OK selected\r\n");
    CHECK(s.take() == "A5 FETCH 151:250 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    // While the first chunk is out, a draft is discarded, which needs its folder open.
    REQUIRE(mailEngineDiscardDraft(s.engine, "<d1@example.com>") != 0);
    String summaries;
    for (uint32_t sequence = 151; sequence <= 250; ++sequence)
        summaries.append(summaryOf(sequence, sequence, "", "s", 1).view());
    s.serve(format("{}A5 OK\r\n", summaries));
    // The sync stops after its chunk, the change goes out in its folder, and the sync runs again in its own.
    CHECK(s.take() == "A6 SELECT \"Drafts\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\nA6 OK selected\r\n");
    CHECK(s.take() == "A7 UID SEARCH HEADER \"Message-ID\" \"<d1@example.com>\"\r\n");
    s.serve("* ESEARCH (TAG \"A7\") UID\r\nA7 OK\r\n");
    CHECK(s.take() == "A8 SELECT \"INBOX\"\r\n");
    s.serve("* 250 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 251] ok\r\nA8 OK selected\r\n");
    // Run again, it reads what it does not have yet: not the chunk that it stored before it stopped.
    CHECK(s.take() == "A9 FETCH 1:250 (UID FLAGS)\r\n");
    String flags;
    for (uint32_t sequence = 1; sequence <= 250; ++sequence)
        flags.append(format("* {} FETCH (UID {} FLAGS ())\r\n", sequence, sequence).view());
    s.serve(format("{}A9 OK\r\n", flags));
    CHECK(prStringStartsWith(s.take().view(), "A10 UID FETCH 150,149,"));
}

TEST_CASE("an engine records the UIDVALIDITY of a folder that no listing found, so its renumbering fails edits") {
    Served s("unlisted");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    openWatched(s, 4);
    // Hidden is not in the listing, but opens.
    mailEngineSync(s.engine, "Hidden", PrMailPriority_Interactive);
    CHECK(s.take() == "A5 SELECT \"Hidden\"\r\n");
    s.serve("* 1 EXISTS\r\n* OK [UIDVALIDITY 5] ok\r\n* OK [UIDNEXT 4] ok\r\nA5 OK selected\r\n");
    CHECK(s.take() == "A6 FETCH 1:1 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
    s.serve(format("{}A6 OK\r\n", summaryOf(1, 3, "", "hidden", 1)));
    CHECK(subjectsOf(s.store, "Hidden") == "*hidden");
    CHECK(s.take() == "A7 SELECT \"Trash\"\r\n");
    // An edit of the message waits for Hidden, which the server renumbers meanwhile: UID 3 is another message now.
    PrMailOperation change = setFlagsOf(s.engine, s.store, "Hidden", 3, PrMailFlag_Seen, 0);
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\nA7 OK\r\n");
    CHECK(s.take() == "A8 SELECT \"Hidden\"\r\n");
    s.serve("* 1 EXISTS\r\n* OK [UIDVALIDITY 6] ok\r\n* OK [UIDNEXT 4] ok\r\nA8 OK selected\r\n");
    String sent = s.take();
    CHECK(prStringFind(sent.view(), "STORE") == sent.view().size);
    bool dropped = false;
    for (const Seen& seen : s.events)
        dropped = dropped || (seen.kind == PrMailEventKind_Finished && seen.operation == change &&
            seen.status != PrStatus_Ok);
    CHECK(dropped);
}

TEST_CASE("an engine's sync sends no command by sequence numbers while a move that may expunge is out") {
    Served s("sync-expunge");
    signIn(s);
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 250 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 251] ok\r\nA4 OK selected\r\n");
    CHECK(s.take() == "A5 FETCH 151:250 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    String summaries;
    for (uint32_t sequence = 151; sequence <= 250; ++sequence)
        summaries.append(summaryOf(sequence, sequence, "", "s", 1).view());
    s.serve(format("{}A5 OK\r\n", summaries));
    CHECK(s.take() == "A6 FETCH 51:150 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    // A move goes out while the second chunk is out.
    REQUIRE(moveOf(s.engine, s.store, "INBOX", 200, "Trash") != 0);
    CHECK(s.take() == "A7 UID MOVE 200 \"Trash\"\r\n");
    summaries.clear();
    for (uint32_t sequence = 51; sequence <= 150; ++sequence)
        summaries.append(summaryOf(sequence, sequence, "", "s", 1).view());
    s.serve(format("{}A6 OK\r\n", summaries));
    // The next chunk waits for the move, whose expunge renumbers the messages after it, and then goes on where it was.
    CHECK(s.take() == "");
    s.serve("* 200 EXPUNGE\r\nA7 OK\r\n");
    CHECK(s.take() == "A8 FETCH 1:50 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
}

TEST_CASE("an engine's sync sends no command by sequence numbers while any command during which an expunge may come is out") {
    Served s("sync-store");
    signIn(s);
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 250 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 251] ok\r\nA4 OK selected\r\n");
    CHECK(s.take() == "A5 FETCH 151:250 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    String summaries;
    for (uint32_t sequence = 151; sequence <= 250; ++sequence)
        summaries.append(summaryOf(sequence, sequence, "", "s", 1).view());
    s.serve(summaries);
    // A flag change goes out before the first chunk is done. A UID STORE is not a STORE: the server may report an
    // expunge, as of another client's, while it runs (RFC 9051 section 5.5).
    REQUIRE(setFlagsOf(s.engine, s.store, "INBOX", 200, PrMailFlag_Seen, 0) != 0);
    CHECK(s.take() == "A6 UID STORE 200 +FLAGS (\\Seen)\r\n");
    s.serve("A5 OK\r\n");
    CHECK(s.take() == "");
    // Another client's expunge comes during it, and the next chunk goes once it is done.
    s.serve("* 10 EXPUNGE\r\nA6 OK\r\n");
    CHECK(s.take() == "A7 FETCH 51:150 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
}

TEST_CASE("mail that arrives while a sync downloads summaries does not count toward the sync's progress") {
    Served s("arrivals-progress");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    // Messages 12 and 13 arrived while the engine was offline, which a sync of the watched folder downloads.
    mailEngineReconnect(s.engine);
    prNetNullRun(s.net);
    signIn(s);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 4 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 14] ok\r\nA4 OK selected\r\n");
    CHECK(s.take() == "A5 FETCH 1:4 (UID FLAGS)\r\n");
    s.serve("* 1 FETCH (UID 10 FLAGS (\\Seen))\r\n* 2 FETCH (UID 11 FLAGS ())\r\n* 3 FETCH (UID 12 FLAGS ())\r\n"
        "* 4 FETCH (UID 13 FLAGS ())\r\nA5 OK\r\n");
    CHECK(s.take() == "A6 UID FETCH 13,12 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    // Message 14 arrives while the sync's chunk is out, and its summary comes first.
    s.serve("* 5 EXISTS\r\n");
    String arrival = s.take();
    CHECK(prStringContains(arrival.view(), "FETCH"));
    PrStringView tag = prStringSlice(arrival.view(), 0, prStringFindByte(arrival.view(), ' '));
    s.serve(format("{}{} OK\r\n", summaryOf(5, 14, "", "newest", 4), tag));
    s.serve(format("{}{}A6 OK\r\n", summaryOf(4, 13, "", "c", 3), summaryOf(3, 12, "", "b", 3)));
    bool over = false;
    for (const Seen& seen : s.events)
        over = over || (seen.kind == PrMailEventKind_Progress && seen.done > seen.total);
    CHECK_FALSE(over);
    CHECK(subjectsOf(s.store, "INBOX") == "*newest *c *b *newer older");
}

TEST_CASE("mail that arrives while a folder's first fill runs is read at once, and its body before the fill ends") {
    Served s("arrivals-fill");
    signIn(s);
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 250 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 251] ok\r\nA4 OK selected\r\n");
    CHECK(s.take() == "A5 FETCH 151:250 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    // A message arrives while the first chunk is out. Its UID is not known, but its sequence number is.
    s.serve("* 251 EXISTS\r\n");
    CHECK(s.take() == "A6 FETCH 251:251 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}A6 OK\r\n", summaryOf(251, 300, "", "arrived", 9)));
    CHECK(prStringStartsWith(subjectsOf(s.store, "INBOX").view(), "*arrived"));
    // The user reads it, and its body comes after the chunk in flight, not after the fill.
    const uint32_t picked[] = {300};
    mailEngineFetchBodies(s.engine, "INBOX", picked, 1, PrMailPriority_Interactive);
    CHECK(s.take() == "A7 UID FETCH 300 BODY.PEEK[]\r\n");
    String summaries;
    for (uint32_t sequence = 151; sequence <= 250; ++sequence)
        summaries.append(summaryOf(sequence, sequence, "", "s", 1).view());
    s.serve(format("{}A5 OK\r\n", summaries));
    // The fill reads by sequence numbers, so it waits while the UID FETCH, during which an expunge may come, is out.
    CHECK(s.take() == "");
    s.serve("* 251 FETCH (UID 300 BODY[] {3}\r\nnew)\r\nA7 OK\r\n");
    CHECK(s.take() == "A8 FETCH 51:150 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    bool body = false;
    bool over = false;
    for (const Seen& seen : s.events) {
        body = body || (seen.kind == PrMailEventKind_Body && seen.uid == 300);
        over = over || (seen.kind == PrMailEventKind_Progress && seen.done > seen.total);
    }
    CHECK(body);
    CHECK_FALSE(over);
}

TEST_CASE("mail that arrives while a folder's first fill runs keeps its place through an expunge before it is read") {
    Served s("arrivals-expunge");
    signIn(s);
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 3 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 4] ok\r\nA4 OK selected\r\n");
    CHECK(s.take() == "A5 FETCH 1:3 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    // The user moves a message, so the arrival that comes meanwhile waits: the move may expunge.
    CHECK(moveOf(s.engine, s.store, "INBOX", 1, "Trash") != 0);
    s.serve(format("{}{}{}A5 OK\r\n", summaryOf(3, 3, "", "c", 3), summaryOf(2, 2, "", "b", 2), summaryOf(1, 1, "", "a", 1)));
    CHECK(s.take() == "A6 UID MOVE 1 \"Trash\"\r\n");
    s.serve("* 4 EXISTS\r\n");
    CHECK(s.take() == "");
    // The move expunges the first message, so the arrival is the third now.
    s.serve("* 1 EXPUNGE\r\nA6 OK moved\r\n");
    String sent = s.take();
    CHECK(prStringContains(sent.view(), "FETCH 3:3 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n"));
}

TEST_CASE("a sync that two requests joined reports to the one left once the other is cancelled") {
    Served s("joined");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    PrMailOperation first = mailEngineSync(s.engine, "INBOX", PrMailPriority_Background);
    PrMailOperation second = mailEngineSync(s.engine, "INBOX", PrMailPriority_Background);
    mailEngineCancel(s.engine, first);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 FETCH 1:2 (UID FLAGS)\r\n");
    s.serve("* 1 FETCH (UID 10 FLAGS (\\Seen))\r\n* 2 FETCH (UID 11 FLAGS ())\r\nA7 OK\r\n");
    CHECK(s.finished(first) == nullptr);
    CHECK(s.finished(second) != nullptr);
    bool progressed = false;
    for (const Seen& seen : s.events) {
        CHECK(seen.operation != first);
        progressed = progressed || (seen.kind == PrMailEventKind_Progress && seen.operation == second);
    }
    CHECK(progressed);
}

TEST_CASE("an engine appends a Draft handoff to Drafts: it looks for the draft's earlier copies, appends it, drops the "
        "handoff, and then deletes the copies that it found") {
    Served s("draft-save");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    openWatched(s, 4);
    listWithRoles(s, 5);
    PrStringView draft = "Message-ID: <d1@example.com>\r\nDate: Sat, 5 Dec 2026 09:00:00 +0000\r\n\r\none\r\n";
    putHandoff(s.store, PrMailHandoffKind_Draft, draft);
    prNetNullRun(s.net);
    CHECK(s.take() == "A6 SELECT \"Drafts\"\r\n");
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 9] ok\r\nA6 OK selected\r\n");
    CHECK(s.take() == "A7 UID SEARCH HEADER \"Message-ID\" \"<d1@example.com>\"\r\n");
    s.serve("* SEARCH 3 5\r\nA7 OK searched\r\n");
    String appended = s.take();
    CHECK(prStringStartsWith(appended.view(), "A8 APPEND \"Drafts\" (\\Seen \\Draft) {"));
    CHECK(prStringContains(appended.view(), draft));
    s.serve("A8 OK [APPENDUID 9 6] appended\r\n");
    CHECK(s.take() == "A9 UID STORE 3,5 +FLAGS.SILENT (\\Deleted)\r\nA10 UID EXPUNGE 3,5\r\n");
    // The store holds the draft until its earlier copies are gone, so that an append cut meanwhile goes again whole.
    CHECK(handoffsOf(s.store) == "d1 draft\n");
    s.serve("A9 OK stored\r\n* VANISHED 3,5\r\nA10 OK expunged\r\n");
    CHECK(handoffsOf(s.store).isEmpty());
    const Seen* finished = s.finishedWork(PrMailWork_Append);
    REQUIRE(finished != nullptr);
    CHECK(finished->status == PrStatus_Ok);
    CHECK(finished->folder == "Drafts");
}

TEST_CASE("an append that a lost connection cut runs again from its start, which deletes the copy appended before") {
    Served s("draft-cut");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    openWatched(s, 4);
    listWithRoles(s, 5);
    putHandoff(s.store, PrMailHandoffKind_Draft,
        "Message-ID: <d2@example.com>\r\nDate: Sat, 5 Dec 2026 09:00:00 +0000\r\n\r\none\r\n");
    prNetNullRun(s.net);
    CHECK(s.take() == "A6 SELECT \"Drafts\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 9] ok\r\nA6 OK selected\r\n");
    CHECK(s.take() == "A7 UID SEARCH HEADER \"Message-ID\" \"<d2@example.com>\"\r\n");
    s.serve("* SEARCH\r\nA7 OK searched\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A8 APPEND \"Drafts\" (\\Seen \\Draft) {"));
    // The connection is lost before the server answers the APPEND, so the server may hold the draft or not.
    prNetStreamDestroy(s.server);
    s.server = nullptr;
    prNetNullRun(s.net);
    CHECK(handoffsOf(s.store) == "d2 draft\n");
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
    s.serve("A1 OK [CAPABILITY IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS] signed in\r\n");
    CHECK(s.take() == "A2 ENABLE IMAP4rev2\r\nA3 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n"
        "A4 SELECT \"Drafts\"\r\n");
    s.serve("A2 OK\r\n* LIST () \"/\" INBOX\r\n* LIST (\\Drafts) \"/\" Drafts\r\nA3 OK listed\r\n"
        "* 1 EXISTS\r\n* OK [UIDVALIDITY 9] ok\r\nA4 OK selected\r\n");
    // It held it: the append runs again, once, and the copy that it finds goes once the draft is appended anew.
    CHECK(s.take() == "A5 UID SEARCH HEADER \"Message-ID\" \"<d2@example.com>\"\r\n");
    s.serve("* SEARCH 7\r\nA5 OK searched\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A6 APPEND \"Drafts\" (\\Seen \\Draft) {"));
    s.serve("A6 OK [APPENDUID 9 8] appended\r\n");
    CHECK(s.take() == "A7 UID STORE 7 +FLAGS.SILENT (\\Deleted)\r\nA8 UID EXPUNGE 7\r\n");
    s.serve("A7 OK\r\n* VANISHED 7\r\nA8 OK\r\n");
    CHECK(handoffsOf(s.store).isEmpty());
    REQUIRE(s.finishedWork(PrMailWork_Append) != nullptr);
    CHECK(s.finishedWork(PrMailWork_Append)->status == PrStatus_Ok);
}

TEST_CASE("an append that the server refuses for good holds its handoff and says why, and one retried whose earlier "
        "copies it cannot delete is done") {
    Served s("draft-refused");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    openWatched(s, 4);
    listWithRoles(s, 5);
    putHandoff(s.store, PrMailHandoffKind_Draft,
        "Message-ID: <r1@example.com>\r\nDate: Sat, 5 Dec 2026 09:00:00 +0000\r\n\r\none\r\n");
    prNetNullRun(s.net);
    CHECK(s.take() == "A6 SELECT \"Drafts\"\r\n");
    s.serve("* 1 EXISTS\r\n* OK [UIDVALIDITY 9] ok\r\nA6 OK selected\r\n");
    CHECK(s.take() == "A7 UID SEARCH HEADER \"Message-ID\" \"<r1@example.com>\"\r\n");
    s.serve("* SEARCH 3\r\nA7 OK searched\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A8 APPEND \"Drafts\" (\\Seen \\Draft) {"));
    s.serve("A8 NO [CANNOT] not allowed\r\n");
    REQUIRE(s.finishedWork(PrMailWork_Append) != nullptr);
    CHECK(s.finishedWork(PrMailWork_Append)->status == PrStatus_Io);
    CHECK(s.finishedWork(PrMailWork_Append)->text == "not allowed");
    CHECK(handoffsOf(s.store) == "r1 draft held not allowed\n");
    // The engine goes back to wait in INBOX, and appends nothing more until the user retries.
    openWatched(s, 9);
    CHECK(s.take() == "");
    REQUIRE(prMailStoreRetry(s.store, "r1@example.com"));
    prNetNullRun(s.net);
    CHECK(s.take() == "A10 SELECT \"Drafts\"\r\n");
    s.serve("* 1 EXISTS\r\n* OK [UIDVALIDITY 9] ok\r\nA10 OK selected\r\n");
    CHECK(s.take() == "A11 UID SEARCH HEADER \"Message-ID\" \"<r1@example.com>\"\r\n");
    s.serve("* SEARCH 3\r\nA11 OK searched\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A12 APPEND \"Drafts\" (\\Seen \\Draft) {"));
    s.serve("A12 OK [APPENDUID 9 4] appended\r\n");
    // Its earlier copy stays beside it if the server will not delete it: a duplicate, which loses nothing.
    CHECK(s.take() == "A13 UID STORE 3 +FLAGS.SILENT (\\Deleted)\r\nA14 UID EXPUNGE 3\r\n");
    s.serve("A13 NO [CANNOT] not here\r\nA14 NO [CANNOT] not here\r\n");
    CHECK(s.finishedWork(PrMailWork_Append)->status == PrStatus_Ok);
    CHECK(handoffsOf(s.store).isEmpty());
}

TEST_CASE("a handoff written again during its APPEND survives the APPEND's acknowledgement, and is appended in turn") {
    Served s("draft-rewritten");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    openWatched(s, 4);
    listWithRoles(s, 5);
    putHandoff(s.store, PrMailHandoffKind_Draft, "Message-ID: <w1@example.com>\r\n\r\nfirst\r\n");
    prNetNullRun(s.net);
    CHECK(s.take() == "A6 SELECT \"Drafts\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 9] ok\r\nA6 OK selected\r\n");
    s.take();
    s.serve("* SEARCH\r\nA7 OK searched\r\n");
    CHECK(prStringContains(s.take().view(), "first"));
    putHandoff(s.store, PrMailHandoffKind_Draft, "Message-ID: <w1@example.com>\r\n\r\nsecond\r\n");
    prNetNullRun(s.net);
    s.serve("A8 OK [APPENDUID 9 1] appended\r\n");
    CHECK(handoffsOf(s.store) == "w1 draft\n");
    // The later write goes next, and replaces the copy that the first left.
    CHECK(s.take() == "A9 UID SEARCH HEADER \"Message-ID\" \"<w1@example.com>\"\r\n");
    s.serve("* SEARCH 1\r\nA9 OK searched\r\n");
    CHECK(prStringContains(s.take().view(), "second"));
    s.serve("A10 OK [APPENDUID 9 2] appended\r\n");
    CHECK(s.take() == "A11 UID STORE 1 +FLAGS.SILENT (\\Deleted)\r\nA12 UID EXPUNGE 1\r\n");
    s.serve("A11 OK\r\n* VANISHED 1\r\nA12 OK\r\n");
    CHECK(handoffsOf(s.store).isEmpty());
}

TEST_CASE("without UIDPLUS, an append leaves the earlier copies, and a discard of copies that it finds fails") {
    Served s("draft-no-uidplus");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE");
    openWatched(s, 4);
    listWithRoles(s, 5);
    putHandoff(s.store, PrMailHandoffKind_Draft,
        "Message-ID: <u1@example.com>\r\nDate: Sat, 5 Dec 2026 09:00:00 +0000\r\n\r\none\r\n");
    prNetNullRun(s.net);
    CHECK(s.take() == "A6 SELECT \"Drafts\"\r\n");
    s.serve("* 1 EXISTS\r\n* OK [UIDVALIDITY 9] ok\r\nA6 OK selected\r\n");
    CHECK(s.take() == "A7 UID SEARCH HEADER \"Message-ID\" \"<u1@example.com>\"\r\n");
    s.serve("* SEARCH 3\r\nA7 OK searched\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A8 APPEND \"Drafts\" (\\Seen \\Draft) {"));
    s.serve("A8 OK appended\r\n");
    // An expunge would take every message marked deleted, another client's among them: the engine marks none.
    REQUIRE(s.finishedWork(PrMailWork_Append) != nullptr);
    CHECK(s.finishedWork(PrMailWork_Append)->status == PrStatus_Ok);
    openWatched(s, 9);
    PrMailOperation discard = mailEngineDiscardDraft(s.engine, "u1@example.com");
    prNetNullRun(s.net);
    CHECK(s.take() == "A10 SELECT \"Drafts\"\r\n");
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 9] ok\r\nA10 OK selected\r\n");
    CHECK(s.take() == "A11 UID SEARCH HEADER \"Message-ID\" \"<u1@example.com>\"\r\n");
    s.serve("* SEARCH 3 4\r\nA11 OK searched\r\n");
    CHECK(!prStringContains(s.take().view(), "STORE"));
    REQUIRE(s.finished(discard) != nullptr);
    CHECK(s.finished(discard)->status == PrStatus_Io);
    CHECK(s.finished(discard)->text == "the server cannot delete messages alone");
}

TEST_CASE("an engine discards a draft's copies from Drafts, after the appends made before it, and fails a discard that "
        "the server refuses") {
    Served s("discard-asked");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    openWatched(s, 4);
    listWithRoles(s, 5);
    // An append goes, and the discard asked after it waits for it.
    putHandoff(s.store, PrMailHandoffKind_Draft,
        "Message-ID: <d10@example.com>\r\nDate: Sat, 5 Dec 2026 09:00:00 +0000\r\n\r\none\r\n");
    PrMailOperation discard = mailEngineDiscardDraft(s.engine, "<d10@example.com>");
    REQUIRE(discard != 0);
    prNetNullRun(s.net);
    CHECK(s.take() == "A6 SELECT \"Drafts\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 9] ok\r\nA6 OK selected\r\n");
    CHECK(s.take() == "A7 UID SEARCH HEADER \"Message-ID\" \"<d10@example.com>\"\r\n");
    s.serve("* SEARCH\r\nA7 OK searched\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A8 APPEND \"Drafts\" (\\Seen \\Draft) {76+}\r\n"));
    s.serve("A8 OK [APPENDUID 9 3] appended\r\n");
    // Then the discard finds the copy that the append left, and removes it.
    CHECK(s.take() == "A9 UID SEARCH HEADER \"Message-ID\" \"<d10@example.com>\"\r\n");
    s.serve("* SEARCH 3\r\nA9 OK searched\r\n");
    CHECK(s.take() == "A10 UID STORE 3 +FLAGS.SILENT (\\Deleted)\r\nA11 UID EXPUNGE 3\r\n");
    s.serve("A10 OK stored\r\n* VANISHED 3\r\nA11 OK expunged\r\n");
    REQUIRE(s.finished(discard) != nullptr);
    CHECK(s.finished(discard)->status == PrStatus_Ok);
    CHECK(s.finished(discard)->work == PrMailWork_DiscardDraft);
    // A discard whose removal the server refuses fails, and says why: the copy stays, a duplicate the user may delete.
    PrMailOperation refused = mailEngineDiscardDraft(s.engine, "d11@example.com");
    prNetNullRun(s.net);
    CHECK(s.take() == "A12 SELECT \"INBOX\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\nA12 OK selected\r\n");
    CHECK(s.take() == "A13 SELECT \"Drafts\"\r\n");
    s.serve("* 1 EXISTS\r\n* OK [UIDVALIDITY 9] ok\r\nA13 OK selected\r\n");
    CHECK(s.take() == "A14 UID SEARCH HEADER \"Message-ID\" \"<d11@example.com>\"\r\n");
    s.serve("* SEARCH 4\r\nA14 OK searched\r\n");
    CHECK(s.take() == "A15 UID STORE 4 +FLAGS.SILENT (\\Deleted)\r\nA16 UID EXPUNGE 4\r\n");
    s.serve("A15 NO [CANNOT] not here\r\nA16 NO [CANNOT] not here\r\n");
    REQUIRE(s.finished(refused) != nullptr);
    CHECK(s.finished(refused)->status == PrStatus_Io);
    CHECK(s.finished(refused)->text == "not here");
}

TEST_CASE("an append to a folder that does not open holds its handoff, with the server's reason") {
    Served s("draft-unopened");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    openWatched(s, 4);
    listWithRoles(s, 5);
    putHandoff(s.store, PrMailHandoffKind_Draft,
        "Message-ID: <d3@example.com>\r\nDate: Sat, 5 Dec 2026 09:00:00 +0000\r\n\r\nhi\r\n");
    prNetNullRun(s.net);
    CHECK(s.take() == "A6 SELECT \"Drafts\"\r\n");
    s.serve("A6 NO no access\r\n");
    String rest = s.take();
    CHECK(prStringFind(rest.view(), "APPEND") == rest.view().size);
    CHECK(handoffsOf(s.store) == "d3 draft held no access\n");
    REQUIRE(s.finishedWork(PrMailWork_Append) != nullptr);
    CHECK(s.finishedWork(PrMailWork_Append)->status != PrStatus_Ok);
}

TEST_CASE("an engine appends a Sent handoff to the Sent folder that the listing names, and holds one that the server "
        "refuses for good, which it does not append again") {
    Served s("sent-copy");
    // A server without IDLE, so that the engine waits in INBOX without a command.
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    openWatched(s, 4);
    listWithRoles(s, 5);
    putHandoff(s.store, PrMailHandoffKind_Sent, "Message-ID: <s1@example.com>\r\n\r\nbytes\r\n");
    prNetNullRun(s.net);
    CHECK(s.take() == "A6 SELECT \"Sent\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 4] ok\r\nA6 OK selected\r\n");
    CHECK(s.take() == "A7 UID SEARCH HEADER \"Message-ID\" \"<s1@example.com>\"\r\n");
    s.serve("* SEARCH\r\nA7 OK searched\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A8 APPEND \"Sent\" (\\Seen) {"));
    s.serve("A8 OK appended\r\n");
    REQUIRE(s.finishedWork(PrMailWork_Append) != nullptr);
    CHECK(s.finishedWork(PrMailWork_Append)->status == PrStatus_Ok);
    CHECK(s.finishedWork(PrMailWork_Append)->folder == "Sent");
    CHECK(handoffsOf(s.store).isEmpty());
    openWatched(s, 9);
    // A refusal for good holds the handoff, and the engine does not append it again, not even on the next connection.
    putHandoff(s.store, PrMailHandoffKind_Sent, "Message-ID: <s2@example.com>\r\n\r\nbytes\r\n");
    prNetNullRun(s.net);
    CHECK(s.take() == "A10 SELECT \"Sent\"\r\n");
    s.serve("* 1 EXISTS\r\n* OK [UIDVALIDITY 4] ok\r\nA10 OK selected\r\n");
    CHECK(s.take() == "A11 UID SEARCH HEADER \"Message-ID\" \"<s2@example.com>\"\r\n");
    s.serve("* SEARCH\r\nA11 OK searched\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A12 APPEND \"Sent\" (\\Seen) {"));
    s.serve("A12 NO [CANNOT] not allowed\r\n");
    CHECK(s.finishedWork(PrMailWork_Append)->status == PrStatus_Io);
    CHECK(s.finishedWork(PrMailWork_Append)->text == "not allowed");
    CHECK(handoffsOf(s.store) == "s2 sent held not allowed\n");
    // The engine goes back to wait in INBOX.
    CHECK(s.take() == "A13 SELECT \"INBOX\"\r\n");
    mailEngineReconnect(s.engine);
    prNetNullRun(s.net);
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
    s.serve("A1 OK [CAPABILITY IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS] signed in\r\n");
    CHECK(s.take() == "A2 ENABLE IMAP4rev2\r\nA3 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("A2 OK\r\n* LIST () \"/\" INBOX\r\n* LIST (\\Sent) \"/\" Sent\r\nA3 OK listed\r\n");
    openWatched(s, 4);
    CHECK(s.take() == "");
}

TEST_CASE("handoffs written before the engine signs in go once the listing names their folders, and one whose folder "
        "it does not name is held") {
    Served s("handoffs-listed");
    putHandoff(s.store, PrMailHandoffKind_Draft, "Message-ID: <early@example.com>\r\n\r\ndraft\r\n");
    putHandoff(s.store, PrMailHandoffKind_Sent, "Message-ID: <copy@example.com>\r\n\r\nsent\r\n");
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
    s.serve("A1 OK [CAPABILITY IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS] signed in\r\n");
    // Nothing goes before the listing.
    CHECK(s.take() == "A2 ENABLE IMAP4rev2\r\nA3 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("A2 OK\r\n* LIST () \"/\" INBOX\r\n* LIST (\\Drafts) \"/\" Drafts\r\nA3 OK listed\r\n");
    CHECK(handoffsOf(s.store) == "early draft\ncopy sent held the account has no Sent folder\n");
    CHECK(s.take() == "A4 SELECT \"Drafts\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 9] ok\r\nA4 OK selected\r\n");
    CHECK(s.take() == "A5 UID SEARCH HEADER \"Message-ID\" \"<early@example.com>\"\r\n");
    s.serve("* SEARCH\r\nA5 OK searched\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A6 APPEND \"Drafts\""));
    s.serve("A6 OK appended\r\n");
    CHECK(handoffsOf(s.store) == "copy sent held the account has no Sent folder\n");
}

TEST_CASE("an append whose APPEND went unanswered goes again on the next connection, and deletes the copy that the first left") {
    Served s("append-unanswered");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    openWatched(s, 4);
    listWithRoles(s, 5);
    putHandoff(s.store, PrMailHandoffKind_Sent,
        "Message-ID: <first@example.com>\r\nDate: Sat, 5 Dec 2026 09:00:00 +0000\r\n\r\nbody\r\n");
    prNetNullRun(s.net);
    CHECK(s.take() == "A6 SELECT \"Sent\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 4] ok\r\nA6 OK selected\r\n");
    s.take();
    s.serve("* SEARCH\r\nA7 OK searched\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A8 APPEND \"Sent\" (\\Seen) {"));
    // The connection goes before the server answers: the server may hold the message already.
    prNetStreamDestroy(s.server);
    s.server = nullptr;
    prNetNullRun(s.net);
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
    s.serve("A1 OK [CAPABILITY IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS] signed in\r\n");
    CHECK(s.take() == "A2 ENABLE IMAP4rev2\r\nA3 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n"
        "A4 SELECT \"Sent\"\r\n");
    s.serve("A2 OK\r\n* LIST () \"/\" INBOX\r\n* LIST (\\Sent) \"/\" Sent\r\nA3 OK listed\r\n"
        "* 1 EXISTS\r\n* OK [UIDVALIDITY 4] ok\r\nA4 OK selected\r\n");
    CHECK(s.take() == "A5 UID SEARCH HEADER \"Message-ID\" \"<first@example.com>\"\r\n");
    s.serve("* SEARCH 1\r\nA5 OK searched\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A6 APPEND \"Sent\" (\\Seen) {"));
    s.serve("A6 OK [APPENDUID 4 2] appended\r\n");
    CHECK(s.take() == "A7 UID STORE 1 +FLAGS.SILENT (\\Deleted)\r\nA8 UID EXPUNGE 1\r\n");
    s.serve("A7 OK\r\n* VANISHED 1\r\nA8 OK\r\n");
    CHECK(handoffsOf(s.store).isEmpty());
    CHECK(s.finishedWork(PrMailWork_Append)->status == PrStatus_Ok);
}

TEST_CASE("an engine syncs a folder that mail arrived in once it opens it again, not fetching every message") {
    Served s("arrivals-reopened");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    // A message arrives in INBOX as IDLE ends, and Trash opens before INBOX opens again.
    s.serve("* 3 EXISTS\r\nA6 OK\r\n");
    CHECK(s.take() == "A7 SELECT \"Trash\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\nA7 OK\r\n");
    CHECK(s.take() == "A8 SELECT \"INBOX\"\r\n");
    s.serve("* 3 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 13] ok\r\nA8 OK\r\n");
    String sent = s.take();
    CHECK(prStringFind(sent.view(), "UID FETCH 1:*") == sent.view().size);
}

TEST_CASE("an engine settles once a folder that mail arrived in opens again with nothing to read") {
    Served s("arrivals-reopened-empty");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    // A message arrives in INBOX as IDLE ends, and Trash opens before INBOX opens again, empty by then.
    s.serve("* 3 EXISTS\r\nA6 OK\r\n");
    CHECK(s.take() == "A7 SELECT \"Trash\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\nA7 OK\r\n");
    CHECK(s.take() == "A8 SELECT \"INBOX\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 13] ok\r\nA8 OK\r\n");
    // The sync that the arrivals became has nothing to read, so it finishes, and the engine waits in INBOX again.
    CHECK(s.take() == "A9 IDLE\r\n");
}

TEST_CASE("an engine whose server breaks each connection at the same response reports each loss as a failure") {
    Served s("poison");
    PrMailOperation sync = 0;
    for (uint32_t round = 1; round <= 3; ++round) {
        CAPTURE(round);
        // The listing succeeds on each connection, which proves nothing: the sync's response breaks each one. Once the
        // sync waits, the engine asks for its folder along with the listing.
        if (sync == 0) {
            signIn(s);
            CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
            sync = mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
        } else {
            s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
            CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
            s.serve("A1 OK [CAPABILITY IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE IDLE MOVE UIDPLUS] signed in\r\n");
            CHECK(s.take() == "A2 ENABLE IMAP4rev2\r\nA3 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n"
                "A4 SELECT \"INBOX\"\r\n");
            s.serve("* ENABLED IMAP4rev2\r\nA2 OK enabled\r\n* LIST (\\HasNoChildren) \"/\" INBOX\r\nA3 OK listed\r\n");
        }
        s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 12] ok\r\nA4 OK selected\r\n");
        CHECK(s.take() == "A5 FETCH 1:2 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
        uint32_t connects = s.connects;
        s.serve("* 1 FETCH (UID\r\n");
        prNetNullRun(s.net);
        // No connection did all of its work, so each loss is a failure, which waits for the owner.
        CHECK(lastState(s).state == PrMailState_Offline);
        CHECK(lastState(s).status == PrStatus_Io);
        mailEngineCheck(s.engine);
        prNetNullRun(s.net);
        CHECK(s.connects == connects);
        mailEngineConnect(s.engine);
        prNetNullRun(s.net);
        CHECK(s.connects == connects + 1);
    }
    CHECK(s.finished(sync) == nullptr);
}

TEST_CASE("an engine whose server never greets it gives up the connection at the second check, as a failure") {
    Served s("never-greets");
    CHECK(s.connects == 1);
    mailEngineCheck(s.engine);
    prNetNullRun(s.net);
    CHECK(lastState(s).state == PrMailState_Connecting);
    mailEngineCheck(s.engine);
    prNetNullRun(s.net);
    CHECK(lastState(s).state == PrMailState_Offline);
    CHECK(lastState(s).status == PrStatus_Io);
    // It waits for its owner, who paces the next.
    CHECK(s.connects == 1);
    mailEngineCheck(s.engine);
    prNetNullRun(s.net);
    CHECK(s.connects == 1);
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    CHECK(s.connects == 2);
}

TEST_CASE("an engine reports the loss of a connection that did all of its work as no failure, and never reconnects by itself") {
    Served s("settled");
    // A connection is lost after it signs in, before it does its work: a failure.
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    s.take();
    s.serve("A1 OK [CAPABILITY IMAP4rev2 LIST-STATUS] signed in\r\n");
    s.take();
    prNetStreamDestroy(s.server);
    s.server = nullptr;
    prNetNullRun(s.net);
    CHECK(lastState(s).status == PrStatus_Io);
    // A check does not connect it: its owner does.
    mailEngineCheck(s.engine);
    prNetNullRun(s.net);
    CHECK(s.connects == 1);
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    REQUIRE(s.connects == 2);
    // The next one does all of its work, and its loss, as the server closes it, is none.
    signIn(s);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 1] ok\r\nA4 OK selected\r\n");
    CHECK(s.take() == "A5 IDLE\r\n");
    s.serve("+ idling\r\n");
    prNetStreamDestroy(s.server);
    s.server = nullptr;
    prNetNullRun(s.net);
    CHECK(lastState(s).state == PrMailState_Offline);
    CHECK(lastState(s).status == PrStatus_Ok);
    CHECK(s.connects == 2);
}

TEST_CASE("an engine whose IDLE the server refuses does not ask again on that connection") {
    Served s("idle-refused");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("A6 NO not here\r\n");
    CHECK(s.take() == "");
}

TEST_CASE("an engine ignores a FETCH of a message that EXISTS never reported, whatever its number") {
    Served s("fetch-past");
    signIn(s);
    syncInbox(s, 4);
    s.serve("* 4000000000 FETCH (UID 99 FLAGS ())\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "*newer older");
}

TEST_CASE("an engine keeps no message of a folder that a listing removed while its summaries were read") {
    Served s("unlisted-open");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 SELECT \"Trash\"\r\n");
    s.serve("* 1 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\n* OK [UIDNEXT 2] ok\r\nA7 OK selected\r\n");
    CHECK(s.take() == "A8 FETCH 1:1 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    // Another client deletes the folder: a listing no longer names it, and then the summary that was asked for comes.
    mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    CHECK(s.take() == "A9 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* LIST () \"/\" INBOX\r\nA9 OK listed\r\n");
    s.serve(format("{}A8 OK fetched\r\n", summaryOf(1, 1, "", "gone", 1)));
    CHECK(subjectsOf(s.store, "Trash") == "");
}

TEST_CASE("an engine keeps no message of an open folder under a folder of its name that another client made since") {
    Served s("renamed-open");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 SELECT \"Trash\"\r\n");
    s.serve("* 1 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\n* OK [UIDNEXT 2] ok\r\nA7 OK selected\r\n");
    CHECK(s.take() == "A8 FETCH 1:1 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    // Another client renames the open folder away and makes a new one of its name: one listing no longer names it, the
    // next names the new one, and then the summary of the renamed folder's message comes.
    mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    CHECK(s.take() == "A9 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* LIST () \"/\" INBOX\r\nA9 OK listed\r\n");
    mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    CHECK(s.take() == "A10 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* LIST () \"/\" INBOX\r\n* LIST (\\Trash) \"/\" Trash\r\nA10 OK listed\r\n");
    s.serve(format("{}A8 OK fetched\r\n", summaryOf(1, 1, "", "renamed", 1)));
    CHECK(subjectsOf(s.store, "Trash") == "");
}

TEST_CASE("an engine fails an edit of a folder whose messages the server renumbered since it was asked") {
    Served s("renumbered");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 SELECT \"Trash\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\nA7 OK\r\n");
    // With nothing left to do, the engine opens INBOX again to wait in.
    CHECK(s.take() == "A8 SELECT \"INBOX\"\r\n");

    // The change is made under INBOX's UIDVALIDITY 7. When INBOX opens, the server reports 8, so UID 11 may name
    // another message: the change is dropped, not sent, and the store forgets the messages of the old numbering.
    uint64_t change = setFlagsOf(s.engine, s.store, "INBOX", 11, PrMailFlag_Seen, 0);
    REQUIRE(change != 0);
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 8] ok\r\n* OK [UIDNEXT 3] ok\r\nA8 OK\r\n");
    String sent = s.take();
    CHECK(prStringFind(sent.view(), "STORE") == sent.view().size);
    bool dropped = false;
    for (const Seen& seen : s.events) {
        if (seen.kind == PrMailEventKind_Finished && seen.operation == change)
            dropped = seen.status == PrStatus_NotFound;
    }
    CHECK(dropped);
    CHECK(subjectsOf(s.store, "INBOX") == "");
}

TEST_CASE("an engine keeps a folder whose opening reports no UIDVALIDITY as it was, and makes its edits") {
    Served s("no-uidvalidity");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 SELECT \"Trash\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\nA7 OK\r\n");
    CHECK(s.take() == "A8 SELECT \"INBOX\"\r\n");
    // The change is made under INBOX's UIDVALIDITY 7, and INBOX opens without one, as IMAP requires of a server.
    uint64_t change = setFlagsOf(s.engine, s.store, "INBOX", 11, PrMailFlag_Seen, 0);
    REQUIRE(change != 0);
    s.serve("* 2 EXISTS\r\n* OK [UIDNEXT 13] ok\r\nA8 OK\r\n");
    CHECK(prStringContains(s.take().view(), "UID STORE 11 +FLAGS (\\Seen)"));
    for (const Seen& seen : s.events)
        CHECK_FALSE((seen.kind == PrMailEventKind_Finished && seen.operation == change));
    // The folder keeps its messages, under the UIDVALIDITY that it had.
    CHECK(subjectsOf(s.store, "INBOX") != "");
}

TEST_CASE("an engine fails an edit of a folder that the server will not open, and makes one of a busy folder later") {
    // Plays the engine reopening INBOX with a change to it waiting, which the server refuses to open with `refusal`,
    // and returns the edit's Finished event.
    auto refused = [](Served& s, PrStringView refusal) {
        signIn(s);
        syncInbox(s, 4);
        CHECK(s.take() == "A6 IDLE\r\n");
        s.serve("+ idling\r\n");
        mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
        CHECK(s.take() == "DONE\r\n");
        s.serve("A6 OK\r\n");
        CHECK(s.take() == "A7 SELECT \"Trash\"\r\n");
        s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\nA7 OK\r\n");
        CHECK(s.take() == "A8 SELECT \"INBOX\"\r\n");
        uint64_t change = setFlagsOf(s.engine, s.store, "INBOX", 11, PrMailFlag_Seen, 0);
        REQUIRE(change != 0);
        s.serve(format("A8 {}\r\n", refusal));
        Seen sent{};
        for (const Seen& seen : s.events) {
            if (seen.kind == PrMailEventKind_Finished && seen.operation == change)
                sent = seen;
        }
        return sent;
    };
    {
        // A refusal for good fails the edit.
        Served s("refused-folder");
        Seen sent = refused(s, "NO no such folder");
        CHECK(sent.status == PrStatus_NotFound);
    }
    {
        // A busy folder drops the connection: the edit waits, and goes once the owner connects again.
        Served s("busy-folder");
        Seen sent = refused(s, "NO [INUSE] busy");
        CHECK(sent.kind != PrMailEventKind_Finished);
        CHECK(lastState(s).state == PrMailState_Offline);
        CHECK(lastState(s).text == "busy");
        reconnect(s);
        CHECK(s.take() == "A5 UID STORE 11 +FLAGS (\\Seen)\r\n");
    }
}

TEST_CASE("an engine tells its owner why the server would not open the folder that it watches") {
    Served s("watch-refused");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("A4 NO [CANNOT] the folder is gone\r\n");
    // No operation waited for the folder, so the engine's own watch reports it.
    bool told = false;
    for (const Seen& seen : s.events)
        told = told || (seen.kind == PrMailEventKind_Finished && seen.operation == 0 && seen.status != PrStatus_Ok &&
            seen.folder == "INBOX" && seen.text == "the folder is gone");
    CHECK(told);
}

TEST_CASE("an engine fails an edit that a limit of the server's refuses, tells its owner, and goes on") {
    Served s("refused-limit");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    uint64_t read = setFlagsOf(s.engine, s.store, "INBOX", 11, PrMailFlag_Seen, 0);
    REQUIRE(read != 0);
    prNetNullRun(s.net);
    CHECK(s.take() == "DONE\r\n");
    uint64_t flagged = setFlagsOf(s.engine, s.store, "INBOX", 10, PrMailFlag_Flagged, 0);
    REQUIRE(flagged != 0);
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 UID STORE 11 +FLAGS (\\Seen)\r\n");
    uint32_t connects = s.connects;
    // The limit stays, so asking again would hold up every later change for good: the change is given up, the owner
    // hears why, and the next change goes on the same connection.
    s.serve("A7 NO [LIMIT] too many flags\r\n");
    bool told = false;
    for (const Seen& seen : s.events)
        told = told || (seen.kind == PrMailEventKind_Finished && seen.operation == read && seen.status != PrStatus_Ok &&
            seen.text == "too many flags");
    CHECK(told);
    CHECK(s.take() == "A8 UID STORE 10 +FLAGS (\\Flagged)\r\n");
    CHECK(s.connects == connects);
}

TEST_CASE("an engine that the server refuses something for now goes offline until its owner connects again, and sends "
        "its changes again, one at a time in their order") {
    Served s("refused-for-now");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    // The user marks a message read, and then unread again. The server is busy for the first, and applies the second.
    uint64_t read = setFlagsOf(s.engine, s.store, "INBOX", 11, PrMailFlag_Seen, 0);
    REQUIRE(read != 0);
    prNetNullRun(s.net);
    CHECK(s.take() == "DONE\r\n");
    uint64_t unread = setFlagsOf(s.engine, s.store, "INBOX", 11, 0, PrMailFlag_Seen);
    REQUIRE(unread != 0);
    s.serve("A6 OK\r\n");
    // The second waits for the first.
    CHECK(s.take() == "A7 UID STORE 11 +FLAGS (\\Seen)\r\n");
    uint32_t connects = s.connects;
    s.serve("A7 NO [UNAVAILABLE] busy\r\n");
    // The engine is Offline with the server's word, and neither edit has finished.
    CHECK(lastState(s).state == PrMailState_Offline);
    CHECK(lastState(s).text == "busy");
    for (const Seen& seen : s.events)
        CHECK((seen.kind != PrMailEventKind_Finished || (seen.operation != read && seen.operation != unread)));
    // It does not connect again on its own, not even for a change that the user makes meanwhile.
    uint64_t flagged = setFlagsOf(s.engine, s.store, "INBOX", 10, PrMailFlag_Flagged, 0);
    REQUIRE(flagged != 0);
    prNetNullRun(s.net);
    CHECK(s.connects == connects);
    // Once its owner connects it, every change goes, one at a time in the order that the user made them, so that the
    // message ends unread, as the user left it.
    reconnect(s);
    CHECK(s.take() == "A5 UID STORE 11 +FLAGS (\\Seen)\r\n");
    s.serve("A5 OK\r\n");
    // The folder's sync, a read, goes beside the changes.
    CHECK(s.take() == "A6 FETCH 1:2 (UID FLAGS)\r\nA7 UID STORE 11 -FLAGS (\\Seen)\r\n");
    s.serve("* 1 FETCH (UID 10 FLAGS (\\Seen))\r\n* 2 FETCH (UID 11 FLAGS (\\Seen))\r\nA6 OK\r\n"
        "* 2 FETCH (UID 11 FLAGS ())\r\nA7 OK\r\n");
    CHECK(s.take() == "A8 UID STORE 10 +FLAGS (\\Flagged)\r\n");
    s.serve("* 1 FETCH (UID 10 FLAGS (\\Seen \\Flagged))\r\nA8 OK\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "*newer older");
    const uint64_t changes[] = {read, unread, flagged};
    for (uint64_t change : changes) {
        CAPTURE(change);
        bool done = false;
        for (const Seen& seen : s.events)
            done = done || (seen.kind == PrMailEventKind_Finished && seen.operation == change &&
                seen.status == PrStatus_Ok);
        CHECK(done);
    }
}

TEST_CASE("an engine that the server refuses something for now and then closes on waits for its owner all the same") {
    Served s("refused-then-closed");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    uint64_t read = setFlagsOf(s.engine, s.store, "INBOX", 11, PrMailFlag_Seen, 0);
    REQUIRE(read != 0);
    prNetNullRun(s.net);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 UID STORE 11 +FLAGS (\\Seen)\r\n");
    // Each time, the server closes before the engine's drop runs; each time, the engine waits with the server's word.
    const char* tag = "A7";
    for (uint32_t round = 0; round < 3; ++round) {
        CAPTURE(round);
        uint32_t connects = s.connects;
        prNetStreamWrite(s.server, prStringBytes(format("{} NO [UNAVAILABLE] busy\r\n* BYE busy\r\n", tag)));
        prNetStreamDestroy(s.server);
        s.server = nullptr;
        prNetNullRun(s.net);
        CHECK(s.connects == connects);
        CHECK(lastState(s).state == PrMailState_Offline);
        CHECK(lastState(s).text == "busy");
        reconnect(s);
        CHECK(s.take() == "A5 UID STORE 11 +FLAGS (\\Seen)\r\n");
        tag = "A5";
    }
    s.serve("A5 OK\r\n");
    bool done = false;
    for (const Seen& seen : s.events)
        done = done || (seen.kind == PrMailEventKind_Finished && seen.operation == read && seen.status == PrStatus_Ok);
    CHECK(done);
}

TEST_CASE("an engine moves a message only once the folder's earlier edits are done, so one refused for now still finds it") {
    Served s("refused-then-moved");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    // The user flags a message, and then moves it to the trash. The move waits for the flag.
    uint64_t flag = setFlagsOf(s.engine, s.store, "INBOX", 11, PrMailFlag_Flagged, 0);
    REQUIRE(flag != 0);
    prNetNullRun(s.net);
    CHECK(s.take() == "DONE\r\n");
    uint64_t move = moveOf(s.engine, s.store, "INBOX", 11, "Trash");
    REQUIRE(move != 0);
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 UID STORE 11 +FLAGS (\\Flagged)\r\n");
    // The server is busy for the flag, which drops the connection before the move goes.
    s.serve("A7 NO [UNAVAILABLE] busy\r\n");
    CHECK(lastState(s).state == PrMailState_Offline);
    // On the next connection the flag goes again, and the move after it, so that the message moves flagged.
    reconnect(s);
    CHECK(s.take() == "A5 UID STORE 11 +FLAGS (\\Flagged)\r\n");
    s.serve("A5 OK\r\n");
    // The folder's sync goes beside it, as on any connection that opens the folder.
    CHECK(s.take() == "A6 FETCH 1:2 (UID FLAGS)\r\nA7 UID MOVE 11 \"Trash\"\r\n");
    s.serve("* 1 FETCH (UID 10 FLAGS (\\Seen))\r\n* 2 FETCH (UID 11 FLAGS (\\Flagged))\r\nA6 OK\r\n"
        "* 2 EXPUNGE\r\nA7 OK moved\r\n");
    const uint64_t changes[] = {flag, move};
    for (uint64_t change : changes) {
        CAPTURE(change);
        bool done = false;
        for (const Seen& seen : s.events)
            done = done || (seen.kind == PrMailEventKind_Finished && seen.operation == change &&
                seen.status == PrStatus_Ok);
        CHECK(done);
    }
}
TEST_CASE("an engine opens another folder only once no command is out, since any may bring news of the open one") {
    Served s("select-quiet");
    signIn(s, "IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    openWatched(s, 4);
    mailEngineListFolders(s.engine, PrMailPriority_Interactive);
    CHECK(prStringStartsWith(s.take().view(), "A5 LIST "));
    mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
    CHECK(s.take() == "");
    // INBOX's news during the listing is INBOX's, and Trash opens after it.
    s.serve("* 1 EXISTS\r\n* LIST () \"/\" INBOX\r\n* LIST (\\Trash) \"/\" Trash\r\nA5 OK listed\r\n");
    CHECK(s.take() == "A6 SELECT \"Trash\"\r\n");
}

TEST_CASE("an engine opens another folder once the open one's commands are done, and runs interactive work first") {
    Served s("priority");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    PrMailOperation background = mailEngineSync(s.engine, "Trash", PrMailPriority_Background);
    PrMailOperation body = fetchBodyOf(s.engine, "INBOX", 10, PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    // The body in the open folder is fetched first, and Trash opens after that.
    CHECK(s.take() == "A7 UID FETCH 10 BODY.PEEK[]\r\n");
    s.serve("* 1 FETCH (UID 10 BODY[] {2}\r\nhi)\r\nA7 OK\r\n");
    CHECK(s.take() == "A8 SELECT \"Trash\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\nA8 OK selected\r\n");
    REQUIRE(s.finished(body) != nullptr);
    REQUIRE(s.finished(background) != nullptr);
    CHECK(s.finished(background)->status == PrStatus_Ok);

    // With nothing left to do, the engine opens INBOX again to wait in, and syncs it, which may have changed meanwhile.
    CHECK(s.take() == "A9 SELECT \"INBOX\"\r\n");
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 12] ok\r\nA9 OK selected\r\n");
    CHECK(s.take() == "A10 FETCH 1:2 (UID FLAGS)\r\n");
    s.serve("* 1 FETCH (UID 10 FLAGS (\\Seen))\r\n* 2 FETCH (UID 11 FLAGS ())\r\nA10 OK\r\n");

    // An operation cancelled before it starts never runs and reports nothing.
    CHECK(s.take() == "A11 IDLE\r\n");
    s.serve("+ idling\r\n");
    PrMailOperation cancelled = mailEngineSync(s.engine, "INBOX", PrMailPriority_Background);
    mailEngineCancel(s.engine, cancelled);
    CHECK(s.take() == "");
    CHECK(s.finished(cancelled) == nullptr);
}

TEST_CASE("an engine credits what the server reports before another folder opens to the folder that it closes") {
    Served s("closing");
    signIn(s);
    syncInbox(s, 4);
    CHECK(subjectsOf(s.store, "INBOX") == "*newer older");
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 SELECT \"Trash\"\r\n");
    // Before Trash opens, the server reports what changed in INBOX: a message arrived, one was read and one went.
    s.serve("* 3 EXISTS\r\n* 2 FETCH (UID 11 FLAGS (\\Seen))\r\n* 1 EXPUNGE\r\n* OK [CLOSED] ok\r\n"
        "* 2 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\n* OK [UIDNEXT 13] ok\r\nA7 OK selected\r\n");
    CHECK(s.take() == "A8 FETCH 1:2 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}{}A8 OK fetched\r\n", summaryOf(2, 12, "", "second", 2), summaryOf(1, 11, "", "first", 1)));
    CHECK(subjectsOf(s.store, "INBOX") == "newer");
    CHECK(subjectsOf(s.store, "Trash") == "*second *first");
}

TEST_CASE("an engine forgets a folder's messages when its UIDVALIDITY changes") {
    Served s("validity");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 SELECT \"Trash\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\nA7 OK selected\r\n");
    // With nothing left to do, the engine opens INBOX again to wait in, and syncs it once it opens.
    CHECK(s.take() == "A8 SELECT \"INBOX\"\r\n");
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    s.serve("* 1 EXISTS\r\n* OK [UIDVALIDITY 8] ok\r\nA8 OK selected\r\n");
    CHECK(s.take() == "A9 FETCH 1:1 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}A9 OK\r\n", summaryOf(1, 1, "", "renumbered", 4)));
    CHECK(subjectsOf(s.store, "INBOX") == "*renumbered");

    // DONE is not sent until the server has started IDLE.
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A10 IDLE\r\n");
    s.serve("+ idling\r\n");
    CHECK(s.take() == "DONE\r\n");
}

TEST_CASE("an engine goes offline when the connection closes, connects again when its owner asks, and stops if refused") {
    Served s("offline");
    signIn(s);
    prNetStreamDestroy(s.server);
    s.server = nullptr;
    prNetNullRun(s.net);
    REQUIRE(!s.events.isEmpty());
    bool offline = false;
    for (const Seen& seen : s.events)
        offline = offline || (seen.kind == PrMailEventKind_State && seen.state == PrMailState_Offline);
    CHECK(offline);
    // Work waits for the owner, who connects the engine.
    uint32_t connects = s.connects;
    PrMailOperation sync = mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    prNetNullRun(s.net);
    CHECK(s.connects == connects);
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    CHECK(s.connects == connects + 1);
    s.serve("* OK [CAPABILITY IMAP4rev2 AUTH=PLAIN SASL-IR] ready\r\n");
    s.take();
    s.serve("A1 NO [AUTHENTICATIONFAILED] wrong password\r\n");
    CHECK(s.events.last().kind == PrMailEventKind_State);
    CHECK(s.events.last().state == PrMailState_Refused);
    CHECK(s.events.last().text == "wrong password");
    CHECK(s.finished(sync) == nullptr);
}

TEST_CASE("an engine does not believe a folder of more messages than any holds, and drops the connection") {
    Served s("exists");
    signIn(s);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 4294967295 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\nA4 OK selected\r\n");
    bool offline = false;
    for (const Seen& seen : s.events)
        offline = offline || (seen.kind == PrMailEventKind_State && seen.state == PrMailState_Offline);
    CHECK(offline);
}

TEST_CASE("an engine of an IMAP4rev1 server without ENABLE enables nothing, and uses CONDSTORE as it goes") {
    Served s("no-enable");
    s.serve("* OK [CAPABILITY IMAP4rev1 SASL-IR AUTH=PLAIN] ready\r\n");
    s.take();
    s.serve("A1 OK [CAPABILITY IMAP4rev1 UTF8=ACCEPT CONDSTORE LIST-STATUS SPECIAL-USE] signed in\r\n");
    CHECK(s.take() == "A2 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* LIST () \"/\" INBOX\r\nA2 OK\r\n");
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A3 SELECT \"INBOX\" (CONDSTORE)\r\n");
}

TEST_CASE("an engine asks Gmail for each message's id, and fetches the bytes of a message in several folders once") {
    Served s("gmail");
    s.serve("* OK [CAPABILITY IMAP4rev1 SASL-IR AUTH=PLAIN] ready\r\n");
    s.take();
    s.serve("A1 OK [CAPABILITY IMAP4rev1 ENABLE UTF8=ACCEPT LIST-STATUS SPECIAL-USE X-GM-EXT-1] signed in\r\n");
    CHECK(s.take() == "A2 ENABLE UTF8=ACCEPT\r\nA3 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("A2 OK\r\n* LIST () \"/\" INBOX\r\n* LIST (\\All) \"/\" \"[Gmail]/All Mail\"\r\nA3 OK\r\n");
    auto syncWith = [&](PrStringView folder, uint32_t command, uint32_t uid) {
        mailEngineSync(s.engine, folder, PrMailPriority_Interactive);
        CHECK(s.take() == format("A{} SELECT \"{}\"\r\n", command, folder));
        s.serve(format("* 1 EXISTS\r\n* OK [UIDVALIDITY 1] ok\r\nA{} OK\r\n", command));
        CHECK(s.take() == format("A{} FETCH 1:1 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE X-GM-MSGID)\r\n", command + 1));
        s.serve(format("* 1 FETCH (UID {} FLAGS () X-GM-MSGID 1278455344230334865 ENVELOPE (NIL \"hi\" NIL NIL NIL NIL "
            "NIL NIL NIL NIL))\r\nA{} OK\r\n", uid, command + 1));
    };
    syncWith("INBOX", 4, 3);
    fetchBodyOf(s.engine, "INBOX", 3, PrMailPriority_Interactive);
    CHECK(s.take() == "A6 UID FETCH 3 BODY.PEEK[]\r\n");
    s.serve("* 1 FETCH (UID 3 BODY[] {5}\r\nhello)\r\nA6 OK\r\n");
    syncWith("[Gmail]/All Mail", 7, 4100);
    // With nothing left to do, the engine opens INBOX again to wait in.
    CHECK(s.take() == "A9 SELECT \"INBOX\"\r\n");

    // The message in All Mail is the same as the one in INBOX, whose body is stored, so nothing is fetched and no
    // folder opens.
    PrMailOperation fetch = fetchBodyOf(s.engine, "INBOX", 3, PrMailPriority_Interactive);
    PrMailOperation other = fetchBodyOf(s.engine, "[Gmail]/All Mail", 4100, PrMailPriority_Interactive);
    CHECK(s.take() == "");
    REQUIRE(s.finished(fetch) != nullptr);
    REQUIRE(s.finished(other) != nullptr);
    PrMailView* view = prMailStoreView(s.store);
    PrByteView body{};
    REQUIRE(prMailViewBody(view, kAccount, "[Gmail]/All Mail", 4100, &body));
    CHECK(prStringFromBytes(body) == "hello");
    prMailViewRelease(view);
}

TEST_CASE("an engine sends a change to many messages as one set, and fetches many messages' bytes a chunk at a time") {
    Served s("many");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");

    // An edit lists its messages as UID ranges.
    const uint32_t both[] = {11, 10, 99};
    mailEngineSetFlags(s.engine, "INBOX", numberingOf(s.store, "INBOX"), both, 3, PrMailFlag_Flagged, 0);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 UID STORE 10:11,99 +FLAGS (\\Flagged)\r\n");
    s.serve("* 1 FETCH (UID 10 FLAGS (\\Seen \\Flagged))\r\n* 2 FETCH (UID 11 FLAGS (\\Flagged))\r\nA7 OK\r\n");

    // Both bodies are fetched in one command, because there are few, and each is reported as it arrives.
    PrMailOperation fetch = mailEngineFetchBodies(s.engine, "INBOX", both, 2, PrMailPriority_Background);
    CHECK(s.take() == "A8 IDLE\r\n");
    s.serve("+ idling\r\n");
    CHECK(s.take() == "DONE\r\n");
    s.serve("A8 OK\r\n");
    CHECK(s.take() == "A9 UID FETCH 11,10 BODY.PEEK[]\r\n");
    s.serve("* 2 FETCH (UID 11 BODY[] {3}\r\nnew)\r\n* 1 FETCH (UID 10 BODY[] {3}\r\nold)\r\nA9 OK\r\n");
    REQUIRE(s.finished(fetch) != nullptr);
    uint32_t bodies = 0;
    bool downloaded = false;
    for (const Seen& seen : s.events) {
        bodies += seen.kind == PrMailEventKind_Body ? 1 : 0;
        downloaded = downloaded ||
            (seen.kind == PrMailEventKind_Progress && seen.phase == PrMailPhase_Downloading && seen.done == 2 &&
                seen.total == 2);
    }
    CHECK(bodies == 2);
    CHECK(downloaded);

    // A body removed locally is fetched again when requested; a stored body is not.
    CHECK(prMailStorePurge(s.store, kAccount, "INBOX", both, 3) == 2);
    CHECK(prMailStorePurge(s.store, kAccount, "INBOX", both, 3) == 0);
    const uint32_t older[] = {10};
    CHECK(s.take() == "A10 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineFetchBodies(s.engine, "INBOX", older, 1, PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A10 OK\r\n");
    CHECK(s.take() == "A11 UID FETCH 10 BODY.PEEK[]\r\n");
    s.serve("* 1 FETCH (UID 10 BODY[] {3}\r\nold)\r\nA11 OK\r\n");
    PrMailView* view = prMailStoreView(s.store);
    PrMailSummary summary;
    REQUIRE(prMailViewMessage(view, kAccount, "INBOX", 10, &summary));
    CHECK(summary.bodyKept);
    REQUIRE(prMailViewMessage(view, kAccount, "INBOX", 11, &summary));
    CHECK(!summary.bodyKept);
    CHECK((summary.flags & PrMailFlag_Flagged) != 0);
    uint32_t uids[4] = {};
    CHECK(prMailViewMessageUids(view, kAccount, "INBOX", 0, 4, uids) == 2);
    CHECK(uids[0] == 11);
    CHECK(uids[1] == 10);
    CHECK(prMailViewMessageIndex(view, kAccount, "INBOX", 10) == 1);
    CHECK(prMailViewMessageIndex(view, kAccount, "INBOX", 12) == kPrMailNone);
    prMailViewRelease(view);

    // Moving many messages sends their UIDs as ranges.
    CHECK(s.take() == "A12 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineMove(s.engine, "INBOX", numberingOf(s.store, "INBOX"), both, 2, "Trash");
    CHECK(s.take() == "DONE\r\n");
    s.serve("A12 OK\r\n");
    CHECK(s.take() == "A13 UID MOVE 10:11 \"Trash\"\r\n");
    // The messages leave the store once the server reports them gone.
    CHECK(subjectsOf(s.store, "INBOX") != "");
    s.serve("* 1 EXPUNGE\r\n* 1 EXPUNGE\r\nA13 OK\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "");
}

TEST_CASE("an engine of a CONDSTORE server reads again only what changed since the folder was last kept whole") {
    Served s("condstore");
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    s.take();
    // Like iCloud, the server has LIST-STATUS but not SPECIAL-USE, so the listing requests only the counts.
    s.serve("A1 OK [CAPABILITY IMAP4rev2 LIST-STATUS MOVE UIDPLUS CONDSTORE] signed in\r\n");
    CHECK(s.take() == "A2 ENABLE IMAP4rev2 CONDSTORE\r\nA3 LIST \"\" \"*\" RETURN (STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* ENABLED IMAP4rev2 CONDSTORE\r\nA2 OK\r\n* LIST () \"/\" INBOX\r\n* LIST () \"/\" Trash\r\nA3 OK\r\n");
    // The first sync fetches every message's summary.
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 12] ok\r\n* OK [HIGHESTMODSEQ 100] ok\r\nA4 OK\r\n");
    CHECK(s.take() == "A5 FETCH 1:2 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}{}A5 OK\r\n", summaryOf(2, 11, "", "newer", 2), summaryOf(1, 10, "\\Seen", "older", 1)));
    // Opens another folder, and then INBOX again, whose SELECT reports its state.
    auto reopen = [&](uint32_t command, PrStringView state) {
        mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
        CHECK(s.take() == format("A{} SELECT \"Trash\"\r\n", command));
        s.serve(format("* 0 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\nA{} OK\r\n", command));
        mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
        CHECK(s.take() == format("A{} SELECT \"INBOX\"\r\n", command + 1));
        s.serve(format("{}* OK [UIDVALIDITY 7] ok\r\nA{} OK\r\n", state, command + 1));
    };

    // One flag changed, so only that message is fetched.
    reopen(6, "* 2 EXISTS\r\n* OK [UIDNEXT 12] ok\r\n* OK [HIGHESTMODSEQ 105] ok\r\n");
    CHECK(s.take() == "A8 UID FETCH 1:* (UID FLAGS) (CHANGEDSINCE 100)\r\n");
    s.serve("* 1 FETCH (UID 10 FLAGS () MODSEQ (104))\r\nA8 OK\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "*newer *older");

    // Nothing changed, so nothing is fetched.
    reopen(9, "* 2 EXISTS\r\n* OK [UIDNEXT 12] ok\r\n* OK [HIGHESTMODSEQ 105] ok\r\n");
    CHECK(s.take() == "");
    CHECK(subjectsOf(s.store, "INBOX") == "*newer *older");

    // A message arrived and another was expunged, so the engine searches the UIDs and fetches the new message's
    // summary.
    reopen(11, "* 2 EXISTS\r\n* OK [UIDNEXT 14] ok\r\n* OK [HIGHESTMODSEQ 110] ok\r\n");
    CHECK(s.take() == "A13 UID FETCH 1:* (UID FLAGS) (CHANGEDSINCE 105)\r\nA14 UID SEARCH RETURN (ALL) ALL\r\n");
    s.serve("* 2 FETCH (UID 13 FLAGS () MODSEQ (109))\r\nA13 OK\r\n* ESEARCH (TAG \"A14\") UID ALL 10,13\r\nA14 OK\r\n");
    CHECK(s.take() == "A15 UID FETCH 13 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}A15 OK\r\n", summaryOf(2, 13, "", "newest", 3)));
    CHECK(subjectsOf(s.store, "INBOX") == "*newest *older");
    PrMailView* view = prMailStoreView(s.store);
    PrMailFolder inbox{};
    REQUIRE(prMailViewFindFolder(view, kAccount, "INBOX", &inbox));
    CHECK(inbox.messages == 2);
    CHECK(inbox.unseen == 2);
    prMailViewRelease(view);
}

TEST_CASE("an engine keeps the place of a message that arrives while its search of the folder's UIDs runs") {
    Served s("search-arrival");
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    s.take();
    s.serve("A1 OK [CAPABILITY IMAP4rev2 LIST-STATUS MOVE UIDPLUS CONDSTORE] signed in\r\n");
    s.take();
    s.serve("* ENABLED IMAP4rev2 CONDSTORE\r\nA2 OK\r\n* LIST () \"/\" INBOX\r\n* LIST () \"/\" Trash\r\nA3 OK\r\n");
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 12] ok\r\n* OK [HIGHESTMODSEQ 100] ok\r\nA4 OK\r\n");
    CHECK(s.take() == "A5 FETCH 1:2 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}{}A5 OK\r\n", summaryOf(2, 11, "\\Seen", "newer", 2), summaryOf(1, 10, "\\Seen", "older", 1)));
    mailEngineSync(s.engine, "Trash", PrMailPriority_Interactive);
    CHECK(s.take() == "A6 SELECT \"Trash\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 3] ok\r\nA6 OK\r\n");
    // A message arrived meanwhile, so the engine searches INBOX's UIDs. Another arrives while it does, after the server
    // found the two that the search names.
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A7 SELECT \"INBOX\"\r\n");
    s.serve("* 3 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 13] ok\r\n* OK [HIGHESTMODSEQ 101] ok\r\nA7 OK\r\n");
    CHECK(s.take() == "A8 UID FETCH 1:* (UID FLAGS) (CHANGEDSINCE 100)\r\nA9 UID SEARCH RETURN (ALL) ALL\r\n");
    s.serve("* 3 FETCH (UID 12 FLAGS () MODSEQ (101))\r\nA8 OK\r\n* 4 EXISTS\r\n"
        "* ESEARCH (TAG \"A9\") UID ALL 10:12\r\nA9 OK\r\n");
    // The engine knows the later message's place, but not its UID, so it reads the UIDs again, and then fetches each
    // new message's summary.
    for (uint32_t round = 0; round < 4; ++round) {
        String sent = s.take();
        if (sent.isEmpty())
            break;
        String answers;
        for (PrStringView rest = sent.view(); !rest.isEmpty();) {
            size_t end = prStringFind(rest, "\r\n");
            PrStringView line = prStringHead(rest, end);
            rest = prStringFrom(rest, end + 2);
            PrStringView tag = prStringHead(line, prStringFindByte(line, ' '));
            if (prStringContains(line, "ENVELOPE") && prStringContains(line, " 12 "))
                answers.append(summaryOf(3, 12, "", "third", 3));
            else if (prStringContains(line, "ENVELOPE"))
                answers.append(summaryOf(4, 13, "", "fourth", 4));
            else if (prStringContains(line, "UID SEARCH"))
                answers.append(format("* ESEARCH (TAG \"{}\") UID ALL 10:13\r\n", tag));
            answers.append(format("{} OK\r\n", tag));
        }
        s.serve(answers);
    }
    CHECK(subjectsOf(s.store, "INBOX") == "*fourth *third newer older");
}

TEST_CASE("an engine's quick sync keeps the open folder's map through a move's expunge") {
    Served s("quick");
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    s.take();
    s.serve("A1 OK [CAPABILITY IMAP4rev2 LIST-STATUS MOVE UIDPLUS CONDSTORE] signed in\r\n");
    s.take();
    s.serve("* ENABLED IMAP4rev2 CONDSTORE\r\nA2 OK\r\n* LIST () \"/\" INBOX\r\n* LIST () \"/\" Trash\r\nA3 OK\r\n");
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 12] ok\r\n* OK [HIGHESTMODSEQ 100] ok\r\nA4 OK\r\n");
    CHECK(s.take() == "A5 FETCH 1:2 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}{}A5 OK\r\n", summaryOf(2, 11, "", "newer", 2), summaryOf(1, 10, "\\Seen", "older", 1)));

    // A sync of the open folder asks only for the flags changed since the last sync, since a server need not report
    // what other clients change, and the folder's map stands.
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A6 UID FETCH 1:* (UID FLAGS) (CHANGEDSINCE 100)\r\n");
    s.serve("* 1 FETCH (UID 10 FLAGS ())\r\nA6 OK\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "*newer *older");

    // The user moves a message, and a sync of the folder starts before the server reports the move's EXPUNGE. The sync
    // keeps the folder's map, so the EXPUNGE removes the moved message, and not the one after it.
    CHECK(moveOf(s.engine, s.store, "INBOX", 10, "Trash") != 0);
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A7 UID MOVE 10 \"Trash\"\r\nA8 UID FETCH 1:* (UID FLAGS) (CHANGEDSINCE 100)\r\n");
    s.serve("* 1 EXPUNGE\r\nA7 OK moved\r\nA8 OK\r\n");
    CHECK(s.take() == "");
    CHECK(subjectsOf(s.store, "INBOX") == "*newer");

    // A refused edit of flags leaves the store as the server reported it, and reads nothing again.
    CHECK(setFlagsOf(s.engine, s.store, "INBOX", 11, PrMailFlag_Seen, 0) != 0);
    CHECK(s.take() == "A9 UID STORE 11 +FLAGS (\\Seen)\r\n");
    s.serve("A9 NO refused\r\n");
    CHECK(s.take() == "");
    CHECK(subjectsOf(s.store, "INBOX") == "*newer");
}

TEST_CASE("an engine fills a folder that the store keeps nothing of from the newest, and stops between chunks once cancelled") {
    Served s("fill");
    signIn(s);
    PrMailOperation sync = mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 150 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 151] ok\r\nA4 OK selected\r\n");
    // The newest hundred are fetched first, by sequence number, then the rest.
    CHECK(s.take() == "A5 FETCH 51:150 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}{}A5 OK\r\n", summaryOf(150, 150, "", "last", 3), summaryOf(149, 149, "", "before", 2)));
    CHECK(subjectsOf(s.store, "INBOX") == "*last *before");
    CHECK(s.take() == "A6 FETCH 1:50 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    // Once cancelled, the sync requests nothing more after the running chunk finishes.
    mailEngineCancel(s.engine, sync);
    s.serve(format("{}A6 OK\r\n", summaryOf(1, 1, "", "first", 1)));
    String sent = s.take();
    CHECK(prStringFind(sent.view(), "FETCH") == sent.view().size);
    CHECK(s.finished(sync) == nullptr);
    CHECK(subjectsOf(s.store, "INBOX") == "*last *before *first");
}

TEST_CASE("an engine whose sign-in the server refuses for now goes offline, and is refused only for its secret") {
    Served s("sign-in-later");
    s.serve("* OK [CAPABILITY IMAP4rev2 AUTH=PLAIN SASL-IR] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
    s.serve("A1 NO [UNAVAILABLE] too many connections\r\n");
    REQUIRE(!s.events.isEmpty());
    CHECK(s.events.last().kind == PrMailEventKind_State);
    CHECK(s.events.last().state == PrMailState_Offline);
    // The next connection's sign-in is refused for the secret, which the owner must change.
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    s.serve("* OK [CAPABILITY IMAP4rev2 AUTH=PLAIN SASL-IR] ready\r\n");
    s.take();
    s.serve("A1 NO [AUTHENTICATIONFAILED] wrong password\r\n");
    CHECK(s.events.last().state == PrMailState_Refused);
}

TEST_CASE("an operation that a lost connection cut short runs again with nothing of what failed on it") {
    Served s("lost-failure");
    // Without LIST-STATUS, the engine's listing asks each folder's counts apart.
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
    s.serve("A1 OK [CAPABILITY IMAP4rev2] signed in\r\n");
    CHECK(s.take() == "A2 ENABLE IMAP4rev2\r\nA3 LIST \"\" \"*\"\r\n");
    s.serve("A2 OK\r\n* LIST () \"/\" INBOX\r\n* LIST () \"/\" Trash\r\nA3 OK listed\r\n");
    CHECK(s.take() == "A4 STATUS \"INBOX\" (MESSAGES UNSEEN)\r\nA5 STATUS \"Trash\" (MESSAGES UNSEEN)\r\n");
    // One count fails, and the connection is lost before the other answers.
    s.serve("A4 NO the counts are not ready\r\n");
    prNetStreamDestroy(s.server);
    s.server = nullptr;
    prNetNullRun(s.net);
    // On the next connection the listing runs again and succeeds, and reports no failure of the last.
    s.events.clear();
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    s.take();
    s.serve("A1 OK [CAPABILITY IMAP4rev2] signed in\r\n");
    for (uint32_t round = 0; round < 8; ++round) {
        String sent = s.take();
        if (sent.isEmpty())
            break;
        String answers;
        for (PrStringView rest = sent.view(); !rest.isEmpty();) {
            size_t end = prStringFind(rest, "\r\n");
            PrStringView line = prStringHead(rest, end);
            rest = prStringFrom(rest, end + 2);
            PrStringView tag = prStringHead(line, prStringFindByte(line, ' '));
            if (prStringContains(line, " LIST "))
                answers.append("* LIST () \"/\" INBOX\r\n* LIST () \"/\" Trash\r\n");
            if (prStringContains(line, " IDLE"))
                answers.append("+ idling\r\n");
            else if (line != "DONE")
                answers.append(format("{} OK\r\n", tag));
        }
        s.serve(answers);
    }
    bool finished = false;
    for (const Seen& seen : s.events) {
        if (seen.kind != PrMailEventKind_Finished)
            continue;
        finished = true;
        CHECK(seen.status == PrStatus_Ok);
        CHECK(seen.text == "");
    }
    CHECK(finished);
}

TEST_CASE("an engine signs in by LOGIN where the server offers no mechanism that it knows, unless LOGIN is disabled") {
    Served s("login");
    s.serve("* OK [CAPABILITY IMAP4rev1] ready\r\n");
    CHECK(s.take() == "A1 LOGIN \"user\" \"secret\"\r\n");
    s.serve("A1 OK [CAPABILITY IMAP4rev1 IDLE] signed in\r\n");
    CHECK(prStringStartsWith(s.take().view(), "A2 LIST "));

    Served disabled("login-disabled");
    disabled.serve("* OK [CAPABILITY IMAP4rev1 LOGINDISABLED] ready\r\n");
    CHECK(disabled.take().isEmpty());
    String why;
    for (const Seen& seen : disabled.events) {
        if (seen.kind == PrMailEventKind_State && seen.state == PrMailState_Refused)
            why = seen.text;
    }
    CHECK(why == "the server offers no way to sign in that the engine knows");
}

TEST_CASE("an engine of a token signs in by XOAUTH2 with the token of the moment, or is refused where it cannot") {
    Served s("token", PrMailSignIn_Token, "access-1");
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN AUTH=XOAUTH2] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE XOAUTH2 dXNlcj11c2VyAWF1dGg9QmVhcmVyIGFjY2Vzcy0xAQE=\r\n");
    // The server rejecting the token rejects the sign-in. The next sign-in uses whatever token is current then.
    s.serve("A1 NO [AUTHENTICATIONFAILED] invalid token\r\n");
    bool refused = false;
    for (const Seen& seen : s.events)
        refused = refused || (seen.kind == PrMailEventKind_State && seen.state == PrMailState_Refused);
    CHECK(refused);
    // A reconnect, as after a new token, signs in again.
    s.secret = "access-2";
    mailEngineReconnect(s.engine);
    prNetNullRun(s.net);
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=XOAUTH2] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE XOAUTH2 dXNlcj11c2VyAWF1dGg9QmVhcmVyIGFjY2Vzcy0yAQE=\r\n");

    // A server without token authentication rejects an account that uses a token.
    Served plain("token-plain", PrMailSignIn_Token, "access-1");
    plain.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    CHECK(plain.take().isEmpty());
    String why;
    for (const Seen& seen : plain.events) {
        if (seen.kind == PrMailEventKind_State && seen.state == PrMailState_Refused)
            why = seen.text;
    }
    CHECK(why == "the server does not take OAuth tokens");
}

TEST_CASE("an engine's check proves the connection with NOOP and idles again, and finds a silent server gone") {
    Served s("check");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    // The check ends IDLE, sends NOOP, and resumes IDLE once the server answers.
    mailEngineCheck(s.engine);
    prNetNullRun(s.net);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK idle done\r\n");
    CHECK(s.take() == "A7 NOOP\r\n");
    s.serve("A7 OK\r\n");
    CHECK(s.take() == "A8 IDLE\r\n");
    s.serve("+ idling\r\n");

    // If the server has not answered the NOOP by the next check, the connection is considered dead, and the engine
    // drops it. It had done its work, so that is no failure, and the engine connects again when its owner asks.
    mailEngineCheck(s.engine);
    prNetNullRun(s.net);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A8 OK idle done\r\n");
    CHECK(s.take() == "A9 NOOP\r\n");
    uint32_t connects = s.connects;
    mailEngineCheck(s.engine);
    prNetNullRun(s.net);
    CHECK(lastState(s).state == PrMailState_Offline);
    CHECK(lastState(s).text == "the server stopped answering");
    CHECK(lastState(s).status == PrStatus_Ok);
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    prNetNullRun(s.net);
    CHECK(s.connects == connects);
    mailEngineConnect(s.engine);
    prNetNullRun(s.net);
    CHECK(s.connects == connects + 1);
}

TEST_CASE("an engine's check finds a server gone that never answers DONE, and keeps one that is still sending") {
    {
        // The connection died during IDLE: DONE is never answered.
        Served s("check-idle");
        signIn(s);
        syncInbox(s, 4);
        CHECK(s.take() == "A6 IDLE\r\n");
        s.serve("+ idling\r\n");
        mailEngineCheck(s.engine);
        prNetNullRun(s.net);
        CHECK(s.take() == "DONE\r\n");
        mailEngineCheck(s.engine);
        prNetNullRun(s.net);
        CHECK(lastState(s).state == PrMailState_Offline);
        CHECK(lastState(s).text == "the server stopped answering");
    }
    {
        // A fetch is still arriving when the check comes, so the check waits, and the server is not taken for gone.
        Served s("check-busy");
        signIn(s);
        syncInbox(s, 4);
        CHECK(s.take() == "A6 IDLE\r\n");
        s.serve("+ idling\r\n");
        fetchBodyOf(s.engine, "INBOX", 10, PrMailPriority_Interactive);
        CHECK(s.take() == "DONE\r\n");
        s.serve("A6 OK\r\n");
        String fetch = s.take();
        CHECK(prStringStartsWith(fetch.view(), "A7 UID FETCH 10 "));
        uint32_t connects = s.connects;
        mailEngineCheck(s.engine);
        prNetNullRun(s.net);
        s.serve("* 1 FETCH (UID 10 FLAGS (\\Seen))\r\n");
        mailEngineCheck(s.engine);
        prNetNullRun(s.net);
        CHECK(s.connects == connects);
        CHECK(s.take() == "");
    }
    {
        // A body that is still arriving, in part, across two checks is a server still sending.
        Served s("check-partial");
        signIn(s);
        syncInbox(s, 4);
        CHECK(s.take() == "A6 IDLE\r\n");
        s.serve("+ idling\r\n");
        fetchBodyOf(s.engine, "INBOX", 10, PrMailPriority_Interactive);
        CHECK(s.take() == "DONE\r\n");
        s.serve("A6 OK\r\n");
        CHECK(prStringStartsWith(s.take().view(), "A7 UID FETCH 10 "));
        uint32_t connects = s.connects;
        s.serve("* 1 FETCH (UID 10 BODY[] {300000}\r\n");
        String chunk;
        for (uint32_t i = 0; i < 1000; ++i)
            chunk.append("x");
        for (uint32_t check = 0; check < 3; ++check) {
            mailEngineCheck(s.engine);
            prNetNullRun(s.net);
            s.serve(chunk);
        }
        CHECK(s.connects == connects);
    }
}

TEST_CASE("an engine finds what another client removed while it was away, as the folder that it watches opens") {
    Served s("arrived-since");
    // Signs in to a server with CONDSTORE, which lists INBOX alone.
    auto signInCondstore = [](Served& s) {
        s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
        s.take();
        s.serve("A1 OK [CAPABILITY IMAP4rev2 LIST-STATUS IDLE MOVE UIDPLUS CONDSTORE] signed in\r\n");
        s.take();
        s.serve("* ENABLED IMAP4rev2 CONDSTORE\r\nA2 OK\r\n* LIST () \"/\" INBOX\r\nA3 OK\r\n");
    };
    signInCondstore(s);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 12] ok\r\n* OK [HIGHESTMODSEQ 100] ok\r\n"
        "A4 OK\r\n");
    CHECK(s.take() == "A5 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A5 OK\r\n");
    CHECK(s.take() == "A6 FETCH 1:2 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}{}A6 OK\r\n", summaryOf(2, 11, "", "newer", 2), summaryOf(1, 10, "\\Seen", "older", 1)));
    CHECK(s.take() == "A7 IDLE\r\n");
    s.serve("+ idling\r\n");
    // While the engine was away, another client removed message 10: the server holds 11 alone, and reports the store's
    // UIDNEXT and modification sequence, as a server may for an expunge. It holds fewer messages than the store, so the
    // sync reads the folder's UIDs, and finds that 10 is gone.
    mailEngineReconnect(s.engine);
    prNetNullRun(s.net);
    signInCondstore(s);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 1 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 12] ok\r\n* OK [HIGHESTMODSEQ 100] ok\r\n"
        "A4 OK\r\n");
    CHECK(s.take() == "A5 UID SEARCH RETURN (ALL) ALL\r\n");
    s.serve("* ESEARCH (TAG \"A5\") UID ALL 11\r\nA5 OK\r\n");
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "*newer");
    // Message 12 arrives, and is fetched.
    s.serve("* 2 EXISTS\r\n");
    CHECK(s.take() == "DONE\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 UID FETCH 12:* (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}A7 OK\r\n", summaryOf(2, 12, "", "newest", 3)));
    CHECK(s.take() == "A8 IDLE\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "*newest *newer");
}

TEST_CASE("an engine syncs the folder that it watches when it opens it again after the server's state changed") {
    Served s("watch-reopened");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    // While the engine was offline, message 12 arrived, which the server reports as the folder opens again, not as new
    // mail.
    mailEngineReconnect(s.engine);
    prNetNullRun(s.net);
    signIn(s);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 3 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 13] ok\r\nA4 OK selected\r\n");
    CHECK(s.take() == "A5 FETCH 1:3 (UID FLAGS)\r\n");
    s.serve("* 1 FETCH (UID 10 FLAGS (\\Seen))\r\n* 2 FETCH (UID 11 FLAGS ())\r\n* 3 FETCH (UID 12 FLAGS ())\r\n"
        "A5 OK\r\n");
    CHECK(s.take() == "A6 UID FETCH 12 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}A6 OK\r\n", summaryOf(3, 12, "", "newest", 3)));
    CHECK(s.take() == "A7 IDLE\r\n");
    s.serve("+ idling\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "*newest *newer older");
    // Opened again with no message arrived, the folder is synced all the same: without CONDSTORE, only every message's
    // flags show what another client changed, as marking one read.
    mailEngineReconnect(s.engine);
    prNetNullRun(s.net);
    signIn(s);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 3 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 13] ok\r\nA4 OK selected\r\n");
    CHECK(s.take() == "A5 FETCH 1:3 (UID FLAGS)\r\n");
    s.serve("* 1 FETCH (UID 10 FLAGS (\\Seen))\r\n* 2 FETCH (UID 11 FLAGS (\\Seen))\r\n* 3 FETCH (UID 12 FLAGS ())\r\n"
        "A5 OK\r\n");
    CHECK(s.take() == "A6 IDLE\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "*newest newer older");
}

TEST_CASE("an engine reads nothing of the folder that it watches as it opens again where CONDSTORE shows no change") {
    Served s("watch-condstore");
    auto signInCondstore = [](Served& s) {
        s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
        s.take();
        s.serve("A1 OK [CAPABILITY IMAP4rev2 LIST-STATUS IDLE MOVE UIDPLUS CONDSTORE] signed in\r\n");
        s.take();
        s.serve("* ENABLED IMAP4rev2 CONDSTORE\r\nA2 OK\r\n* LIST () \"/\" INBOX\r\nA3 OK\r\n");
    };
    signInCondstore(s);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 12] ok\r\n* OK [HIGHESTMODSEQ 100] ok\r\n"
        "A4 OK\r\n");
    CHECK(s.take() == "A5 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineSync(s.engine, "INBOX", PrMailPriority_Interactive);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A5 OK\r\n");
    CHECK(s.take() == "A6 FETCH 1:2 (UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)\r\n");
    s.serve(format("{}{}A6 OK\r\n", summaryOf(2, 11, "", "newer", 2), summaryOf(1, 10, "\\Seen", "older", 1)));
    CHECK(s.take() == "A7 IDLE\r\n");
    s.serve("+ idling\r\n");
    // Opened again, the folder reports the store's UIDNEXT, modification sequence and count: nothing changed.
    mailEngineReconnect(s.engine);
    prNetNullRun(s.net);
    signInCondstore(s);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 12] ok\r\n* OK [HIGHESTMODSEQ 100] ok\r\n"
        "A4 OK\r\n");
    CHECK(s.take() == "A5 IDLE\r\n");
    s.serve("+ idling\r\n");
    // A flag that another client changed raises the modification sequence, and the next opening reads what changed.
    mailEngineReconnect(s.engine);
    prNetNullRun(s.net);
    signInCondstore(s);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("* 2 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 12] ok\r\n* OK [HIGHESTMODSEQ 101] ok\r\n"
        "A4 OK\r\n");
    CHECK(s.take() == "A5 UID FETCH 1:* (UID FLAGS) (CHANGEDSINCE 100)\r\n");
    s.serve("* 2 FETCH (UID 11 FLAGS (\\Seen) MODSEQ (101))\r\nA5 OK\r\n");
    CHECK(s.take() == "A6 IDLE\r\n");
    CHECK(subjectsOf(s.store, "INBOX") == "newer older");
}

TEST_CASE("an engine whose watched folder the server refused opens it again at the next check") {
    Served s("watch-refused");
    signIn(s);
    CHECK(s.take() == "A4 SELECT \"INBOX\"\r\n");
    s.serve("A4 NO [CANNOT] not allowed\r\n");
    // The engine does not ask again at once, which a server that refuses would refuse again.
    CHECK(s.take() == "");
    mailEngineCheck(s.engine);
    CHECK(s.take() == "A5 NOOP\r\n");
    s.serve("A5 OK\r\n");
    CHECK(s.take() == "A6 SELECT \"INBOX\"\r\n");
    s.serve("* 0 EXISTS\r\n* OK [UIDVALIDITY 7] ok\r\n* OK [UIDNEXT 1] ok\r\nA6 OK selected\r\n");
    CHECK(s.take() == "A7 IDLE\r\n");
}

TEST_CASE("an engine whose listing the server refused lists the folders again at the next check") {
    Served s("list-refused");
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
    s.serve("A1 OK [CAPABILITY IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE IDLE MOVE UIDPLUS] signed in\r\n");
    CHECK(s.take() == "A2 ENABLE IMAP4rev2\r\nA3 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* ENABLED IMAP4rev2\r\nA2 OK enabled\r\nA3 NO [CANNOT] not allowed\r\n");
    openWatched(s, 4);
    CHECK(s.take() == "A5 IDLE\r\n");
    s.serve("+ idling\r\n");
    mailEngineCheck(s.engine);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A5 OK done\r\n");
    CHECK(s.take() == "A6 NOOP\r\n");
    s.serve("A6 OK\r\n");
    CHECK(s.take() == "A7 LIST \"\" \"*\" RETURN (SPECIAL-USE STATUS (MESSAGES UNSEEN))\r\n");
    s.serve("* LIST (\\HasNoChildren) \"/\" INBOX\r\n* STATUS INBOX (MESSAGES 0 UNSEEN 0)\r\nA7 OK listed\r\n");
    CHECK(s.take() == "A8 IDLE\r\n");
    s.serve("+ idling\r\n");
    // A listing that succeeded is not repeated at the next check.
    mailEngineCheck(s.engine);
    CHECK(s.take() == "DONE\r\n");
    s.serve("A8 OK done\r\n");
    CHECK(s.take() == "A9 NOOP\r\n");
    s.serve("A9 OK\r\n");
    CHECK(s.take() == "A10 IDLE\r\n");
}

TEST_CASE("an engine that reconnects drops its connection and opens another, as after the computer slept") {
    Served s("reconnect");
    signIn(s);
    syncInbox(s, 4);
    CHECK(s.take() == "A6 IDLE\r\n");
    s.serve("+ idling\r\n");
    uint32_t connects = s.connects;
    mailEngineReconnect(s.engine);
    prNetNullRun(s.net);
    CHECK(s.connects == connects + 1);
    // The new connection signs in again, starting from the greeting.
    s.serve("* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    CHECK(s.take() == "A1 AUTHENTICATE PLAIN AHVzZXIAc2VjcmV0\r\n");
}
