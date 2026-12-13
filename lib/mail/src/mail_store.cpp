// Mail stores: accounts' mail, stored for offline use (pr/mail_store.h).

#include "mail/src/mail_store.h"

#include "pr/alloc.h"
#include "pr/file_path.h"
#include "pr/hash_index.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"

#include "mail/src/mail_handoff.h"
#include "mail/src/mail_model.h"
#include "mail/src/mail_record.h"

namespace pr_impl {

// A watcher to call when the store changes.
struct MailWatcher {
    MailStoreChangedFn fn;
    void* PR_NULLABLE context;
};

// A mail store: where its database is and how it opens it, and, which `mutex` guards, the database's handle that
// commits, the handles that it no longer commits through, its watchers and the failure that it met last
// (prMailStoreStatus). A handle that a failure of the disk left refusing commits is opened again in its place, and
// stays open until the store closes, since the store's views may still read its snapshots.
struct MailStore {
    PrFileSystem* fs;
    PrRawString path;
    PrStorageDatabaseOptions options;
    PrMutex mutex;
    PrStorageDatabase* database;
    RawArray<PrStorageDatabase*> retired;
    RawArray<MailWatcher> watchers;
    PrStatus failure;
};

// The folders of an account that a view read: `count` of the view's folders, from `first`.
struct MailViewFolders {
    PrMailAccountId account;
    uint32_t first;
    uint32_t count;
};

// A view: its reference count (used from one thread), its store, which outlives it and learns of the damage that its
// reads meet, a snapshot, or null if the database could not be read, the folders of each account that it read, and the
// message order of the folder listed last. The folders' names are its own, and what else they point to is held by the
// snapshot (mailRead), so that each folder that it returns stays valid as long as the view.
struct MailView {
    uint32_t references;
    MailStore* store;
    PrStorageSnapshot* PR_NULLABLE snapshot;
    RawArray<MailViewFolders> accounts;
    RawArray<PrMailFolder> folders;
    RawArray<MailBytes> folderNames;    // the names that `folders` point to
    bool listed;
    PrMailAccountId listedAccount;
    MailBytes listedFolder;
    RawArray<uint32_t> uids;            // of the listed folder, newest first
    KeyIndex uidIndex;                  // indexes `uids` by UID
    MailBytes key;
};

namespace {

// Notes `status`, the outcome of reading or writing the store's database, as the store's failure if it is one: the
// disk's, or damage's. Other statuses are an update's own reasons not to commit.
void noteFailure(MailStore* store, PrStatus status) {
    if (status != PrStatus_Io && status != PrStatus_InvalidData)
        return;
    prMutexLock(&store->mutex);
    store->failure = status;
    prMutexUnlock(&store->mutex);
}

// Reads the record at `key` in the view as mailRead does, and notes the damage that the read meets as the store's.
bool viewRead(MailView* view, PrByteView key, PrByteView* out) {
    PrStatus failed = PrStatus_Ok;
    bool found = mailRead(view->snapshot, key, out, &failed);
    noteFailure(view->store, failed);
    return found;
}

// Returns `decoded`, whether a record that the view read decoded, and notes one that did not as the store's damage,
// which a view that leaves the record out reports so.
bool viewDecoded(MailView* view, bool decoded) {
    if (!decoded)
        noteFailure(view->store, PrStatus_InvalidData);
    return decoded;
}

// Moves `cursor`, the view's, as mailNext does, and notes the damage that it meets as the store's.
bool viewNext(MailView* view, PrStorageCursor* PR_NULLABLE cursor, PrByteView* key, PrByteView* value) {
    PrStatus failed = PrStatus_Ok;
    bool next = mailNext(cursor, key, value, &failed);
    noteFailure(view->store, failed);
    return next;
}

// Appends the directory of the accounts' locks (mailStoreHold) to `out`. It holds an empty file named by the id of each
// account that has had one, which goes only with its account (forgetHolds).
void appendHoldsPath(const MailStore* store, PrTextBuffer* out) {
    prTextBufferAppend(out, prRawStringView(&store->path));
    prFilePathAppend(out, "sessions");
}

// Collects the names in the directory of the accounts' locks.
void collectHold(void* PR_NULLABLE context, const PrFileDirectoryEntry* entry) {
    static_cast<RawArray<PrRawString>*>(context)->push(prRawStringCopy(entry->name));
}

// Returns true if `name`, a file's in the directory of the accounts' locks, names an account that is not among the
// `count` at `accounts`.
bool holdForgotten(PrStringView name, const PrMailAccountId* PR_NULLABLE accounts, uint32_t count) {
    if (name.size == 0 || name.size > 10)
        return false;
    uint64_t id = 0;
    for (char c : name) {
        if (!prAsciiIsDigit(c))
            return false;
        id = id * 10 + uint64_t(c - '0');
    }
    if (id > UINT32_MAX)
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        if (accounts[i] == id)
            return false;
    }
    return true;
}

// Removes the locks of the accounts that are not among the `count` at `accounts`, each while holding it. A lock that a
// session still holds stays, for a later call: removing its file would let a second session lock a new file of the same
// name. An account's id is never given to another, so no session locks a removed account's file again.
void forgetHolds(MailStore* store, const PrMailAccountId* PR_NULLABLE accounts, uint32_t count) {
    PrTextBuffer path{};
    appendHoldsPath(store, &path);
    size_t directory = path.size;
    RawArray<PrRawString> names{};
    prFileDirectoryEachEntry(store->fs, prTextBufferView(&path), collectHold, &names);
    for (PrRawString& name : names) {
        if (holdForgotten(prRawStringView(&name), accounts, count)) {
            prTextBufferResize(&path, directory);
            prFilePathAppend(&path, prRawStringView(&name));
            PrFileHandle* file = nullptr;
            if (prFileHandleOpen(store->fs, prTextBufferView(&path), PrFileAccess_Write, &file) == PrStatus_Ok &&
                    prFileHandleLock(file, PrFileLock_Exclusive, false) == PrStatus_Ok)
                prFileRemove(store->fs, prTextBufferView(&path));
            prFileHandleClose(file);
        }
        prRawStringReset(&name);
    }
    names.reset();
    prTextBufferReset(&path);
}

// Returns `account`'s folders in the view, in name order, reading them if they have not been read yet.
Span<const PrMailFolder> readFolders(MailView* view, PrMailAccountId account) {
    for (const MailViewFolders& read : view->accounts) {
        if (read.account == account)
            return view->folders.span().slice(read.first, read.count);
    }
    uint32_t first = view->folders.count;
    mailKindKey(view->key, account, kMailKeyFolder);
    PrStorageCursor* cursor = mailCursor(view->snapshot, mailBytesView(view->key));
    PrByteView key{}, value{};
    while (viewNext(view, cursor, &key, &value) && mailStartsWith(key, mailBytesView(view->key))) {
        // The record is read again from the snapshot, which holds it as long as the view, and the name is copied.
        MailFolderRecord record;
        if (!viewRead(view, key, &value) || !viewDecoded(view, mailDecodeFolder(value, &record)))
            continue;
        MailBytes name{};
        mailAppend(name, mailKeyRest(key));
        view->folderNames.push(name);
        view->folders.push(PrMailFolder{
            .name = prStringFromBytes(mailBytesView(name)),
            .label = record.label,
            .delimiter = record.delimiter,
            .role = record.role,
            .selectable = record.selectable,
            .kept = record.kept,
            .messages = record.messages,
            .unseen = record.unseen,
            .uidValidity = record.uidValidity,
        });
    }
    prStorageCursorDestroy(cursor);
    view->accounts.push(MailViewFolders{.account = account, .first = first, .count = view->folders.count - first});
    return view->folders.span().slice(first, view->folders.count - first);
}

// Lists the messages of `account`'s `folder` in the view, newest first, if they have not been listed yet.
void list(MailView* view, PrMailAccountId account, PrStringView folder) {
    if (view->listed && view->listedAccount == account && prStringFromBytes(mailBytesView(view->listedFolder)) == folder)
        return;
    view->listed = true;
    view->listedAccount = account;
    view->listedFolder.clear();
    mailAppend(view->listedFolder, prStringBytes(folder));
    view->uids.clear();
    view->uidIndex.index.clear();
    mailFolderKey(view->key, account, kMailKeyDate, folder);
    PrStorageCursor* cursor = mailCursor(view->snapshot, mailBytesView(view->key));
    PrByteView key{}, value{};
    while (viewNext(view, cursor, &key, &value) && mailStartsWith(key, mailBytesView(view->key))) {
        view->uids.push(mailKeyUid(key));
        view->uidIndex.index.insert(KeyIndex::hashOf(view->uids.last()), view->uids.count - 1);
    }
    prStorageCursorDestroy(cursor);
}

// Sets the view's key to the key of the bytes of message `uid` in `folder`: by `message`, its id across folders, or by
// its folder and UID if it has no such id.
void bodyKey(MailView* view, PrMailAccountId account, PrStringView folder, uint32_t uid, uint64_t message) {
    if (message != 0)
        mailContentKey(view->key, account, message);
    else
        mailMessageKey(view->key, account, kMailKeyBody, folder, uid);
}

// Reads message `uid` in `account`'s `folder` into `*out`, and returns true if the view has it. A message whose summary
// or flags cannot be read, which the store reports, reads as unreadable, rather than otherwise than it is.
bool readMessage(MailView* view, PrMailAccountId account, PrStringView folder, uint32_t uid, PrMailSummary* out) {
    *out = PrMailSummary{};
    PrByteView record{};
    MailSummaryRecord summary;
    mailMessageKey(view->key, account, kMailKeySummary, folder, uid);
    PrStatus failed = PrStatus_Ok;
    bool found = mailRead(view->snapshot, mailBytesView(view->key), &record, &failed);
    if (failed == PrStatus_Ok && !found)
        return false;
    if (failed == PrStatus_Ok && !mailDecodeSummary(record, &summary))
        failed = PrStatus_InvalidData;
    PrMailFlags flags = 0;
    if (failed == PrStatus_Ok) {
        mailMessageKey(view->key, account, kMailKeyFlags, folder, uid);
        bool flagged = mailRead(view->snapshot, mailBytesView(view->key), &record, &failed);
        if (failed == PrStatus_Ok && flagged && !mailDecodeFlags(record, &flags))
            failed = PrStatus_InvalidData;
    }
    if (failed != PrStatus_Ok) {
        noteFailure(view->store, failed);
        *out = PrMailSummary{.uid = uid, .unreadable = true};
        return true;
    }
    bodyKey(view, account, folder, uid, summary.message);
    PrByteView body{};
    *out = PrMailSummary{
        .uid = uid,
        .flags = flags,
        .date = summary.date,
        .size = summary.size,
        .fromName = summary.fromName,
        .fromAddress = summary.fromAddress,
        .subject = summary.subject,
        .from = summary.from,
        .sender = summary.sender,
        .replyTo = summary.replyTo,
        .to = summary.to,
        .cc = summary.cc,
        .bcc = summary.bcc,
        .messageId = summary.messageId,
        .inReplyTo = summary.inReplyTo,
        .bodyKept = viewRead(view, mailBytesView(view->key), &body),
    };
    return true;
}

// Calls each of the store's watchers about a local change to `account`'s mail.
void changed(MailStore* store, PrMailAccountId account) {
    prMutexLock(&store->mutex);
    for (const MailWatcher& watcher : store->watchers)
        watcher.fn(watcher.context, account);
    prMutexUnlock(&store->mutex);
}

// Removes the stored bytes of the messages `uids` in `account`'s `folder` in a database update, and counts how many the
// store had.
struct Purging {
    PrMailAccountId account;
    PrStringView folder;
    PrByteView uids;
    uint32_t purged;
};

PrStatus purge(void* PR_NULLABLE context, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
    Purging& purging = *static_cast<Purging*>(context);
    MailModel model;
    mailModelBegin(model, purging.account, snapshot, batch);
    purging.purged = 0;
    for (uint32_t i = 0; i < mailUidCount(purging.uids); ++i)
        purging.purged += mailModelPurgeBody(model, purging.folder, mailUidAt(purging.uids, i)) ? 1 : 0;
    return mailModelEnd(model);
}

// An update's function, and how its commit reaches the disk.
struct Durable {
    PrStorageUpdateFn fn;
    void* PR_NULLABLE context;
    PrStorageDurability durability;
};

PrStatus updateWith(void* PR_NULLABLE context, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
    const Durable& durable = *static_cast<const Durable*>(context);
    prStorageBatchSetDurability(batch, durable.durability);
    return durable.fn(durable.context, snapshot, batch);
}

// Returns the database's handle that commits.
PrStorageDatabase* databaseOf(MailStore* store) {
    prMutexLock(&store->mutex);
    PrStorageDatabase* database = store->database;
    prMutexUnlock(&store->mutex);
    return database;
}

// Opens the database again in place of `refusing`, a handle that refuses commits, unless another thread has. Returns
// the status of opening it.
PrStatus reopen(MailStore* store, PrStorageDatabase* refusing) {
    prMutexLock(&store->mutex);
    PrStatus status = PrStatus_Ok;
    if (store->database == refusing) {
        PrStorageDatabase* database = nullptr;
        status = prStorageDatabaseOpen(store->fs, prRawStringView(&store->path), &store->options, &database);
        if (status == PrStatus_Ok) {
            store->retired.push(refusing);
            store->database = database;
        }
    }
    prMutexUnlock(&store->mutex);
    return status;
}

PrStatus update(MailStore* store, PrStorageUpdateFn fn, void* PR_NULLABLE context, PrStorageDurability durability) {
    Durable durable{.fn = fn, .context = context, .durability = durability};
    PrStorageDatabase* database = databaseOf(store);
    PrStatus status = prStorageDatabaseUpdate(database, updateWith, &durable);
    // A handle refuses commits, having done nothing, once the disk failed as a commit became the latest. Whether that
    // commit is on the disk is known only from the disk, so the store opens the database again, and the update runs on
    // what it finds. The failure that left the handle refusing was the disk's, which its own commit reported.
    if (status == PrStatus_InvalidState) {
        status = reopen(store, database);
        if (status == PrStatus_Ok)
            status = prStorageDatabaseUpdate(databaseOf(store), updateWith, &durable);
        if (status == PrStatus_InvalidState)
            status = PrStatus_Io;
    }
    noteFailure(store, status);
    return status;
}

// Removes every key of the accounts other than the store and the `count` at `accounts`, in a database update, whatever
// the records under them hold. Each account's keys share a prefix, so each account found is removed as one range.
struct AccountKeeping {
    const PrMailAccountId* PR_NULLABLE accounts;
    uint32_t count;
};

PrStatus keepAccounts(void* PR_NULLABLE context, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
    const AccountKeeping& keeping = *static_cast<const AccountKeeping*>(context);
    MailBytes key{};
    MailBytes end{};
    mailAccountPrefix(key, 1);
    PrStorageCursor* cursor = mailCursor(snapshot, mailBytesView(key));
    PrByteView found{}, value{};
    PrStatus failed = PrStatus_Ok;
    auto keeps = [&](PrMailAccountId account) {
        for (uint32_t i = 0; i < keeping.count; ++i) {
            if (keeping.accounts[i] == account)
                return true;
        }
        return false;
    };
    // The handoffs of accounts that are gone go with them.
    mailKindKey(key, 0, kMailKeyHandoff);
    PrStorageCursor* handoffs = mailCursor(snapshot, mailBytesView(key));
    while (mailNext(handoffs, &found, &value, &failed) && mailStartsWith(found, mailBytesView(key))) {
        MailHandoffRecord record;
        if (!mailDecodeHandoff(value, &record) || !keeps(record.account))
            prStorageBatchRemove(batch, found);
    }
    prStorageCursorDestroy(handoffs);
    while (failed == PrStatus_Ok && mailNext(cursor, &found, &value, &failed) && found.size >= 4) {
        PrMailAccountId account = prMemReadBeU32(found.data);
        bool kept = keeps(account);
        if (account == 0xffffffffu) {
            if (!kept) {
                mailAccountPrefix(key, account);
                prStorageBatchRemoveRange(batch, mailBytesView(key), PrByteView{});
            }
            break;
        }
        mailAccountPrefix(end, account + 1);
        if (!kept) {
            mailAccountPrefix(key, account);
            prStorageBatchRemoveRange(batch, mailBytesView(key), mailBytesView(end));
        }
        prStorageCursorSeek(cursor, mailBytesView(end));
    }
    prStorageCursorDestroy(cursor);
    key.reset();
    end.reset();
    return failed;
}

// Brings the store to the format version of the records that this build reads, in a database update. A store of another
// version, or of none but with records, is emptied, handoffs and all: its engines download the mail again.
PrStatus matchVersion(void* PR_NULLABLE, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
    MailBytes key{};
    mailKindKey(key, 0, kMailKeyVersion);
    PrByteView value{};
    PrStatus failed = PrStatus_Ok;
    bool matches =
        mailRead(snapshot, mailBytesView(key), &value, &failed) && value.size == 1 && value.data[0] == kMailVersion;
    if (!matches && failed == PrStatus_Ok) {
        prStorageBatchRemoveRange(batch, PrByteView{}, PrByteView{});
        const uint8_t version = kMailVersion;
        prStorageBatchPut(batch, mailBytesView(key), PrByteView{&version, 1});
    }
    key.reset();
    return failed;
}

// Notes whether a range of keys that a repair could not read may hold handoffs, which are under account zero.
void noteLost(void* PR_NULLABLE context, PrByteView first, PrByteView end) {
    bool& handoffsLost = *static_cast<bool*>(context);
    MailBytes low{}, high{};
    mailKindKey(low, 0, kMailKeyHandoff);
    mailKindKey(high, 0, kMailKeyHandoff + 1);
    auto before = [](PrByteView a, PrByteView b) {
        size_t size = a.size < b.size ? a.size : b.size;
        int compared = prMemCompare(a.data, b.data, size);
        return compared < 0 || (compared == 0 && a.size < b.size);
    };
    // The range [first, end) meets [low, high) unless it ends at or before `low` or starts at or after `high`.
    bool endsBefore = end.size != 0 && !before(mailBytesView(low), end);
    bool startsAfter = !before(first, mailBytesView(high));
    if (!endsBefore && !startsAfter)
        handoffsLost = true;
    low.reset();
    high.reset();
}

// Drops the whole cache, which the sessions read again, and keeps the store's own records under account zero: the
// format version and the handoffs. Runs in a database update.
PrStatus dropCache(void* PR_NULLABLE, const PrStorageSnapshot*, PrStorageBatch* batch) {
    MailBytes key{};
    mailAccountPrefix(key, 1);
    prStorageBatchRemoveRange(batch, mailBytesView(key), PrByteView{});
    key.reset();
    return PrStatus_Ok;
}

// Notes `status`, the outcome of a read, in `*failed` as mailRead does, and returns whether the read found a record.
bool noteRead(PrStatus status, PrStatus* PR_NULLABLE failed) {
    if (status != PrStatus_Ok && status != PrStatus_NotFound && failed != nullptr && *failed == PrStatus_Ok)
        *failed = status;
    return status == PrStatus_Ok;
}

} // namespace

