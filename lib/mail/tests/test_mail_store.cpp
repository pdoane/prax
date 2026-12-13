// Tests a mail store's records, written as an engine writes them (mail_model.h) and read through views.

#include "pr/array.h"
#include "pr/file.h"
#include "pr/mail_store.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"

#include "mail/src/mail_handoff.h"
#include "mail/src/mail_model.h"
#include "mail/src/mail_store.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/simulated_disk.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// The account id in each test's store.
constexpr PrMailAccountId kAccount = 1;

void removeEntry(void* PR_NULLABLE context, const PrFileDirectoryEntry* entry) {
    prFileRemove(systemFiles(), format("{}/{}", *static_cast<const String*>(context), entry->name));
}

PrMailStore* openFresh(const char* name) {
    String directory = format("{}/store-{}", PR_MAIL_TEST_DIR, name);
    prFileDirectoryEachEntry(systemFiles(), directory, removeEntry, &directory);
    PrMailStore* store = nullptr;
    REQUIRE(prMailStoreOpen(systemFiles(), directory, nullptr, &store) == PrStatus_Ok);
    return store;
}

PrDateTime dayOf(uint8_t day) {
    return PrDateTime{.year = 2026, .month = 12, .day = day, .hour = 9};
}

// Applies `fn` to `account`'s mail in one update, passing it the model.
template <typename Fn>
void writeTo(PrMailStore* store, PrMailAccountId account, Fn&& fn) {
    REQUIRE(mailModelWrite(store, account, fn) == PrStatus_Ok);
}

// Applies `fn` to the test account's mail in one update, passing it the model.
template <typename Fn>
void write(PrMailStore* store, Fn&& fn) {
    writeTo(store, kAccount, static_cast<Fn&&>(fn));
}

void putFolder(MailModel& model, PrStringView name) {
    MailFolderRecord folder{.label = name, .delimiter = '/', .selectable = true};
    mailModelPutFolder(model, name, folder);
}

void putMessage(MailModel& model, PrStringView folder, uint32_t uid, uint8_t day, PrStringView subject, PrMailFlags flags,
        uint64_t message = 0) {
    MailSummaryRecord summary{.message = message, .date = dayOf(day), .size = 10, .fromName = "Ann", .subject = subject};
    mailModelPutMessage(model, folder, uid, summary, flags);
}

// Returns the stored body of message `uid` in `folder`, or "<none>".
String bodyOf(PrMailStore* store, PrStringView folder, uint32_t uid) {
    PrMailView* view = prMailStoreView(store);
    PrByteView bytes{};
    String body = prMailViewBody(view, kAccount, folder, uid, &bytes) ? String(prStringFromBytes(bytes)) : String("<none>");
    prMailViewRelease(view);
    return body;
}

String subjectsOf(PrMailStore* store, PrStringView folder, PrMailAccountId account = kAccount) {
    PrMailView* view = prMailStoreView(store);
    uint32_t count = prMailViewMessageCount(view, account, folder);
    Array<PrMailSummary> summaries(count);
    uint32_t read = prMailViewMessages(view, account, folder, 0, count, summaries.data());
    String subjects;
    for (uint32_t i = 0; i < read; ++i) {
        if (!subjects.isEmpty())
            subjects.append(' ');
        subjects.append(summaries[i].subject);
    }
    prMailViewRelease(view);
    return subjects;
}

PrMailFolder folderOf(PrMailStore* store, PrStringView name) {
    PrMailView* view = prMailStoreView(store);
    PrMailFolder folder{};
    prMailViewFindFolder(view, kAccount, name, &folder);
    prMailViewRelease(view);
    // The folder's views are not read after the view is released.
    folder.name = PrStringView{};
    folder.label = PrStringView{};
    return folder;
}

// Damages every page of the closed store's database at `directory` that holds `text`.
void damagePagesWith(const String& directory, PrStringView text) {
    PrFileHandle* file = nullptr;
    REQUIRE(prFileHandleOpen(systemFiles(), format("{}/data", directory), PrFileAccess_Write, &file) == PrStatus_Ok);
    uint64_t size = 0;
    REQUIRE(prFileHandleSize(file, &size));
    uint32_t damaged = 0;
    uint8_t page[4096];
    for (uint64_t at = 0; at + sizeof page <= size; at += sizeof page) {
        size_t read = 0;
        REQUIRE(prFileHandleRead(file, at, page, sizeof page, &read));
        for (size_t i = 0; i + text.size <= sizeof page; ++i) {
            if (!prMemEquals(page + i, text.data, text.size))
                continue;
            page[i] ^= 0xff;
            REQUIRE(prFileHandleWrite(file, at + i, PrByteView{page + i, 1}));
            ++damaged;
            break;
        }
    }
    prFileHandleClose(file);
    REQUIRE(damaged != 0);
}

// Commits the writes that `fn` makes to `store`'s database as they are, without the store's own updates, as another
// build would leave them.
template <typename Fn>
void commitRaw(PrMailStore* store, Fn&& fn) {
    PrStorageBatch* batch = prStorageBatchCreate();
    fn(batch);
    REQUIRE(prStorageDatabaseCommit(mailStoreDatabase(store), batch) == PrStatus_Ok);
    prStorageBatchDestroy(batch);
}

// The key of `kind` under the store's account zero, followed by `id` if it is not zero.
MailBytes storeKey(uint8_t kind, uint32_t id = 0) {
    MailBytes key{};
    mailKindKey(key, 0, kind);
    if (id != 0)
        mailAppendU32(key, id);
    return key;
}

// Returns the handoffs that the store holds, in number order, a line each with its account, kind, Message-ID, number,
// hold and bytes, as far as they can be read: if `failed` is not null, it is set to the failure that the read met.
Array<String> handoffLinesOf(PrMailStore* store, PrStatus* PR_NULLABLE failed = nullptr) {
    PrStorageSnapshot* snapshot = mailStoreSnapshot(store, nullptr);
    REQUIRE(snapshot != nullptr);
    RawArray<MailHandoffRecord> records{};
    mailHandoffsOf(snapshot, 0, records, failed);
    Array<String> lines;
    for (const MailHandoffRecord& record : records) {
        lines.push(format("{} {} {} #{}{}{} [{}]", record.account, uint32_t(record.kind), record.messageId,
            record.number, record.held ? " held " : "", record.reason, prStringFromBytes(record.bytes)));
    }
    records.reset();
    prStorageSnapshotRelease(snapshot);
    return lines;
}

// Returns the handoffs that the store holds (handoffLinesOf), each line ended.
String handoffsOf(PrMailStore* store) {
    String all;
    for (const String& line : handoffLinesOf(store))
        all.append(format("{}\n", line));
    return all;
}

// Writes a handoff of `kind` of `bytes` from `account`. A submission goes to one recipient.
bool putHandoff(PrMailStore* store, PrMailAccountId account, PrMailHandoffKind kind, PrStringView bytes) {
    PrStringView recipient = "ann@example.com";
    PrMailHandoffDesc desc{
        .account = account,
        .kind = kind,
        .bytes = prStringBytes(bytes),
        .from = "user@example.com",
        .recipients = &recipient,
        .recipientCount = 1,
    };
    return prMailStoreHandoff(store, &desc);
}

// Writes a draft's handoff, whose Message-ID is `id`, from the test account.
bool draftOf(PrMailStore* store, PrStringView id, PrStringView body = "hi") {
    return putHandoff(store, kAccount, PrMailHandoffKind_Draft, format("Message-ID: <{}>\r\n\r\n{}", id, body).view());
}

// Writes a submission, whose Message-ID is `id`, from the test account, in place of its draft's handoff.
bool submitOf(PrMailStore* store, PrStringView id) {
    String bytes = format("Message-ID: <{}>\r\nBcc: hidden@example.com\r\nSubject: to send\r\n\r\nhi", id);
    return putHandoff(store, kAccount, PrMailHandoffKind_Submit, bytes.view());
}

