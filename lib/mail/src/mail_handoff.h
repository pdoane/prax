// Handoffs (pr/mail_store.h): the user's messages that the store holds until a server acknowledges them.
//
// A handoff leaves the store only in the commit that records the server's acknowledgement of it, in a write that
// replaces it, or by the owner's discard. An acknowledgement names the number of the write that it delivered, and
// changes nothing if the handoff has been written again since, so a draft autosaved during its APPEND survives it.

#pragma once

#include "pr/mail_store.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/status.h"
#include "pr/storage_database.h"
#include "pr/string_view.h"

#include "mail/src/mail_record.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Reads `account`'s handoffs in `snapshot`, or every account's if `account` is zero, into `out`, in number order. Their
// views are valid until the snapshot is released. A read that fails, or a record that does not decode, sets `*failed`
// as mailRead does, and the record is left out.
void mailHandoffsOf(const PrStorageSnapshot* PR_NULLABLE snapshot, PrMailAccountId account,
    RawArray<MailHandoffRecord>& out, PrStatus* PR_NULLABLE failed);

// Writes, discards and retries handoffs: prMailStoreHandoff, prMailStoreDiscard and prMailStoreRetry.
bool mailHandoffPut(PrMailStore* store, const PrMailHandoffDesc& desc);
bool mailHandoffDiscard(PrMailStore* store, PrStringView messageId);
bool mailHandoffRetry(PrMailStore* store, PrStringView messageId);

// Records, durably, that the server acknowledged the handoff `messageId` as written by write `number`. A submission
// becomes the message's Sent handoff if `copy`, and otherwise leaves, as every other kind does. Returns NotFound,
// changing nothing, if the store holds no such handoff from that write, and otherwise the status of the commit.
PrStatus mailHandoffAcknowledged(PrMailStore* store, PrStringView messageId, uint64_t number, bool copy);

// Holds the handoff `messageId`, as written by write `number`, with `why`, as the server refused it for good. Returns
// as mailHandoffAcknowledged does.
PrStatus mailHandoffHold(PrMailStore* store, PrStringView messageId, uint64_t number, PrStringView why);

// The acknowledgements of handoffs that the store could not record, in order. Their owner records them before it
// delivers anything more, and delivers none of them again meanwhile, so that a store that fails does not have a handoff
// go to its server again and again.
struct MailAcknowledgements {
    struct Entry {
        PrRawString messageId;
        uint64_t number;
        bool copy;
    };
    RawArray<Entry> entries;
};

// Records the server's acknowledgement, as mailHandoffAcknowledged does, and keeps it in `pending` if the store cannot.
// Returns the status of the commit.
PrStatus mailAcknowledge(PrMailStore* store, MailAcknowledgements& pending, PrStringView messageId, uint64_t number,
    bool copy);

// Records the acknowledgements that `pending` keeps, in order, and returns true once none is left.
bool mailAcknowledgementsRecord(PrMailStore* store, MailAcknowledgements& pending);

// Returns true if `pending` keeps the acknowledgement of the handoff `messageId` as written by write `number`.
bool mailAcknowledgementsContain(const MailAcknowledgements& pending, PrStringView messageId, uint64_t number);

// Frees what `pending` keeps.
void mailAcknowledgementsReset(MailAcknowledgements& pending);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