PrStorageDatabase* mailStoreDatabase(PrMailStore* store) {
    return databaseOf(reinterpret_cast<MailStore*>(store));
}

PrStorageSnapshot* PR_NULLABLE mailStoreSnapshot(PrMailStore* store, PrStatus* PR_NULLABLE failed) {
    MailStore* held = reinterpret_cast<MailStore*>(store);
    PrStorageSnapshot* snapshot = nullptr;
    PrStatus status = prStorageDatabaseSnapshot(databaseOf(held), &snapshot);
    noteFailure(held, status);
    if (status != PrStatus_Ok && failed != nullptr && *failed == PrStatus_Ok)
        *failed = status;
    return snapshot;
}

PrMailView* mailStoreViewOf(PrMailStore* store, PrStorageSnapshot* PR_NULLABLE snapshot) {
    if (snapshot != nullptr)
        prStorageSnapshotRetain(snapshot);
    MailView* view = allocZeroed<MailView>();
    view->references = 1;
    view->store = reinterpret_cast<MailStore*>(store);
    view->snapshot = snapshot;
    return reinterpret_cast<PrMailView*>(view);
}

PrStatus mailStoreUpdate(PrMailStore* store, PrStorageUpdateFn fn, void* PR_NULLABLE context,
        PrStorageDurability durability) {
    return update(reinterpret_cast<MailStore*>(store), fn, context, durability);
}