// Returns the number of the write of the handoff `id`, or zero if the store holds none.
uint64_t numberOf(PrMailStore* store, PrStringView id) {
    PrMailView* view = prMailStoreView(store);
    Array<PrMailHandoff> handoffs(prMailViewHandoffs(view, 0, nullptr, 0));
    prMailViewHandoffs(view, 0, handoffs.data(), handoffs.count());
    uint64_t number = 0;
    for (const PrMailHandoff& handoff : handoffs)
        number = handoff.messageId == id ? handoff.number : number;
    prMailViewRelease(view);
    return number;
}

// Opens the store at /store on `disk`.
PrMailStore* openOn(SimulatedDisk* disk) {
    PrMailStore* store = nullptr;
    REQUIRE(prMailStoreOpen(disk, "/store", nullptr, &store) == PrStatus_Ok);
    return store;
}

// Damages the byte of the store on `disk` where `pattern` first occurs, durably.
void damageOn(SimulatedDisk* disk, PrStringView pattern) {
    SimulatedFile* file = simulatedDiskFile(disk, "/store/data");
    REQUIRE(file != nullptr);
    for (uint32_t i = 0; i + pattern.size <= file->current.count(); ++i) {
        if (prMemEquals(file->current.data() + i, pattern.data, pattern.size)) {
            file->current[i] ^= 0xff;
            file->durable = file->current;
            return;
        }
    }
    FAIL("the pattern is not in the store");
}

// Makes a store on `disk` with many messages of the test account's INBOX, each subject "subject-NNNN", a message of
// another account's, and a draft's handoff of the test account's.
void makeTwoAccounts(SimulatedDisk* disk, PrMailAccountId other) {
    PrMailStore* store = openOn(disk);
    write(store, [](MailModel& model) {
        putFolder(model, "INBOX");
        for (uint32_t uid = 1; uid <= 600; ++uid)
            putMessage(model, "INBOX", uid, 1, format("subject-{:04}", uid), 0);
    });
    writeTo(store, other, [](MailModel& model) {
        putFolder(model, "INBOX");
        putMessage(model, "INBOX", 1, 1, "kept-elsewhere", 0);
    });
    REQUIRE(draftOf(store, "m@x", "made-here"));
    prMailStoreClose(store);
}

// What the store that each user call starts from holds: a draft's handoff and a held submission, by the numbers of
// their writes (makeUserStore).
struct UserHeld {
    uint64_t draft;
    uint64_t held;
};

// A call that the user, or a sender or an engine, makes to the store, and whether what it saves is the user's alone,
// which the store keeps durably before the call returns.
struct UserCall {
    const char* name;
    bool (*call)(PrMailStore* store, const UserHeld& held);
    bool durable;
};

// The folders that each user call's store has.
constexpr PrStringView kUserFolders[] = {"INBOX", "Archive", "Drafts"};

const UserCall kUserCalls[] = {
    {"send a draft", [](PrMailStore* store, const UserHeld&) { return submitOf(store, "d@x"); }, true},
    {"send a message with no draft", [](PrMailStore* store, const UserHeld&) { return submitOf(store, "n@x"); }, true},
    {"retry a held message", [](PrMailStore* store, const UserHeld&) { return prMailStoreRetry(store, "h@x"); }, true},
    {"discard a held message", [](PrMailStore* store, const UserHeld&) { return prMailStoreDiscard(store, "h@x"); }, true},
    {"autosave a new draft", [](PrMailStore* store, const UserHeld&) { return draftOf(store, "n@x", "new"); }, true},
    {"autosave a draft again", [](PrMailStore* store, const UserHeld&) { return draftOf(store, "d@x", "second"); }, true},
    {
        "record that the server took a draft",
        [](PrMailStore* store, const UserHeld& held) {
            return mailHandoffAcknowledged(store, "d@x", held.draft, false) == PrStatus_Ok;
        },
        true,
    },
    {
        "record that the server took a submission, whose copy goes to Sent",
        [](PrMailStore* store, const UserHeld& held) {
            return mailHandoffAcknowledged(store, "h@x", held.held, true) == PrStatus_Ok;
        },
        true,
    },
    {
        "purge",
        [](PrMailStore* store, const UserHeld&) {
            const uint32_t uid = 2;
            return prMailStorePurge(store, kAccount, "INBOX", &uid, 1) != 0;
        },
        false,
    },
    {"keep accounts", [](PrMailStore* store, const UserHeld&) { return prMailStoreKeepAccounts(store, &kAccount, 1); }, false},
};

// Makes the store that each user call starts from, durably: three folders' messages, one with its bytes, a held
// submission, a draft's handoff, and another account's mail.
UserHeld makeUserStore(PrMailStore* store) {
    write(store, [](MailModel& model) {
        for (PrStringView folder : kUserFolders)
            putFolder(model, folder);
        putMessage(model, "INBOX", 1, 1, "one", 0);
        putMessage(model, "INBOX", 2, 2, "two", PrMailFlag_Seen);
        mailModelPutBody(model, "INBOX", 2, prStringBytes("Subject: two\r\n\r\nhi"));
        mailModelRecount(model, "INBOX");
    });
    writeTo(store, kAccount + 1, [](MailModel& model) {
        putFolder(model, "INBOX");
        putMessage(model, "INBOX", 1, 1, "elsewhere", 0);
    });
    REQUIRE(submitOf(store, "h@x"));
    uint64_t held = numberOf(store, "h@x");
    REQUIRE(mailHandoffHold(store, "h@x", held, "refused") == PrStatus_Ok);
    // The draft's handoff is durable, and so is all that came before it.
    REQUIRE(draftOf(store, "d@x", "first"));
    return UserHeld{.draft = numberOf(store, "d@x"), .held = held};
}

// Returns what the user sees of the store: each folder's messages with their flags and bodies, the handoffs, and the
// other account's mail.
String userStateOf(PrMailStore* store) {
    String state;
    PrMailView* view = prMailStoreView(store);
    for (PrStringView folder : kUserFolders) {
        uint32_t count = prMailViewMessageCount(view, kAccount, folder);
        Array<PrMailSummary> summaries(count);
        uint32_t read = prMailViewMessages(view, kAccount, folder, 0, count, summaries.data());
        state.append(format("{} {}:", folder, count));
        for (uint32_t i = 0; i < read; ++i) {
            PrByteView bytes{};
            bool body = prMailViewBody(view, kAccount, folder, summaries[i].uid, &bytes);
            state.append(format(" [{} {} {}]", summaries[i].subject, uint32_t(summaries[i].flags),
                body ? prStringFromBytes(bytes) : PrStringView("-")));
        }
        state.append('\n');
    }
    prMailViewRelease(view);
    state.append(handoffsOf(store));
    state.append(format("other {}\n", subjectsOf(store, "INBOX", kAccount + 1)));
    return state;
}

// Returns the user's state (userStateOf) of the store on `disk` as a power loss now that keeps none of the writes since
// the last flush would leave it, which the next process to open the store finds, while the store on `disk` stays open.
String userStateAfterLoss(const SimulatedDisk& disk) {
    SimulatedDisk lost = disk;
    for (SimulatedFile& file : lost.files)
        file.pending.clear();
    simulatedDiskLosePower(&lost);
    PrMailStore* store = openOn(&lost);
    String state = userStateOf(store);
    prMailStoreClose(store);
    return state;
}

// A message as the store showed it before any damage.
struct TrueMessage {
    uint32_t uid;
    String subject;
    PrMailFlags flags;
    String body;                // empty if the store held no bytes of it
};

// What the store showed of each folder of each account, and its handoffs, before any damage.
struct TrueStore {
    Array<String> folders;      // "account/name"
    Array<Array<TrueMessage>> messages;
    Array<String> handoffs;     // the lines of handoffLinesOf
};

constexpr PrMailAccountId kDamageAccounts[] = {kAccount, kAccount + 1};

