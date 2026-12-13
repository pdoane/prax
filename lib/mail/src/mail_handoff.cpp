// Handoffs (mail_handoff.h).

#include "mail/src/mail_handoff.h"

#include "pr/mem.h"
#include "pr/sort.h"
#include "pr/span.h"
#include "pr/string_ops.h"

#include "mail/src/mail_store.h"

namespace pr_impl {

namespace {

// A change to the handoffs, made in a database update.
enum {
    HandoffStep_Put,                // write `desc`
    HandoffStep_Discard,            // remove the handoff
    HandoffStep_Retry,              // clear the handoff's hold
    HandoffStep_Acknowledged,       // remove the handoff written by `number`, or make it a Sent copy if `copy`
    HandoffStep_Hold,               // hold the handoff written by `number`, with `why`
};
typedef uint8_t HandoffStep;

struct Handoffing {
    HandoffStep step;
    PrStringView messageId;
    const PrMailHandoffDesc* PR_NULLABLE desc;
    uint64_t number;
    bool copy;
    PrStringView why;
    PrMailAccountId account;        // the account whose handoffs changed, or zero
};

// Returns the number for a new write: past the store's record of the next, and past every handoff that it holds, so
// that no number is used twice even if its record of the next was lost, as to damage that a repair dropped. Writes the
// record of the next.
uint64_t nextNumber(const PrStorageSnapshot* snapshot, PrStorageBatch* batch, PrStatus* failed) {
    MailBytes key{};
    mailKindKey(key, 0, kMailKeyNextHandoff);
    PrByteView value{};
    uint64_t number = 1;
    if (mailRead(snapshot, mailBytesView(key), &value, failed) && value.size == 8)
        number = prMemReadBeU64(value.data);
    RawArray<MailHandoffRecord> handoffs{};
    mailHandoffsOf(snapshot, 0, handoffs, failed);
    for (const MailHandoffRecord& handoff : handoffs) {
        if (handoff.number >= number)
            number = handoff.number + 1;
    }
    handoffs.reset();
    MailBytes next{};
    mailAppendU64(next, number + 1);
    prStorageBatchPut(batch, mailBytesView(key), mailBytesView(next));
    key.reset();
    next.reset();
    return number;
}

// Writes `record` under `key`.
void put(PrStorageBatch* batch, const MailBytes& key, const MailHandoffRecord& record) {
    MailBytes bytes{};
    mailEncodeHandoff(bytes, record);
    prStorageBatchPut(batch, mailBytesView(key), mailBytesView(bytes));
    bytes.reset();
}

PrStatus apply(void* PR_NULLABLE context, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
    Handoffing& handoffing = *static_cast<Handoffing*>(context);
    PrStatus failed = PrStatus_Ok;
    MailBytes key{};
    mailHandoffKey(key, handoffing.messageId);
    PrByteView value{};
    MailHandoffRecord record{};
    bool found = mailRead(snapshot, mailBytesView(key), &value, &failed);
    if (found && !mailDecodeHandoff(value, &record) && handoffing.step != HandoffStep_Put &&
            handoffing.step != HandoffStep_Discard)
        failed = PrStatus_InvalidData;
    PrStatus status = failed;
    if (status == PrStatus_Ok) {
        switch (handoffing.step) {
            case HandoffStep_Put: {
                const PrMailHandoffDesc& desc = *handoffing.desc;
                MailBytes recipients{};
                mailAppendRecipients(recipients, desc.recipients, desc.recipientCount);
                bool submit = desc.kind == PrMailHandoffKind_Submit;
                uint64_t number = nextNumber(snapshot, batch, &status);
                put(batch, key, MailHandoffRecord{
                    .messageId = handoffing.messageId,
                    .account = desc.account,
                    .kind = desc.kind,
                    .number = number,
                    .from = submit ? desc.from : PrStringView{},
                    .recipientCount = submit ? desc.recipientCount : 0,
                    .recipients = submit ? mailBytesView(recipients) : PrByteView{},
                    .bytes = desc.bytes,
                });
                recipients.reset();
                handoffing.account = desc.account;
                break;
            }
            case HandoffStep_Discard:
                if (found) {
                    prStorageBatchRemove(batch, mailBytesView(key));
                    handoffing.account = record.account;
                }
                break;
            case HandoffStep_Retry:
                if (!found || !record.held) {
                    status = PrStatus_NotFound;
                    break;
                }
                record.held = false;
                record.reason = PrStringView{};
                put(batch, key, record);
                handoffing.account = record.account;
                break;
            case HandoffStep_Acknowledged:
            case HandoffStep_Hold:
                if (!found || record.number != handoffing.number) {
                    status = PrStatus_NotFound;
                    break;
                }
                handoffing.account = record.account;
                if (handoffing.step == HandoffStep_Hold) {
                    record.held = true;
                    record.reason = handoffing.why;
                    put(batch, key, record);
                } else if (handoffing.copy && record.kind == PrMailHandoffKind_Submit) {
                    record.kind = PrMailHandoffKind_Sent;
                    record.number = nextNumber(snapshot, batch, &status);
                    record.from = PrStringView{};
                    record.recipientCount = 0;
                    record.recipients = PrByteView{};
                    put(batch, key, record);
                } else {
                    prStorageBatchRemove(batch, mailBytesView(key));
                }
                break;
            default:
                break;
        }
    }
    key.reset();
    return status;
}

// Applies `handoffing` in one commit of `durability`, and tells the store's watchers of the account that it changed.
PrStatus change(PrMailStore* store, Handoffing& handoffing, PrStorageDurability durability) {
    if (handoffing.messageId.size == 0 || handoffing.messageId.size > kMailMaxMessageId)
        return PrStatus_NotFound;
    PrStatus status = mailStoreUpdate(store, apply, &handoffing, durability);
    if (status == PrStatus_Ok && handoffing.account != 0)
        mailStoreChanged(store, handoffing.account);
    return status;
}

} // namespace

void mailHandoffsOf(const PrStorageSnapshot* PR_NULLABLE snapshot, PrMailAccountId account,
        RawArray<MailHandoffRecord>& out, PrStatus* PR_NULLABLE failed) {
    out.clear();
    MailBytes prefix{};
    mailKindKey(prefix, 0, kMailKeyHandoff);
    PrStorageCursor* cursor = mailCursor(snapshot, mailBytesView(prefix));
    PrByteView key{}, value{};
    // A cursor's views last only until its next step, so each record is read again from the snapshot, which holds it as
    // long as it lives.
    while (mailNext(cursor, &key, &value, failed) && mailStartsWith(key, mailBytesView(prefix))) {
        PrByteView held{};
        MailHandoffRecord record{};
        if (!mailRead(snapshot, key, &held, failed))
            continue;
        if (!mailDecodeHandoff(held, &record)) {
            if (failed != nullptr && *failed == PrStatus_Ok)
                *failed = PrStatus_InvalidData;
            continue;
        }
        if (account == 0 || record.account == account)
            out.push(record);
    }
    prStorageCursorDestroy(cursor);
    prefix.reset();
    sortItems(Span<MailHandoffRecord>(out.data, out.count),
        [](const MailHandoffRecord& a, const MailHandoffRecord& b) { return a.number < b.number; });
}

bool mailHandoffPut(PrMailStore* store, const PrMailHandoffDesc& desc) {
    PrStringView messageId = mailBareMessageId(mailHeaderField(desc.bytes, "Message-ID"));
    if (desc.kind == PrMailHandoffKind_Submit && desc.recipientCount == 0)
        return false;
    if (desc.account == 0 || desc.kind > PrMailHandoffKind_Sent)
        return false;
    Handoffing handoffing{.step = HandoffStep_Put, .messageId = messageId, .desc = &desc};
    return change(store, handoffing, PrStorageDurability_Durable) == PrStatus_Ok;
}

bool mailHandoffDiscard(PrMailStore* store, PrStringView messageId) {
    Handoffing handoffing{.step = HandoffStep_Discard, .messageId = mailBareMessageId(messageId)};
    return change(store, handoffing, PrStorageDurability_Durable) == PrStatus_Ok;
}

bool mailHandoffRetry(PrMailStore* store, PrStringView messageId) {
    Handoffing handoffing{.step = HandoffStep_Retry, .messageId = mailBareMessageId(messageId)};
    return change(store, handoffing, PrStorageDurability_Durable) == PrStatus_Ok;
}

PrStatus mailHandoffAcknowledged(PrMailStore* store, PrStringView messageId, uint64_t number, bool copy) {
    Handoffing handoffing{.step = HandoffStep_Acknowledged, .messageId = messageId, .number = number, .copy = copy};
    return change(store, handoffing, PrStorageDurability_Durable);
}

PrStatus mailHandoffHold(PrMailStore* store, PrStringView messageId, uint64_t number, PrStringView why) {
    Handoffing handoffing{.step = HandoffStep_Hold, .messageId = messageId, .number = number, .why = why};
    return change(store, handoffing, PrStorageDurability_Durable);
}

PrStatus mailAcknowledge(PrMailStore* store, MailAcknowledgements& pending, PrStringView messageId, uint64_t number,
        bool copy) {
    PrStatus status = mailHandoffAcknowledged(store, messageId, number, copy);
    // A handoff that the owner discarded or wrote again since is not there to record.
    if (status != PrStatus_Ok && status != PrStatus_NotFound)
        pending.entries.push({.messageId = prRawStringCopy(messageId), .number = number, .copy = copy});
    return status;
}

bool mailAcknowledgementsRecord(PrMailStore* store, MailAcknowledgements& pending) {
    while (pending.entries.count != 0) {
        MailAcknowledgements::Entry& entry = pending.entries.data[0];
        PrStatus status = mailHandoffAcknowledged(store, prRawStringView(&entry.messageId), entry.number, entry.copy);
        if (status != PrStatus_Ok && status != PrStatus_NotFound)
            return false;
        prRawStringReset(&entry.messageId);
        pending.entries.erase(0);
    }
    return true;
}

bool mailAcknowledgementsContain(const MailAcknowledgements& pending, PrStringView messageId, uint64_t number) {
    for (const MailAcknowledgements::Entry& entry : pending.entries) {
        if (entry.number == number && prRawStringView(&entry.messageId) == messageId)
            return true;
    }
    return false;
}

void mailAcknowledgementsReset(MailAcknowledgements& pending) {
    for (MailAcknowledgements::Entry& entry : pending.entries)
        prRawStringReset(&entry.messageId);
    pending.entries.reset();
}

} // namespace pr_impl