// Each account's lock is a file of its own in a directory of the store beside the database's files (appendHoldsPath).
PrStatus mailStoreHold(PrMailStore* store, PrMailAccountId account, PrFileHandle* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    MailStore* fields = reinterpret_cast<MailStore*>(store);
    PrTextBuffer path{};
    appendHoldsPath(fields, &path);
    PrStatus status = PrStatus_Io;
    if (prFileDirectoryCreate(fields->fs, prTextBufferView(&path), PrFileDirectoryMode_Private)) {
        PrTextBuffer name{};
        prTextBufferAppendU64(&name, account, 10);
        prFilePathAppend(&path, prTextBufferView(&name));
        prTextBufferReset(&name);
        PrFileHandle* file = nullptr;
        status = prFileHandleOpen(fields->fs, prTextBufferView(&path), PrFileAccess_Create, &file);
        if (status == PrStatus_Ok)
            status = prFileHandleLock(file, PrFileLock_Exclusive, false);
        if (status == PrStatus_Ok)
            *out = file;
        else
            prFileHandleClose(file);
    }
    prTextBufferReset(&path);
    // The lock is the store's, on its disk: a failure other than another's holding it, or a file system that locks
    // nothing, is the disk's, for the store to report.
    if (status != PrStatus_Ok && status != PrStatus_InvalidState && status != PrStatus_NotSupported)
        status = PrStatus_Io;
    noteFailure(fields, status);
    return status;
}