// Makes a store of a few pages of the test account's mail, with bytes, two drafts' handoffs and a held submission, and
// another account's mail.
void makeDamageStore(PrMailStore* store) {
    makeUserStore(store);
    write(store, [](MailModel& model) {
        for (uint32_t uid = 3; uid <= 120; ++uid) {
            putMessage(model, "Archive", uid, uint8_t(1 + uid % 28), format("archived-{:04}", uid), uid % 3);
            if (uid % 4 == 0)
                mailModelPutBody(model, "Archive", uid, prStringBytes(format("Subject: archived-{:04}\r\n\r\n{}", uid,
                    String(prStringHead("a body long enough to fill a page or so of the store with text, "
                        "a body long enough to fill a page or so of the store with text", 64 + uid)))));
        }
        mailModelRecount(model, "Archive");
    });
    REQUIRE(draftOf(store, "e@x", "another draft"));
}

TrueStore trueStoreOf(PrMailStore* store) {
    TrueStore truth;
    PrMailView* view = prMailStoreView(store);
    for (PrMailAccountId account : kDamageAccounts) {
        for (uint32_t i = 0, count = prMailViewFolderCount(view, account); i < count; ++i) {
            PrStringView name = prMailViewFolder(view, account, i).name;
            truth.folders.push(format("{}/{}", account, name));
            uint32_t messages = prMailViewMessageCount(view, account, name);
            Array<PrMailSummary> summaries(messages);
            REQUIRE(prMailViewMessages(view, account, name, 0, messages, summaries.data()) == messages);
            Array<TrueMessage> kept;
            for (const PrMailSummary& summary : summaries) {
                PrByteView bytes{};
                bool body = prMailViewBody(view, account, name, summary.uid, &bytes);
                kept.push(TrueMessage{
                    summary.uid, String(summary.subject), summary.flags,
                    body ? String(prStringFromBytes(bytes)) : String(),
                });
            }
            truth.messages.push(static_cast<Array<TrueMessage>&&>(kept));
        }
    }
    prMailViewRelease(view);
    truth.handoffs = handoffLinesOf(store);
    REQUIRE(truth.handoffs.count() == 3);
    REQUIRE(prMailStoreStatus(store) == PrStatus_Ok);
    return truth;
}

// Checks that what the store shows is true: each folder, message, flag, subject and body that it reads is as it was
// before the damage, and what it cannot read, it reports (prMailStoreStatus). After a repair, which drops the cache,
// folders and messages may be gone. Returns true if the store showed all that it held.
bool checkTrue(PrMailStore* store, const TrueStore& truth, bool repaired) {
    bool whole = true;
    PrMailView* view = prMailStoreView(store);
    for (PrMailAccountId account : kDamageAccounts) {
        CAPTURE(account);
        for (uint32_t i = 0, count = prMailViewFolderCount(view, account); i < count; ++i) {
            PrStringView name = prMailViewFolder(view, account, i).name;
            CAPTURE(name);
            String key = format("{}/{}", account, name);
            uint32_t index = 0;
            while (index < truth.folders.count() && truth.folders[index] != key)
                ++index;
            CHECK(index < truth.folders.count());
            if (index == truth.folders.count())
                continue;
            const Array<TrueMessage>& kept = truth.messages[index];
            uint32_t messages = prMailViewMessageCount(view, account, name);
            CHECK(messages <= kept.count());
            Array<PrMailSummary> summaries(messages);
            uint32_t read = prMailViewMessages(view, account, name, 0, messages, summaries.data());
            whole = whole && read == kept.count();
            for (uint32_t m = 0; m < read; ++m) {
                const PrMailSummary& summary = summaries[m];
                CAPTURE(summary.uid);
                const TrueMessage* was = nullptr;
                for (const TrueMessage& t : kept)
                    was = t.uid == summary.uid ? &t : was;
                CHECK(was != nullptr);
                if (was == nullptr)
                    continue;
                // A summary that cannot be read reads as unreadable, with its UID alone, and never as another.
                if (summary.unreadable) {
                    CHECK(summary.subject.size == 0);
                    CHECK(summary.flags == 0);
                    whole = false;
                    continue;
                }
                CHECK(summary.subject == was->subject);
                CHECK(summary.flags == was->flags);
                PrByteView bytes{};
                if (prMailViewBody(view, account, name, summary.uid, &bytes))
                    CHECK(prStringFromBytes(bytes) == was->body);
                else
                    whole = whole && was->body.isEmpty();
            }
        }
        for (uint32_t f = 0; f < truth.folders.count(); ++f) {
            PrStringView key = truth.folders[f].view();
            String prefixed = format("{}/", account);
            PrStringView prefix = prefixed.view();
            if (!prStringStartsWith(key, prefix))
                continue;
            PrMailFolder found{};
            if (!prMailViewFindFolder(view, account, prStringFrom(key, prefix.size), &found))
                whole = false;
        }
    }
    prMailViewRelease(view);
    // What the view could not show, the store reports.
    if (!whole && !repaired)
        CHECK(prMailStoreStatus(store) == PrStatus_InvalidData);
    // The handoffs keep each message as it was, and lack one only where their read meets the damage.
    PrStatus failed = PrStatus_Ok;
    Array<String> handoffs = handoffLinesOf(store, &failed);
    for (const String& line : handoffs) {
        CAPTURE(line);
        CHECK(truth.handoffs.contains(line));
    }
    if (failed == PrStatus_Ok && !repaired)
        CHECK(handoffs.count() == truth.handoffs.count());
    return whole && failed == PrStatus_Ok && handoffs.count() == truth.handoffs.count();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a store lists a folder's messages from the newest, and keeps its counts as its messages change") {
    PrMailStore* store = openFresh("counts");
    write(store, [](MailModel& model) {
        putFolder(model, "INBOX");
        putFolder(model, "Archive");
    });
    write(store, [](MailModel& model) {
        putMessage(model, "INBOX", 5, 2, "second", PrMailFlag_Seen);
        putMessage(model, "INBOX", 9, 1, "first", 0);
        putMessage(model, "INBOX", 7, 3, "third", 0);
        // Of two messages with the same date, the one with the greater UID is newer.
        putMessage(model, "INBOX", 8, 3, "third again", PrMailFlag_Seen);
        putMessage(model, "Archive", 5, 1, "elsewhere", 0);
    });
    CHECK(subjectsOf(store, "INBOX") == "third again third second first");
    // The counts are the server's until the folder's messages are stored.
    CHECK(!folderOf(store, "INBOX").kept);
    write(store, [](MailModel& model) { mailModelRecount(model, "INBOX"); });
    PrMailFolder inbox = folderOf(store, "INBOX");
    CHECK(inbox.kept);
    CHECK(inbox.messages == 4);
    CHECK(inbox.unseen == 2);

    write(store, [](MailModel& model) {
        mailModelServerFlags(model, "INBOX", 9, PrMailFlag_Seen);
        mailModelRemove(model, "INBOX", 7);
        mailModelRemove(model, "INBOX", 100);
        putMessage(model, "INBOX", 10, 4, "fourth", 0);
        // Flags set on a message that the same update added apply on top of it.
        mailModelServerFlags(model, "INBOX", 10, PrMailFlag_Flagged);
    });
    CHECK(subjectsOf(store, "INBOX") == "fourth third again second first");
    inbox = folderOf(store, "INBOX");
    CHECK(inbox.messages == 4);
    CHECK(inbox.unseen == 1);
    CHECK(subjectsOf(store, "Archive") == "elsewhere");

    // Clearing a folder removes its messages and their bodies, and leaves other folders alone.
    write(store, [](MailModel& model) { mailModelPutBody(model, "INBOX", 10, prStringBytes("bytes")); });
    write(store, [](MailModel& model) { mailModelClearFolder(model, "INBOX"); });
    CHECK(subjectsOf(store, "INBOX") == "");
    CHECK(!folderOf(store, "INBOX").kept);
    PrMailView* view = prMailStoreView(store);
    PrByteView body{};
    CHECK(!prMailViewBody(view, kAccount, "INBOX", 10, &body));
    prMailViewRelease(view);
    CHECK(subjectsOf(store, "Archive") == "elsewhere");
    prMailStoreClose(store);
}

