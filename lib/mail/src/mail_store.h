// The parts of a mail store (pr/mail_store.h) that an engine (pr/mail.h) uses: its database, how its records are read,
// and watchers called after each local change, which wake the changed account's engine to send the change.

#pragma once

#include "pr/file.h"
#include "pr/mail_store.h"
#include "pr/storage_database.h"

#include "mail/src/mail_record.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Called on the changing thread after a local change to `account`'s mail commits.
typedef void (*MailStoreChangedFn)(void* PR_NULLABLE context, PrMailAccountId account);

// Returns the store's database.
PrStorageDatabase* mailStoreDatabase(PrMailStore* store);

// Returns a snapshot of the store's latest commit, which the caller releases, or null if the database cannot be read,
// and then sets `*failed` as a read does. Reading a null snapshot finds no records.
PrStorageSnapshot* PR_NULLABLE mailStoreSnapshot(PrMailStore* store, PrStatus* PR_NULLABLE failed);

// Returns a view of `snapshot`, one of `store`'s, which holds a reference to it, as prMailStoreView returns one of the
// latest commit. A view of a null snapshot, as a store that could not be read gives, finds nothing.
PrMailView* mailStoreViewOf(PrMailStore* store, PrStorageSnapshot* PR_NULLABLE snapshot);

// Commits the writes that `fn` makes, as prStorageDatabaseUpdate does. Every change to the store goes through it.
PrStatus mailStoreUpdate(PrMailStore* store, PrStorageUpdateFn fn, void* PR_NULLABLE context,
    PrStorageDurability durability);

// Holds `account` for its session (pr/mail_session.h): sets `*out` to a handle whose lock no second session, in any
// process, can take while the handle is open, which the session closes when it ends. Returns Ok, InvalidState if the
// account is held already, NotSupported if the file system locks no files, or Io as it fails otherwise, which is the
// store's failure (prMailStoreStatus). On failure, `*out` is null.
PrStatus mailStoreHold(PrMailStore* store, PrMailAccountId account, PrFileHandle* PR_NULLABLE* PR_NONNULL out);

// The reads of the store's records. Each one that fails other than for a record's absence sets `*failed`, if it is not
// null and still Ok, to its status: an update that reads damage commits nothing and returns it, rather than act on
// records that are not there. A view shows what it can read, and notes the damage that it meets as its store's failure
// (prMailStoreStatus).

// Reads the record at `key` in `snapshot` into `*out`, and returns true if there is one. Its view is valid until the
// snapshot is released.
bool mailRead(const PrStorageSnapshot* PR_NULLABLE snapshot, PrByteView key, PrByteView* out, PrStatus* PR_NULLABLE failed);

// Creates a cursor on `snapshot` at the first key at or after `key`, or returns null if `snapshot` is null.
PrStorageCursor* PR_NULLABLE mailCursor(const PrStorageSnapshot* PR_NULLABLE snapshot, PrByteView key);

// Steps `cursor` to its next record, and returns true if there is one. Its views are valid until the cursor's next call
// (prStorageCursorNext).
bool mailNext(PrStorageCursor* PR_NULLABLE cursor, PrByteView* key, PrByteView* value, PrStatus* PR_NULLABLE failed);

// Copies into `out` the name of `account`'s folder with `role` as a listing recorded it in `snapshot`, and returns true
// if there is one.
bool mailRoleFolder(const PrStorageSnapshot* PR_NULLABLE snapshot, PrMailAccountId account, PrMailRole role,
    MailBytes& out, PrStatus* PR_NULLABLE failed);

// Calls the store's watchers (mailStoreWatch) about a local change to `account`'s mail.
void mailStoreChanged(PrMailStore* store, PrMailAccountId account);

// Adds watcher `fn`, called after each local change commits, until mailStoreUnwatch removes it.
void mailStoreWatch(PrMailStore* store, MailStoreChangedFn fn, void* PR_NULLABLE context);

// Removes the watcher that mailStoreWatch added with `context`. It is not called after this returns.
void mailStoreUnwatch(PrMailStore* store, void* PR_NULLABLE context);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