bool mailRead(const PrStorageSnapshot* PR_NULLABLE snapshot, PrByteView key, PrByteView* out, PrStatus* PR_NULLABLE failed) {
    *out = PrByteView{};
    return snapshot != nullptr && noteRead(prStorageSnapshotRead(snapshot, key, out), failed);
}

PrStorageCursor* PR_NULLABLE mailCursor(const PrStorageSnapshot* PR_NULLABLE snapshot, PrByteView key) {
    if (snapshot == nullptr)
        return nullptr;
    PrStorageCursor* cursor = prStorageCursorCreate(snapshot);
    prStorageCursorSeek(cursor, key);
    return cursor;
}

bool mailNext(PrStorageCursor* PR_NULLABLE cursor, PrByteView* key, PrByteView* value, PrStatus* PR_NULLABLE failed) {
    *key = PrByteView{};
    *value = PrByteView{};
    return cursor != nullptr && noteRead(prStorageCursorNext(cursor, key, value), failed);
}

bool mailRoleFolder(const PrStorageSnapshot* PR_NULLABLE snapshot, PrMailAccountId account, PrMailRole role,
        MailBytes& out, PrStatus* PR_NULLABLE failed) {
    MailBytes prefix{};
    mailKindKey(prefix, account, kMailKeyFolder);
    PrStorageCursor* cursor = mailCursor(snapshot, mailBytesView(prefix));
    PrByteView key{}, value{};
    bool found = false;
    while (!found && mailNext(cursor, &key, &value, failed) && mailStartsWith(key, mailBytesView(prefix))) {
        MailFolderRecord record;
        if (mailDecodeFolder(value, &record) && record.role == role) {
            mailBytesSet(out, mailKeyRest(key));
            found = true;
        }
    }
    prStorageCursorDestroy(cursor);
    prefix.reset();
    return found;
}