TEST_CASE("a copy of a view reads the moment of the view, on a thread of its own, as the store changes" *
        doctest::skip(!prThreadSupported())) {
    PrMailStore* store = openFresh("copy");
    write(store, [](MailModel& model) {
        putFolder(model, "INBOX");
        putMessage(model, "INBOX", 1, 1, "one", 0);
        putMessage(model, "INBOX", 2, 2, "two", 0);
    });
    PrMailView* view = prMailStoreView(store);
    REQUIRE(prMailViewMessageCount(view, kAccount, "INBOX") == 2);
    write(store, [](MailModel& model) { putMessage(model, "INBOX", 3, 3, "three", 0); });
    PrMailView* copy = prMailViewCopy(view);
    prMailViewRelease(view);
    struct Reading {
        PrMailView* view;
        uint32_t count;
        uint32_t newest;
    } reading{.view = copy};
    PrThread thread;
    prThreadStart(&thread, [](void* context) {
        Reading& r = *static_cast<Reading*>(context);
        r.count = prMailViewMessageCount(r.view, kAccount, "INBOX");
        PrMailSummary newest{};
        if (prMailViewMessages(r.view, kAccount, "INBOX", 0, 1, &newest) == 1)
            r.newest = newest.uid;
    }, &reading);
    prThreadJoin(&thread);
    CHECK(reading.count == 2);
    CHECK(reading.newest == 2);
    prMailViewRelease(copy);
    prMailStoreClose(store);
}

TEST_CASE("a store that the disk failed goes on saving changes once the disk takes them") {
    // The writes, barriers and flushes that a change takes.
    uint64_t operations = 0;
    {
        SimulatedDisk disk;
        simulatedDiskInit(&disk, 1);
        PrMailStore* store = openOn(&disk);
        uint64_t before = disk.operations;
        REQUIRE(draftOf(store, "first@x"));
        operations = disk.operations - before;
        prMailStoreClose(store);
    }
    REQUIRE(operations >= 3);
    // A failure at the last of them, as the change becomes the latest, leaves the database's handle refusing commits,
    // which the store opens again.
    for (uint64_t at = 1; at <= operations; ++at) {
        CAPTURE(at);
        SimulatedDisk disk;
        simulatedDiskInit(&disk, 1);
        PrMailStore* store = openOn(&disk);
        disk.failAfter = at;
        CHECK_FALSE(draftOf(store, "first@x"));
        CHECK(prMailStoreStatus(store) == PrStatus_Io);
        disk.failed = false;
        // A failed flush leaves the change written, so a call that failed may have made it.
        uint32_t made = handoffLinesOf(store).count();
        CHECK(made <= 1);
        CHECK(draftOf(store, "second@x"));
        CHECK(handoffLinesOf(store).count() == made + 1);
        prMailStoreClose(store);
        store = openOn(&disk);
        CHECK(handoffLinesOf(store).count() == made + 1);
        CHECK(prMailStoreStatus(store) == PrStatus_Ok);
        prMailStoreClose(store);
    }
}

TEST_CASE("a repair drops the whole cache, which the sessions read again, and keeps the handoffs and their numbering") {
    const PrMailAccountId other = kAccount + 1;
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    makeTwoAccounts(&disk, other);
    // What else the user made: a submission, and a later one that the server took, which no record holds now.
    PrMailStore* store = openOn(&disk);
    REQUIRE(submitOf(store, "m@example.com"));
    REQUIRE(submitOf(store, "s@example.com"));
    uint64_t sent = numberOf(store, "s@example.com");
    REQUIRE(mailHandoffAcknowledged(store, "s@example.com", sent, false) == PrStatus_Ok);
    Array<String> handoffs = handoffLinesOf(store);
    REQUIRE(handoffs.count() == 2);
    prMailStoreClose(store);
    damageOn(&disk, "subject-0300");
    store = openOn(&disk);
    PrMailStoreRepair repair{};
    // An open store keeps it from being repaired.
    CHECK(prMailStoreRepair(&disk, "/store", nullptr, &repair) == PrStatus_InvalidState);
    prMailStoreClose(store);
    REQUIRE(prMailStoreRepair(&disk, "/store", nullptr, &repair) == PrStatus_Ok);
    CHECK(!repair.handoffsLost);
    store = openOn(&disk);
    CHECK(subjectsOf(store, "INBOX") == "");
    CHECK(subjectsOf(store, "INBOX", other) == "");
    // The handoffs stay, and a new one is numbered past every write before.
    CHECK(handoffLinesOf(store) == handoffs);
    REQUIRE(draftOf(store, "later@example.com"));
    CHECK(numberOf(store, "later@example.com") > sent);
    CHECK(prMailStoreStatus(store) == PrStatus_Ok);
    prMailStoreClose(store);
}

TEST_CASE("a repair that cannot read a handoff says that handoffs may be lost") {
    const PrMailAccountId other = kAccount + 1;
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    makeTwoAccounts(&disk, other);
    damageOn(&disk, "made-here");
    PrMailStoreRepair repair{};
    REQUIRE(prMailStoreRepair(&disk, "/store", nullptr, &repair) == PrStatus_Ok);
    CHECK(repair.handoffsLost);
    PrMailStore* store = openOn(&disk);
    CHECK(handoffLinesOf(store).isEmpty());
    CHECK(prMailStoreStatus(store) == PrStatus_Ok);
    prMailStoreClose(store);
}

TEST_CASE("a store whose database a build of another format wrote opens empty") {
    const PrMailAccountId other = kAccount + 1;
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    makeTwoAccounts(&disk, other);
    // Each root as an older format wrote it: its format number after the magic, and its checksum where that format kept
    // it, which this format does not check.
    SimulatedFile* file = simulatedDiskFile(&disk, "/store/data");
    REQUIRE(file != nullptr);
    REQUIRE(file->current.count() >= 4 * 4096);
    for (uint32_t slot = 0; slot < 4; ++slot) {
        const uint32_t roots[] = {0, 4096 - 112};
        for (uint32_t root : roots) {
            uint8_t* bytes = file->current.data() + slot * 4096 + root;
            prMemWriteLeU32(bytes + 8, 3);
            prMemWriteLeU64(bytes + 104, 0);
        }
    }
    file->durable = file->current;
    PrMailStore* store = openOn(&disk);
    CHECK(subjectsOf(store, "INBOX") == "");
    CHECK(handoffLinesOf(store).isEmpty());
    CHECK(prMailStoreStatus(store) == PrStatus_Ok);
    prMailStoreClose(store);
}

TEST_CASE("a repair of a store of which nothing can be read leaves it empty, and says that handoffs may be lost") {
    const PrMailAccountId other = kAccount + 1;
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    makeTwoAccounts(&disk, other);
    // Every root of its database reads as zeros, as sectors that a disk lost read.
    SimulatedFile* file = simulatedDiskFile(&disk, "/store/data");
    REQUIRE(file != nullptr);
    REQUIRE(file->current.count() >= 4 * 4096);
    prMemZero(file->current.data(), 4 * 4096);
    file->durable = file->current;
    PrMailStore* store = nullptr;
    CHECK(prMailStoreOpen(&disk, "/store", nullptr, &store) == PrStatus_InvalidData);
    PrMailStoreRepair repair{};
    REQUIRE(prMailStoreRepair(&disk, "/store", nullptr, &repair) == PrStatus_Ok);
    CHECK(repair.handoffsLost);
    store = openOn(&disk);
    CHECK(subjectsOf(store, "INBOX") == "");
    CHECK(handoffLinesOf(store).isEmpty());
    CHECK(prMailStoreStatus(store) == PrStatus_Ok);
    prMailStoreClose(store);
}

