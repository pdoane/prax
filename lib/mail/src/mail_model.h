// Mail models: the changes to a mail store's records within one database update (pr/storage_database.h): what the
// server reported, and the user's messages to send.
//
// If the server gives a message an id that is the same in every folder, as Gmail does, its bytes are stored once for
// all the folders that hold it, and removed along with the last of them.
//
// A model reads the store's previous state from the update's snapshot, and its own changes from its record of the
// messages that it touched, so that changes within one update build on each other. A read that fails other than for a
// record's absence is noted (mailRead), and the update commits nothing. It keeps the counts of each folder whose
// messages are stored current as messages change, and writes them when the update ends.

#pragma once

#include "pr/hash_index.h"
#include "pr/storage_database.h"

#include "mail/src/mail_record.h"
#include "mail/src/mail_store.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A message that the update touched: its flags key, stored in the model's keys, and its current state.
struct MailTouched {
    uint32_t keyStart;
    uint32_t keySize;
    bool exists;
    bool summarized;                // `date` and `message` are loaded, as a removal needs
    PrMailFlags flags;
    PrDateTime date;
    uint64_t message;               // its message id across folders, or zero
};

// The change in the set of folders that hold the message with id `message`.
struct MailReference {
    uint64_t message;
    int64_t change;
};

// The change in a folder's counts. The folder name is stored in the model's keys.
struct MailFolderDelta {
    uint32_t nameStart;
    uint32_t nameSize;
    int64_t messages;
    int64_t unseen;
};

// A folder record that the update wrote, stored in the model's keys and records.
struct MailFolderWritten {
    uint32_t nameStart;
    uint32_t nameSize;
    uint32_t recordStart;
    uint32_t recordSize;
};

// A mail model: the changes of one update.
struct MailModel {
    uint32_t account;               // the account whose mail the update changes
    const PrStorageSnapshot* snapshot;
    PrStorageBatch* batch;
    PrStatus status;                   // the first read that failed, or Ok
    MailBytes key;                     // the key being built
    MailBytes record;                  // the record being built
    MailBytes keys;                    // storage for `touched` keys and `deltas` and `written` names
    MailBytes records;                 // storage for `written` records
    RawArray<MailTouched> touched;
    HashIndex index;                // indexes `touched` by key
    RawArray<MailFolderDelta> deltas;
    RawArray<MailFolderWritten> written;
    RawArray<MailReference> references;
    KeyIndex referenceIndex;               // indexes `references` by message id
};

// Starts a model for changes to `account`'s mail in an update that reads `snapshot` and writes `batch`.
void mailModelBegin(MailModel& model, uint32_t account, const PrStorageSnapshot* snapshot, PrStorageBatch* batch);

// Writes the counts of folders whose messages changed, removes the bytes of messages that no folder holds anymore, and
// frees the model's memory. Returns the status of the first read that failed, or Ok: what the update returns, which
// commits nothing unless it is Ok.
PrStatus mailModelEnd(MailModel& model);

// Applies `fn` to `account`'s records in one update of `store`, passing it the model. Returns the update's status.
template <typename Fn>
PrStatus mailModelWrite(PrMailStore* store, uint32_t account, const Fn& fn) {
    struct Context {
        uint32_t account;
        const Fn* fn;
    } context{account, &fn};
    return mailStoreUpdate(store, [](void* PR_NULLABLE c, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
        Context& context = *static_cast<Context*>(c);
        MailModel model;
        mailModelBegin(model, context.account, snapshot, batch);
        (*context.fn)(model);
        return mailModelEnd(model);
    }, &context, PrStorageDurability_Ordered);
}

// Reads folder `name`'s record, as the update has left it, into `*out`, and returns true if there is one. Its views
// remain valid until the model writes another folder's record.
bool mailModelFolder(MailModel& model, PrStringView name, MailFolderRecord* out);

// Writes folder `name`'s record.
void mailModelPutFolder(MailModel& model, PrStringView name, const MailFolderRecord& folder);

// Removes folder `name` and all of its messages.
void mailModelRemoveFolder(MailModel& model, PrStringView name);

// Removes all messages of folder `name`, and marks its record as storing none.
void mailModelClearFolder(MailModel& model, PrStringView name);

// Counts the snapshot's messages in folder `name`, and marks its record as storing them, with their counts. The update
// must not have changed the folder's messages.
void mailModelRecount(MailModel& model, PrStringView name);

// Returns true if the store holds message `uid` in `folder`, as the update has left it.
bool mailModelHas(MailModel& model, PrStringView folder, uint32_t uid);

// Adds message `uid` in `folder` as the server reported it, or replaces its flags if the store already holds it.
void mailModelPutMessage(MailModel& model, PrStringView folder, uint32_t uid, const MailSummaryRecord& summary,
    PrMailFlags flags);

// Sets the flags of message `uid` in `folder` as the server reported them. Does nothing if the store does not hold the
// message.
void mailModelServerFlags(MailModel& model, PrStringView folder, uint32_t uid, PrMailFlags flags);

// Removes message `uid` in `folder`, including its bytes.
void mailModelRemove(MailModel& model, PrStringView folder, uint32_t uid);

// Records `uidValidity` as `folder`'s UIDVALIDITY, which the UIDs of its stored messages belong to, recording the
// folder if the store has no record of it.
void mailModelSetValidity(MailModel& model, PrStringView folder, uint32_t uidValidity);

// Stores the bytes of message `uid` in `folder`. Does nothing if the store does not hold the message.
void mailModelPutBody(MailModel& model, PrStringView folder, uint32_t uid, PrByteView bytes);

// Removes the stored bytes of message `uid` in `folder` locally. The server still has them, and the engine downloads
// them again when requested. If the message has an id shared across folders, its bytes are removed for every folder.
// Returns true if the store had them.
bool mailModelPurgeBody(MailModel& model, PrStringView folder, uint32_t uid);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