void mailStoreChanged(PrMailStore* store, PrMailAccountId account) {
    changed(reinterpret_cast<MailStore*>(store), account);
}

void mailStoreWatch(PrMailStore* store, MailStoreChangedFn fn, void* PR_NULLABLE context) {
    MailStore* held = reinterpret_cast<MailStore*>(store);
    prMutexLock(&held->mutex);
    held->watchers.push(MailWatcher{fn, context});
    prMutexUnlock(&held->mutex);
}

void mailStoreUnwatch(PrMailStore* store, void* PR_NULLABLE context) {
    MailStore* held = reinterpret_cast<MailStore*>(store);
    prMutexLock(&held->mutex);
    for (uint32_t i = 0; i < held->watchers.count; ++i) {
        if (held->watchers.data[i].context == context) {
            held->watchers.erase(i);
            break;
        }
    }
    prMutexUnlock(&held->mutex);
}

} // namespace pr_impl

using namespace pr_impl;

struct PrMailStore : MailStore {};
struct PrMailView : MailView {};

PrStatus prMailStoreOpen(PrFileSystem* fs, PrStringView path, const PrStorageDatabaseOptions* PR_NULLABLE options,
        PrMailStore* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrStorageDatabase* database = nullptr;
    PrStatus status = prStorageDatabaseOpen(fs, path, options, &database);
    if (status == PrStatus_NotSupported) {
        status = prStorageDatabaseReset(fs, path);
        if (status == PrStatus_Ok)
            status = prStorageDatabaseOpen(fs, path, options, &database);
    }
    if (status != PrStatus_Ok)
        return status;
    status = prStorageDatabaseUpdate(database, matchVersion, nullptr);
    if (status != PrStatus_Ok) {
        prStorageDatabaseClose(database);
        return status;
    }
    PrMailStore* store = allocZeroed<PrMailStore>();
    store->fs = fs;
    store->path = prRawStringCopy(path);
    store->options = options != nullptr ? *options : prStorageDatabaseOptionsDefault();
    store->database = database;
    prMutexInit(&store->mutex);
    *out = store;
    return PrStatus_Ok;
}