TEST_CASE("a handoff is durable once the call returns, and what the server reported need not be") {
    PrMailStore* store = openFresh("durable");
    write(store, [](MailModel& model) {
        putFolder(model, "INBOX");
        putMessage(model, "INBOX", 1, 1, "one", 0);
    });
    // Returns true if every commit of the store is durable.
    auto durable = [&] {
        PrStorageSnapshot* snapshot = mailStoreSnapshot(store, nullptr);
        REQUIRE(snapshot != nullptr);
        bool all = prStorageSnapshotDurableCommit(snapshot) == prStorageSnapshotCommit(snapshot);
        prStorageSnapshotRelease(snapshot);
        return all;
    };
    auto reported = [&] { write(store, [](MailModel& model) { mailModelServerFlags(model, "INBOX", 1, 0); }); };
    // What the server reported, which it reports again, may be lost.
    CHECK_FALSE(durable());
    // A handoff, the only copy of what the user wrote, may not.
    REQUIRE(draftOf(store, "d@x"));
    CHECK(durable());
    reported();
    CHECK_FALSE(durable());
    REQUIRE(submitOf(store, "d@x"));
    CHECK(durable());
    reported();
    REQUIRE(prMailStoreDiscard(store, "d@x"));
    CHECK(durable());
    prMailStoreClose(store);
}

TEST_CASE("a store keeps a handoff by its Message-ID, replaced by a later write of any kind, and drops it only for "
        "the write that the server took") {
    PrMailStore* store = openFresh("handoffs");
    // A message without a Message-ID, or a submission without a recipient, is no handoff.
    CHECK_FALSE(putHandoff(store, kAccount, PrMailHandoffKind_Draft, "Subject: none\r\n\r\nhi"));
    PrMailHandoffDesc alone{
        .account = kAccount,
        .kind = PrMailHandoffKind_Submit,
        .bytes = prStringBytes("Message-ID: <a@x>\r\n\r\nhi"),
    };
    CHECK_FALSE(prMailStoreHandoff(store, &alone));
    CHECK(handoffsOf(store).isEmpty());
    REQUIRE(draftOf(store, "d1@x", "first"));
    REQUIRE(putHandoff(store, kAccount + 1, PrMailHandoffKind_Draft, "Message-ID: <d2@x>\r\n\r\nother"));
    uint64_t first = numberOf(store, "d1@x");
    CHECK(handoffsOf(store) == format("{} 1 d1@x #{} [Message-ID: <d1@x>\r\n\r\nfirst]\n"
        "{} 1 d2@x #{} [Message-ID: <d2@x>\r\n\r\nother]\n", kAccount, first, kAccount + 1, first + 1));
    // The view shows each, in the order written, and an account's alone if asked.
    PrMailView* view = prMailStoreView(store);
    PrMailHandoff shown[2];
    REQUIRE(prMailViewHandoffs(view, 0, shown, 2) == 2);
    CHECK(shown[0].messageId == "d1@x");
    CHECK(shown[1].account == kAccount + 1);
    REQUIRE(prMailViewHandoffs(view, kAccount + 1, shown, 2) == 1);
    CHECK(shown[0].messageId == "d2@x");
    prMailViewRelease(view);
    // Written again, it holds the latest, and the server's taking the write before changes nothing.
    REQUIRE(draftOf(store, "d1@x", "later"));
    uint64_t later = numberOf(store, "d1@x");
    CHECK(later > first);
    CHECK(mailHandoffAcknowledged(store, "d1@x", first, false) == PrStatus_NotFound);
    CHECK(mailHandoffHold(store, "d1@x", first, "refused") == PrStatus_NotFound);
    CHECK(numberOf(store, "d1@x") == later);
    // Sent, it is a submission in its draft's place; taken, it is the copy for Sent, numbered afresh, which leaves once
    // the server takes that.
    REQUIRE(submitOf(store, "d1@x"));
    uint64_t submitted = numberOf(store, "d1@x");
    REQUIRE(mailHandoffAcknowledged(store, "d1@x", submitted, true) == PrStatus_Ok);
    uint64_t copied = numberOf(store, "d1@x");
    CHECK(copied > submitted);
    view = prMailStoreView(store);
    REQUIRE(prMailViewHandoffs(view, kAccount, shown, 1) == 1);
    CHECK(shown[0].kind == PrMailHandoffKind_Sent);
    CHECK(prStringContains(prStringFromBytes(shown[0].bytes), "Bcc: hidden@example.com"));
    prMailViewRelease(view);
    REQUIRE(mailHandoffAcknowledged(store, "d1@x", copied, true) == PrStatus_Ok);
    CHECK(numberOf(store, "d1@x") == 0);
    // A hold keeps it until the user retries it, and only a held one is retried; a discard drops it whatever it holds.
    REQUIRE(mailHandoffHold(store, "d2@x", numberOf(store, "d2@x"), "refused") == PrStatus_Ok);
    CHECK(prStringContains(handoffsOf(store).view(), "held refused"));
    REQUIRE(prMailStoreRetry(store, "<d2@x>"));
    CHECK_FALSE(prMailStoreRetry(store, "d2@x"));
    CHECK_FALSE(prStringContains(handoffsOf(store).view(), "held"));
    REQUIRE(prMailStoreDiscard(store, "d2@x"));
    CHECK(handoffsOf(store).isEmpty());
    prMailStoreClose(store);
}

TEST_CASE("a message that the server identifies in every folder keeps its bytes once, until no folder holds it") {
    PrMailStore* store = openFresh("shared");
    write(store, [](MailModel& model) {
        putFolder(model, "INBOX");
        putFolder(model, "All Mail");
        putFolder(model, "Work");
        putMessage(model, "INBOX", 4, 1, "hello", 0, 77);
        putMessage(model, "All Mail", 900, 1, "hello", 0, 77);
        putMessage(model, "Work", 12, 1, "hello", 0, 77);
        putMessage(model, "INBOX", 5, 2, "alone", 0);
    });
    write(store, [](MailModel& model) {
        mailModelPutBody(model, "INBOX", 4, prStringBytes("shared bytes"));
        mailModelPutBody(model, "INBOX", 5, prStringBytes("own bytes"));
    });
    // A body stored through one folder can be read through each.
    CHECK(bodyOf(store, "All Mail", 900) == "shared bytes");
    CHECK(bodyOf(store, "Work", 12) == "shared bytes");
    CHECK(bodyOf(store, "INBOX", 5) == "own bytes");
    PrMailView* view = prMailStoreView(store);
    PrMailSummary summary;
    REQUIRE(prMailViewMessage(view, kAccount, "Work", 12, &summary));
    CHECK(summary.bodyKept);
    prMailViewRelease(view);

    // The body stays while any folder holds the message, through a server expunge from one folder and a local removal
    // from another.
    write(store, [](MailModel& model) { mailModelRemove(model, "INBOX", 4); });
    CHECK(bodyOf(store, "All Mail", 900) == "shared bytes");
    write(store, [](MailModel& model) { mailModelRemoveFolder(model, "Work"); });
    CHECK(bodyOf(store, "All Mail", 900) == "shared bytes");
    // It is removed with the last holder, and a message with the same id added again has no body.
    write(store, [](MailModel& model) { mailModelClearFolder(model, "All Mail"); });
    write(store, [](MailModel& model) { putMessage(model, "INBOX", 6, 3, "hello", 0, 77); });
    CHECK(bodyOf(store, "INBOX", 6) == "<none>");
    // A message's own body is removed with the message.
    write(store, [](MailModel& model) { mailModelRemove(model, "INBOX", 5); });
    write(store, [](MailModel& model) { putMessage(model, "INBOX", 5, 2, "alone", 0); });
    CHECK(bodyOf(store, "INBOX", 5) == "<none>");

    // Removing and adding in one update updates the counts for both.
    write(store, [](MailModel& model) {
        putMessage(model, "Archive", 1, 1, "moved", 0, 88);
        mailModelPutBody(model, "Archive", 1, prStringBytes("moving"));
    });
    write(store, [](MailModel& model) {
        mailModelRemove(model, "Archive", 1);
        putMessage(model, "INBOX", 30, 1, "moved", 0, 88);
    });
    CHECK(bodyOf(store, "INBOX", 30) == "moving");
    prMailStoreClose(store);
}

TEST_CASE("a summary of a message that the store holds brings only its flags, never another date or id") {
    PrMailStore* store = openFresh("summarized-again");
    write(store, [](MailModel& model) {
        putFolder(model, "INBOX");
        putMessage(model, "INBOX", 4, 1, "hello", 0, 77);
    });
    write(store, [](MailModel& model) { mailModelPutBody(model, "INBOX", 4, prStringBytes("bytes")); });
    // The server reports the message again, with a date that reads otherwise and without its id, and read.
    write(store, [](MailModel& model) { putMessage(model, "INBOX", 4, 9, "hello", PrMailFlag_Seen, 0); });
    CHECK(subjectsOf(store, "INBOX") == "hello");
    CHECK(bodyOf(store, "INBOX", 4) == "bytes");
    PrMailView* view = prMailStoreView(store);
    PrMailSummary summary;
    REQUIRE(prMailViewMessage(view, kAccount, "INBOX", 4, &summary));
    CHECK(summary.flags == PrMailFlag_Seen);
    CHECK(summary.date.day == 1);
    CHECK(prMailViewMessageCount(view, kAccount, "INBOX") == 1);
    prMailViewRelease(view);
    prMailStoreClose(store);
}

TEST_CASE("a store keeps each account's mail apart, and drops the mail of the accounts that its owner gave up") {
    PrMailStore* store = openFresh("accounts");
    PrMailAccountId other = kAccount + 1;
    PrMailAccountId last = 0xffffffffu;
    // Accounts keep same-named folders separate.
    write(store, [](MailModel& model) {
        putFolder(model, "INBOX");
        putMessage(model, "INBOX", 1, 1, "mine", 0);
    });
    writeTo(store, other, [](MailModel& model) {
        putFolder(model, "INBOX");
        putMessage(model, "INBOX", 1, 2, "theirs", 0);
    });
    writeTo(store, last, [](MailModel& model) {
        putFolder(model, "INBOX");
        putMessage(model, "INBOX", 1, 3, "last", 0);
    });
    REQUIRE(draftOf(store, "mine@x"));
    REQUIRE(putHandoff(store, other, PrMailHandoffKind_Draft, "Message-ID: <theirs@x>\r\n\r\nhi"));
    CHECK(subjectsOf(store, "INBOX") == "mine");
    CHECK(subjectsOf(store, "INBOX", other) == "theirs");
    CHECK(subjectsOf(store, "INBOX", last) == "last");

    // Keeping some accounts removes the mail of the others, the account with the highest id among them, and their
    // handoffs, and leaves the store's own keys, such as its version, which a reopen would otherwise rewrite.
    PrMailAccountId kept[] = {kAccount};
    REQUIRE(prMailStoreKeepAccounts(store, kept, 1));
    CHECK(subjectsOf(store, "INBOX") == "mine");
    CHECK(subjectsOf(store, "INBOX", other).isEmpty());
    CHECK(subjectsOf(store, "INBOX", last).isEmpty());
    PrMailView* view = prMailStoreView(store);
    CHECK(prMailViewFolderCount(view, other) == 0);
    CHECK(prMailViewFolderCount(view, last) == 0);
    CHECK(prMailViewFolderCount(view, kAccount) == 1);
    prMailViewRelease(view);
    CHECK(numberOf(store, "mine@x") != 0);
    CHECK(numberOf(store, "theirs@x") == 0);
    // Keeping none removes all of the accounts' mail and handoffs.
    REQUIRE(prMailStoreKeepAccounts(store, nullptr, 0));
    CHECK(subjectsOf(store, "INBOX").isEmpty());
    CHECK(handoffsOf(store).isEmpty());
    prMailStoreClose(store);
}

TEST_CASE("a summary keeps a message's envelope") {
    MailSummaryRecord summary{
        .message = 7,
        .size = 10,
        .fromName = "Ann",
        .fromAddress = "ann@example.com",
        .subject = "hi",
        .from = "Ann <ann@example.com>",
        .replyTo = "list@example.com",
        .to = "Bob <bob@example.com>",
        .cc = "cy@example.com",
        .messageId = "<1@example.com>",
        .inReplyTo = "<0@example.com>",
    };
    MailBytes bytes{};
    mailEncodeSummary(bytes, summary);
    MailSummaryRecord read;
    REQUIRE(mailDecodeSummary(PrByteView{bytes.data, bytes.count}, &read));
    CHECK(read.subject == "hi");
    CHECK(read.from == "Ann <ann@example.com>");
    CHECK(read.sender.isEmpty());
    CHECK(read.replyTo == "list@example.com");
    CHECK(read.to == "Bob <bob@example.com>");
    CHECK(read.cc == "cy@example.com");
    CHECK(read.bcc.isEmpty());
    CHECK(read.messageId == "<1@example.com>");
    CHECK(read.inReplyTo == "<0@example.com>");
    // A truncated record does not decode.
    CHECK(!mailDecodeSummary(PrByteView{bytes.data, bytes.count - 1}, &read));
    bytes.reset();
}

TEST_CASE("a store of another version, or of none but with records, is emptied as it opens") {
    for (uint32_t versioned = 0; versioned < 2; ++versioned) {
        CAPTURE(versioned);
        PrMailStore* store = openFresh("version");
        write(store, [](MailModel& model) {
            putFolder(model, "INBOX");
            putMessage(model, "INBOX", 1, 1, "dropped", 0);
        });
        REQUIRE(submitOf(store, "s@x"));
        REQUIRE(draftOf(store, "d@x"));
        // The store as another build left it: of an older version, or of none.
        commitRaw(store, [&](PrStorageBatch* batch) {
            MailBytes key = storeKey(kMailKeyVersion);
            const uint8_t older = kMailVersion - 1;
            if (versioned != 0)
                prStorageBatchPut(batch, PrByteView{key.data, key.count}, PrByteView{&older, 1});
            else
                prStorageBatchRemove(batch, PrByteView{key.data, key.count});
            key.reset();
        });
        prMailStoreClose(store);
        String directory = format("{}/store-version", PR_MAIL_TEST_DIR);
        REQUIRE(prMailStoreOpen(systemFiles(), directory, nullptr, &store) == PrStatus_Ok);
        CHECK(subjectsOf(store, "INBOX").isEmpty());
        CHECK(handoffsOf(store).isEmpty());
        prMailStoreClose(store);

        // A store at this build's version keeps what it holds.
        REQUIRE(prMailStoreOpen(systemFiles(), directory, nullptr, &store) == PrStatus_Ok);
        write(store, [](MailModel& model) {
            putFolder(model, "INBOX");
            putMessage(model, "INBOX", 1, 1, "again", 0);
        });
        prMailStoreClose(store);
        REQUIRE(prMailStoreOpen(systemFiles(), directory, nullptr, &store) == PrStatus_Ok);
        CHECK(subjectsOf(store, "INBOX") == "again");
        prMailStoreClose(store);
    }
}

TEST_CASE("a view's folders stay valid as long as the view, whichever accounts it reads after them") {
    PrMailStore* store = openFresh("view-accounts");
    writeTo(store, 1, [](MailModel& model) { putFolder(model, "Projects/Alpha"); });
    writeTo(store, 2, [](MailModel& model) { putFolder(model, "Receipts/2026"); });
    PrMailView* view = prMailStoreView(store);
    REQUIRE(prMailViewFolderCount(view, 1) == 1);
    PrMailFolder first = prMailViewFolder(view, 1, 0);
    PrMailFolder found{};
    REQUIRE(prMailViewFindFolder(view, 1, "Projects/Alpha", &found));
    REQUIRE(prMailViewFolderCount(view, 2) == 1);
    CHECK(prMailViewFolder(view, 2, 0).name == "Receipts/2026");
    CHECK(first.name == "Projects/Alpha");
    CHECK(found.name == "Projects/Alpha");
    CHECK(prMailViewFolder(view, 1, 0).name == "Projects/Alpha");
    prMailViewRelease(view);
    prMailStoreClose(store);
}