void prMailStoreClose(PrMailStore* PR_NULLABLE store) {
    if (store == nullptr)
        return;
    prStorageDatabaseClose(store->database);
    for (PrStorageDatabase* retired : store->retired)
        prStorageDatabaseClose(retired);
    store->retired.reset();
    prRawStringReset(&store->path);
    store->watchers.reset();
    prMutexReset(&store->mutex);
    prMemoryFree(store);
}

PrStatus prMailStoreRepair(PrFileSystem* fs, PrStringView path, const PrStorageDatabaseOptions* PR_NULLABLE options,
        PrMailStoreRepair* out) {
    *out = PrMailStoreRepair{};
    // The cache is dropped from the copy before it takes the store's place, so that a repair that fails leaves the
    // store as it was, for another to repair whole.
    bool handoffsLost = false;
    bool older = false;
    PrStatus status = prStorageDatabaseRepair(fs, path, options, noteLost, dropCache, &handoffsLost, &older);
    // A repair of an older commit may lose any handoff written since.
    out->handoffsLost = handoffsLost || older;
    // Nothing that the store kept can be read, so it starts again empty: the sessions read the cache from the servers,
    // and the handoffs are lost.
    if (status == PrStatus_InvalidData || status == PrStatus_NotSupported) {
        status = prStorageDatabaseReset(fs, path);
        out->handoffsLost = true;
    }
    return status;
}