TEST_CASE("handoffs that lost the record of the next number number new ones past those held") {
    PrMailStore* store = openFresh("next-handoff");
    REQUIRE(draftOf(store, "a@x"));
    REQUIRE(draftOf(store, "b@x"));
    uint64_t held = numberOf(store, "b@x");
    commitRaw(store, [](PrStorageBatch* batch) {
        MailBytes key = storeKey(kMailKeyNextHandoff);
        prStorageBatchRemove(batch, PrByteView{key.data, key.count});
        key.reset();
    });
    REQUIRE(draftOf(store, "c@x"));
    CHECK(numberOf(store, "c@x") > held);
    CHECK(handoffLinesOf(store).count() == 3);
    prMailStoreClose(store);
}

TEST_CASE("a change whose reads meet damage is refused, and the store shows what it can read") {
    PrMailStore* store = openFresh("damaged");
    write(store, [](MailModel& model) {
        putFolder(model, "INBOX");
        for (uint32_t uid = 1; uid <= 60; ++uid)
            putMessage(model, "INBOX", uid, uint8_t(1 + uid % 28), uid == 60 ? "the last" : "a subject to fill pages", 0);
        mailModelRecount(model, "INBOX");
    });
    REQUIRE(draftOf(store, "d@x"));
    prMailStoreClose(store);
    // The page of the last message's summary, which holds summaries alone, as they sort after the store's other keys.
    String directory = format("{}/store-damaged", PR_MAIL_TEST_DIR);
    damagePagesWith(directory, "the last");

    // The store opens, and a change that reads a damaged summary commits nothing: the store neither acts on what it
    // could not read nor drops what it holds.
    REQUIRE(prMailStoreOpen(systemFiles(), directory, nullptr, &store) == PrStatus_Ok);
    CHECK(prMailStoreStatus(store) == PrStatus_Ok);
    PrStatus status = mailStoreUpdate(store, [](void* PR_NULLABLE, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
        MailModel model;
        mailModelBegin(model, kAccount, snapshot, batch);
        mailModelRemove(model, "INBOX", 60);
        return mailModelEnd(model);
    }, nullptr, PrStorageDurability_Ordered);
    CHECK(status == PrStatus_InvalidData);
    CHECK(prMailStoreStatus(store) == PrStatus_InvalidData);
    CHECK(folderOf(store, "INBOX").messages == 60);
    String subjects = subjectsOf(store, "INBOX");
    CHECK(prStringFind(subjects.view(), "the last") == subjects.view().size);
    CHECK(prStringFind(subjects.view(), "a subject") != subjects.view().size);
    // What does not read the damage goes on, and a page of messages holds those it cannot read in their places.
    PrMailView* view = prMailStoreView(store);
    CHECK(prMailViewMessageCount(view, kAccount, "INBOX") == 60);
    PrMailSummary page[60];
    REQUIRE(prMailViewMessages(view, kAccount, "INBOX", 0, 60, page) == 60);
    uint32_t uids[60];
    REQUIRE(prMailViewMessageUids(view, kAccount, "INBOX", 0, 60, uids) == 60);
    uint32_t unread = 0;
    for (uint32_t i = 0; i < 60; ++i) {
        CHECK(page[i].uid == uids[i]);
        if (page[i].uid == 60)
            CHECK(page[i].subject.size == 0);
        unread += page[i].subject.size == 0 ? 1 : 0;
    }
    CHECK((unread != 0 && unread < 60));
    prMailViewRelease(view);
    CHECK(handoffLinesOf(store).count() == 1);
    CHECK(draftOf(store, "e@x"));
    // The store reports the damage until it is closed, though later changes save.
    CHECK(prMailStoreStatus(store) == PrStatus_InvalidData);
    prMailStoreClose(store);

    // A view that meets the damage reports it too, though it shows what it can read.
    REQUIRE(prMailStoreOpen(systemFiles(), directory, nullptr, &store) == PrStatus_Ok);
    CHECK(prMailStoreStatus(store) == PrStatus_Ok);
    subjects = subjectsOf(store, "INBOX");
    CHECK(prStringFind(subjects.view(), "a subject") != subjects.view().size);
    CHECK(prMailStoreStatus(store) == PrStatus_InvalidData);
    prMailStoreClose(store);
}

TEST_CASE("a message's field is read from its own line, never from a line that continues another field") {
    PrStringView bytes = "Subject: a long subject that folds\r\n Message-ID: <chosen@example.com>\r\nMessage-ID:\r\n "
        "<real@example.com>\r\n\r\nbody\r\n";
    CHECK(mailHeaderField(prStringBytes(bytes), "Message-ID") == "<real@example.com>");
    CHECK(mailHeaderField(prStringBytes(bytes), "Subject") == "a long subject that folds");
    CHECK(mailHeaderField(prStringBytes(bytes), "Date").isEmpty());
}

TEST_CASE("a folder's counts never go below zero, and its unseen count never above its count") {
    PrMailStore* store = openFresh("counts");
    write(store, [](MailModel& model) {
        putFolder(model, "INBOX");
        putMessage(model, "INBOX", 1, 1, "one", PrMailFlag_Seen);
        mailModelRecount(model, "INBOX");
    });
    // The stored counts fell behind, and removing more messages than they count takes them below zero.
    write(store, [](MailModel& model) {
        MailFolderRecord folder;
        REQUIRE(mailModelFolder(model, "INBOX", &folder));
        folder.messages = 0;
        folder.unseen = 0;
        mailModelPutFolder(model, "INBOX", folder);
    });
    write(store, [](MailModel& model) { mailModelRemove(model, "INBOX", 1); });
    PrMailView* view = prMailStoreView(store);
    PrMailFolder folder{};
    REQUIRE(prMailViewFindFolder(view, kAccount, "INBOX", &folder));
    CHECK(folder.messages == 0);
    CHECK(folder.unseen == 0);
    prMailViewRelease(view);
    prMailStoreClose(store);
}

TEST_CASE("a view leaves out a record that it cannot decode, of a folder or a handoff, and the store reports it") {
    const uint8_t kinds[] = {kMailKeyFolder, kMailKeyHandoff};
    for (uint8_t kind : kinds) {
        CAPTURE(kind);
        PrMailStore* store = openFresh("undecodable");
        write(store, [](MailModel& model) { putFolder(model, "INBOX"); });
        // A record whose checksum holds, which a later build, or a fault of this one, wrote in a layout that this build
        // does not read.
        MailBytes key{};
        if (kind == kMailKeyFolder)
            mailFolderKey(key, kAccount, kMailKeyFolder, "Other");
        else
            mailHandoffKey(key, "d@x");
        commitRaw(store, [&](PrStorageBatch* batch) {
            const uint8_t later = 0xff;
            prStorageBatchPut(batch, PrByteView{key.data, key.count}, PrByteView{&later, 1});
        });
        key.reset();
        REQUIRE(prMailStoreStatus(store) == PrStatus_Ok);
        PrMailView* view = prMailStoreView(store);
        CHECK(prMailViewFolderCount(view, kAccount) == 1);
        CHECK(prMailViewHandoffs(view, 0, nullptr, 0) == 0);
        prMailViewRelease(view);
        CHECK(prMailStoreStatus(store) == PrStatus_InvalidData);
        prMailStoreClose(store);
    }
}

TEST_CASE("a handoff that the store cannot write is neither made nor discarded" * doctest::skip(!writeLimits())) {
    PrMailStore* store = openFresh("handoff-unwritten");
    // Writes past a file's first byte fail, as on a full disk, so the commit fails.
    limitWrites(1);
    bool saved = draftOf(store, "d1@example.com");
    endWriteLimit();
    CHECK_FALSE(saved);
    CHECK(handoffsOf(store).isEmpty());
    // Nor is a discard of a handoff that the store holds, which stays.
    REQUIRE(draftOf(store, "d1@example.com"));
    limitWrites(1);
    bool discarded = prMailStoreDiscard(store, "<d1@example.com>");
    endWriteLimit();
    CHECK_FALSE(discarded);
    CHECK(handoffLinesOf(store).count() == 1);
    prMailStoreClose(store);
}

TEST_CASE("an account's lock goes with the account, once no session holds it") {
    PrMailStore* store = openFresh("holds");
    String directory = format("{}/store-holds/sessions", PR_MAIL_TEST_DIR);
    PrFileInfo info{};
    PrFileHandle* first = nullptr;
    PrFileHandle* second = nullptr;
    REQUIRE(mailStoreHold(store, 1, &first) == PrStatus_Ok);
    REQUIRE(mailStoreHold(store, 2, &second) == PrStatus_Ok);
    // A second session of an account does not get its lock.
    PrFileHandle* again = nullptr;
    CHECK(mailStoreHold(store, 1, &again) == PrStatus_InvalidState);
    CHECK(again == nullptr);
    prFileHandleClose(second);
    // Account 2's lock goes with it. Account 1's session still runs, so its lock stays until a later call.
    PrMailAccountId kept = 3;
    REQUIRE(prMailStoreKeepAccounts(store, &kept, 1));
    CHECK(prFileInfo(systemFiles(), format("{}/1", directory), &info));
    CHECK_FALSE(prFileInfo(systemFiles(), format("{}/2", directory), &info));
    prFileHandleClose(first);
    REQUIRE(prMailStoreKeepAccounts(store, &kept, 1));
    CHECK_FALSE(prFileInfo(systemFiles(), format("{}/1", directory), &info));
    prMailStoreClose(store);
}

TEST_CASE("each call that changes the store lands whole or not at all whichever write of the disk fails, and a handoff "
        "outlasts a power loss once the call says it saved") {
    for (const UserCall& user : kUserCalls) {
        PrStringView named = user.name;
        CAPTURE(named);
        // What the call leaves, and the writes, barriers and flushes that it takes.
        String before, after;
        uint64_t operations = 0;
        {
            SimulatedDisk disk;
            simulatedDiskInit(&disk, 1);
            PrMailStore* store = openOn(&disk);
            UserHeld held = makeUserStore(store);
            before = userStateOf(store);
            uint64_t start = disk.operations;
            REQUIRE(user.call(store, held));
            operations = disk.operations - start;
            after = userStateOf(store);
            // What the call saves durably outlasts a power loss as soon as it returns.
            if (user.durable)
                CHECK(userStateAfterLoss(disk) == after);
            prMailStoreClose(store);
        }
        REQUIRE(operations != 0);
        CHECK(after != before);
        for (uint64_t at = 1; at <= operations; ++at) {
            for (uint32_t lose = 0; lose < 2; ++lose) {
                bool loss = lose != 0;
                CAPTURE(at);
                CAPTURE(loss);
                SimulatedDisk disk;
                simulatedDiskInit(&disk, at);
                PrMailStore* store = openOn(&disk);
                UserHeld held = makeUserStore(store);
                disk.failAfter = at;
                disk.lossOnFail = loss;
                bool saved = user.call(store, held);
                REQUIRE(disk.failed);
                if (loss) {
                    prMailStoreClose(store);
                    simulatedDiskRestoreLoss(&disk);
                    store = openOn(&disk);
                } else {
                    disk.failed = false;
                    disk.failAfter = 0;
                }
                // A call that failed may have made its change, which a write that failed after it left in doubt, but
                // never a part of it.
                String now = userStateOf(store);
                if (saved && (!loss || user.durable))
                    CHECK(now == after);
                else
                    CHECK((now == before || now == after));
                // The store takes changes again, and opens again as it left them.
                CHECK(draftOf(store, "later@x"));
                String last = userStateOf(store);
                prMailStoreClose(store);
                store = openOn(&disk);
                CHECK(prMailStoreStatus(store) == PrStatus_Ok);
                CHECK(userStateOf(store) == last);
                prMailStoreClose(store);
            }
        }
    }
}

TEST_CASE("a view of a store that cannot be read finds nothing, and so does a copy of it") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    PrMailStore* store = openOn(&disk);
    makeUserStore(store);
    // The shared memory holds no whole root, as a process that died writing one leaves it, so a snapshot reads the
    // roots from the disk, which cannot read them.
    const uint32_t* shared = disk.names.get("/store/shared");
    REQUIRE(shared != nullptr);
    Array<uint8_t>* memory = disk.memories.get(*shared);
    REQUIRE(memory != nullptr);
    prMemFill(memory->data() + 8, 0x5a, 2 * 112);
    disk.unreadableFrom = 1;
    // The view finds nothing, and the store reports what it could not read.
    PrMailView* view = prMailStoreView(store);
    PrMailView* copy = prMailViewCopy(view);
    CHECK(prMailViewFolderCount(copy, kAccount) == 0);
    CHECK(prMailViewMessageCount(copy, kAccount, "INBOX") == 0);
    CHECK(prMailStoreStatus(store) != PrStatus_Ok);
    prMailViewRelease(copy);
    prMailViewRelease(view);
    prMailStoreClose(store);
}

TEST_CASE("a store shows only what it held, whichever byte of it is damaged, reports what it cannot read, and a repair "
        "keeps every handoff unless it says it lost some") {
    // The store's pages, and the true store.
    TrueStore truth;
    uint32_t size = 0;
    {
        SimulatedDisk disk;
        simulatedDiskInit(&disk, 1);
        PrMailStore* store = openOn(&disk);
        makeDamageStore(store);
        truth = trueStoreOf(store);
        prMailStoreClose(store);
        size = simulatedDiskFile(&disk, "/store/data")->current.count();
    }
    REQUIRE(size >= 8 * 4096);
    constexpr uint32_t kOffsets[] = {0, 40, 2048, 4095};
    uint32_t damaged = 0;
    for (uint32_t page = 0; page < size / 4096; ++page) {
        for (uint32_t offset : kOffsets) {
            CAPTURE(page);
            CAPTURE(offset);
            SimulatedDisk disk;
            simulatedDiskInit(&disk, 1);
            PrMailStore* store = openOn(&disk);
            makeDamageStore(store);
            prMailStoreClose(store);
            SimulatedFile* file = simulatedDiskFile(&disk, "/store/data");
            REQUIRE(file->current.count() == size);
            file->current[page * 4096 + offset] ^= 0x5a;
            file->durable = file->current;
            // The store opens, or says that it is damaged; what it shows is true.
            store = nullptr;
            PrStatus opened = prMailStoreOpen(&disk, "/store", nullptr, &store);
            CHECK((opened == PrStatus_Ok || opened == PrStatus_InvalidData));
            if (opened == PrStatus_Ok) {
                if (!checkTrue(store, truth, false))
                    ++damaged;
                prMailStoreClose(store);
            } else {
                ++damaged;
            }
            // A repair leaves a store that reads whole, without the cache, and keeps every handoff unless it says it
            // lost some.
            PrMailStoreRepair repair{};
            REQUIRE(prMailStoreRepair(&disk, "/store", nullptr, &repair) == PrStatus_Ok);
            store = openOn(&disk);
            checkTrue(store, truth, true);
            CHECK(prMailStoreStatus(store) == PrStatus_Ok);
            if (!repair.handoffsLost)
                CHECK(handoffLinesOf(store) == truth.handoffs);
            PrMailView* view = prMailStoreView(store);
            CHECK(prMailViewFolderCount(view, kAccount) == 0);
            prMailViewRelease(view);
            prMailStoreClose(store);
        }
    }
    // Most bytes are of pages that the store reads.
    CHECK(damaged != 0);
}