PrStatus prMailStoreStatus(const PrMailStore* store) {
    PrMailStore* held = const_cast<PrMailStore*>(store);
    prMutexLock(&held->mutex);
    PrStatus failure = held->failure;
    prMutexUnlock(&held->mutex);
    return failure;
}

PrMailView* prMailStoreView(PrMailStore* store) {
    PrMailView* view = allocZeroed<PrMailView>();
    view->references = 1;
    view->store = store;
    view->snapshot = mailStoreSnapshot(store, nullptr);
    return view;
}

bool prMailStoreKeepAccounts(PrMailStore* store, const PrMailAccountId* PR_NULLABLE accounts, uint32_t count) {
    AccountKeeping keeping{.accounts = accounts, .count = count};
    if (update(store, keepAccounts, &keeping, PrStorageDurability_Ordered) != PrStatus_Ok)
        return false;
    forgetHolds(store, accounts, count);
    return true;
}

bool prMailStoreHandoff(PrMailStore* store, const PrMailHandoffDesc* desc) {
    return mailHandoffPut(store, *desc);
}

bool prMailStoreDiscard(PrMailStore* store, PrStringView messageId) {
    return mailHandoffDiscard(store, messageId);
}

bool prMailStoreRetry(PrMailStore* store, PrStringView messageId) {
    return mailHandoffRetry(store, messageId);
}

uint32_t prMailStorePurge(PrMailStore* store, PrMailAccountId account, PrStringView folder, const uint32_t* uids,
        uint32_t count) {
    if (!mailFolderNameFits(folder))
        return 0;
    MailBytes list{};
    mailAppendUids(list, uids, count);
    Purging purging{.account = account, .folder = folder, .uids = mailBytesView(list), .purged = 0};
    if (update(store, purge, &purging, PrStorageDurability_Ordered) != PrStatus_Ok)
        purging.purged = 0;
    list.reset();
    return purging.purged;
}

void prMailViewRetain(PrMailView* view) {
    ++view->references;
}

void prMailViewRelease(PrMailView* PR_NULLABLE view) {
    if (view == nullptr || --view->references != 0)
        return;
    view->accounts.reset();
    view->folders.reset();
    for (MailBytes& name : view->folderNames)
        name.reset();
    view->folderNames.reset();
    view->listedFolder.reset();
    view->uids.reset();
    view->uidIndex.index.reset();
    view->key.reset();
    prStorageSnapshotRelease(view->snapshot);
    prMemoryFree(view);
}

PrMailView* prMailViewCopy(PrMailView* view) {
    PrMailView* copy = allocZeroed<PrMailView>();
    copy->references = 1;
    copy->store = view->store;
    copy->snapshot = view->snapshot;
    if (copy->snapshot != nullptr)
        prStorageSnapshotRetain(copy->snapshot);
    return copy;
}

uint32_t prMailViewHandoffs(PrMailView* view, PrMailAccountId account, PrMailHandoff* PR_NULLABLE out,
        uint32_t capacity) {
    RawArray<MailHandoffRecord> handoffs{};
    PrStatus failed = PrStatus_Ok;
    mailHandoffsOf(view->snapshot, account, handoffs, &failed);
    noteFailure(view->store, failed);
    for (uint32_t i = 0; out != nullptr && i < handoffs.count && i < capacity; ++i) {
        const MailHandoffRecord& record = handoffs.data[i];
        out[i] = PrMailHandoff{
            .account = record.account,
            .kind = record.kind,
            .number = record.number,
            .messageId = record.messageId,
            .held = record.held,
            .reason = record.reason,
            .bytes = record.bytes,
        };
    }
    uint32_t count = handoffs.count;
    handoffs.reset();
    return count;
}

uint32_t prMailViewFolderCount(PrMailView* view, PrMailAccountId account) {
    return readFolders(view, account).count();
}

PrMailFolder prMailViewFolder(PrMailView* view, PrMailAccountId account, uint32_t index) {
    Span<const PrMailFolder> folders = readFolders(view, account);
    PR_ASSERT(index < folders.count());
    return folders[index];
}

bool prMailViewFindFolder(PrMailView* view, PrMailAccountId account, PrStringView name, PrMailFolder* out) {
    for (const PrMailFolder& folder : readFolders(view, account)) {
        if (folder.name == name) {
            *out = folder;
            return true;
        }
    }
    *out = PrMailFolder{};
    return false;
}

uint32_t prMailViewMessageCount(PrMailView* view, PrMailAccountId account, PrStringView folder) {
    list(view, account, folder);
    return view->uids.count;
}

uint32_t prMailViewMessages(PrMailView* view, PrMailAccountId account, PrStringView folder, uint32_t first,
        uint32_t count, PrMailSummary* out) {
    list(view, account, folder);
    uint32_t read = 0;
    for (uint32_t i = first; i < view->uids.count && read < count; ++i, ++read) {
        // A message that the listing held, which the view finds no longer, can only be damage.
        if (!readMessage(view, account, folder, view->uids.data[i], &out[read])) {
            noteFailure(view->store, PrStatus_InvalidData);
            out[read] = PrMailSummary{.uid = view->uids.data[i], .unreadable = true};
        }
    }
    return read;
}

uint32_t prMailViewMessageUids(PrMailView* view, PrMailAccountId account, PrStringView folder, uint32_t first,
        uint32_t count, uint32_t* out) {
    list(view, account, folder);
    uint32_t read = 0;
    for (uint32_t i = first; i < view->uids.count && read < count; ++i)
        out[read++] = view->uids.data[i];
    return read;
}

uint32_t prMailViewMessageIndex(PrMailView* view, PrMailAccountId account, PrStringView folder, uint32_t uid) {
    list(view, account, folder);
    uint32_t found = view->uidIndex.find(uid, [&](uint32_t at) { return view->uids.data[at]; });
    return found == kHashMissing ? kPrMailNone : found;
}

bool prMailViewMessage(PrMailView* view, PrMailAccountId account, PrStringView folder, uint32_t uid, PrMailSummary* out) {
    return readMessage(view, account, folder, uid, out);
}

bool prMailViewBody(PrMailView* view, PrMailAccountId account, PrStringView folder, uint32_t uid, PrByteView* out) {
    *out = PrByteView{};
    mailMessageKey(view->key, account, kMailKeySummary, folder, uid);
    PrByteView record{};
    MailSummaryRecord summary;
    if (!viewRead(view, mailBytesView(view->key), &record))
        return false;
    if (!mailDecodeSummary(record, &summary)) {
        noteFailure(view->store, PrStatus_InvalidData);
        return false;
    }
    bodyKey(view, account, folder, uid, summary.message);
    return viewRead(view, mailBytesView(view->key), out);
}
