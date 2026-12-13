#include "mail/src/mail_edit.h"

#include "pr/sort.h"
#include "pr/span.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "mail/src/mail_events.h"
#include "mail/src/mail_handoff.h"
#include "mail/src/mail_store.h"

namespace pr_impl {

namespace {

// Adds `flags` to the command as a parenthesized list.
void sendFlagsList(PrImapClient* client, PrMailFlags flags) {
    prImapClientListBegin(client);
    for (const MailFlagName& name : kMailFlagNames) {
        if ((flags & name.flag) != 0)
            prImapClientAtom(client, name.name);
    }
    prImapClientListEnd(client);
}

// The most UIDs that one command lists.
constexpr uint32_t kSetChunk = 1000;

// Appends the `count` UIDs at `uids`, in ascending order, to `out` as an IMAP sequence set, writing each run of
// consecutive UIDs as a range, as in "3:5,9".
void appendSet(PrTextBuffer* out, const uint32_t* uids, uint32_t count) {
    for (uint32_t i = 0; i < count;) {
        uint32_t last = i;
        while (last + 1 < count && uids[last + 1] == uids[last] + 1)
            ++last;
        if (i != 0)
            prTextBufferAppendChar(out, ',');
        prTextBufferAppendU64(out, uids[i], 10);
        if (last != i) {
            prTextBufferAppendChar(out, ':');
            prTextBufferAppendU64(out, uids[last], 10);
        }
        i = last + 1;
    }
}

// Splits the UIDs in `uids` (mailUidAt) into ascending sets of up to kSetChunk UIDs, and calls `fn` with each.
template <typename Fn>
void eachSet(PrByteView uids, Fn&& fn) {
    RawArray<uint32_t> sorted{};
    for (uint32_t i = 0; i < mailUidCount(uids); ++i)
        sorted.push(mailUidAt(uids, i));
    sortItems(Span<uint32_t>(sorted.data, sorted.count), [](uint32_t a, uint32_t b) { return a < b; });
    PrTextBuffer set{};
    for (uint32_t first = 0; first < sorted.count; first += kSetChunk) {
        prTextBufferClear(&set);
        uint32_t count = sorted.count - first < kSetChunk ? sorted.count - first : kSetChunk;
        appendSet(&set, sorted.data + first, count);
        fn(prTextBufferView(&set));
    }
    prTextBufferReset(&set);
    sorted.reset();
}

// Sends UID STORE for the messages in `set`, which makes `change` with `flags` as a list, as in "UID STORE 7:9
// +FLAGS.SILENT (\\Seen)".
void sendStore(MailEngine* engine, MailOp* operation, PrStringView set, PrStringView change, PrMailFlags flags) {
    PrImapClient* client = engine->client;
    prImapClientBegin(client, "UID STORE");
    prImapClientAtom(client, set);
    prImapClientAtom(client, change);
    sendFlagsList(client, flags);
    mailEngineSend(engine, MailPurpose_Operation, operation, true);
}

// Removes the messages `uids` of `operation` from the open folder: marks them deleted, and expunges them alone (UID
// EXPUNGE, RFC 4315). The server reports them expunged, which the store records.
void removeUids(MailEngine* engine, MailOp* operation) {
    PrImapClient* client = engine->client;
    operation->step = MailStep_Remove;
    eachSet(mailBytesView(operation->uids), [&](PrStringView set) {
        sendStore(engine, operation, set, "+FLAGS.SILENT", PrMailFlag_Deleted);
        prImapClientBegin(client, "UID EXPUNGE");
        prImapClientAtom(client, set);
        mailEngineSend(engine, MailPurpose_Operation, operation, true);
    });
}

// Looks in the open folder for the copies of the message of `operation`, by Message-ID, those marked deleted among
// them.
void findCopies(MailEngine* engine, MailOp* operation) {
    PrImapClient* client = engine->client;
    prImapClientBegin(client, "UID SEARCH");
    prImapClientAtom(client, "HEADER");
    prImapClientString(client, "Message-ID");
    PrTextBuffer id = {};
    prTextBufferAppendChar(&id, '<');
    prTextBufferAppend(&id, mailBytesText(operation->messageId));
    prTextBufferAppendChar(&id, '>');
    prImapClientString(client, prTextBufferView(&id));
    prTextBufferReset(&id);
    operation->uids.clear();
    operation->step = MailStep_Look;
    mailEngineSendSearch(engine, operation);
}

// Sends the APPEND of the message of `operation` to its folder.
void sendAppend(MailEngine* engine, MailOp* operation) {
    PrImapClient* client = engine->client;
    prImapClientBegin(client, "APPEND");
    prImapClientString(client, mailBytesText(operation->folder));
    sendFlagsList(client, operation->add);
    prImapClientString(client, prStringFromBytes(mailBytesView(operation->bytes)));
    mailEngineSend(engine, MailPurpose_Operation, operation, false);
    operation->step = MailStep_Append;
}

// Ends an edit that sent no command, failing it with `why` unless it is empty.
void finishUnsent(MailEngine* engine, MailOp* operation, PrStringView why = {}) {
    mailOperationFinish(engine, operation, why.isEmpty() ? PrStatus_Ok : PrStatus_Io, why);
}

// The role of the folder that a handoff of `kind` goes to.
PrMailRole roleOf(PrMailHandoffKind kind) {
    return kind == PrMailHandoffKind_Draft ? PrMailRole_Drafts : PrMailRole_Sent;
}

// Returns Ok if the store still holds the handoff of `operation`, an append, as the write that the operation copied,
// and not held; NotFound if it does not; or the read's failure.
PrStatus handoffCurrent(MailEngine* engine, const MailOp* operation) {
    PrStatus failed = PrStatus_Ok;
    PrStorageSnapshot* snapshot = mailStoreSnapshot(engine->desc.store, &failed);
    MailBytes key{};
    mailHandoffKey(key, mailBytesText(operation->messageId));
    PrByteView value{};
    MailHandoffRecord record{};
    bool found = mailRead(snapshot, mailBytesView(key), &value, &failed);
    if (found && !mailDecodeHandoff(value, &record) && failed == PrStatus_Ok)
        failed = PrStatus_InvalidData;
    bool current = found && record.number == operation->handoff && !record.held;
    prStorageSnapshotRelease(snapshot);
    key.reset();
    if (failed != PrStatus_Ok)
        return failed;
    return current ? PrStatus_Ok : PrStatus_NotFound;
}

// Records that the server took the handoff `messageId`, as written by write `number`. One that the store cannot record
// is remembered, so that it is not appended again, and recorded at the next look at the handoffs.
void acknowledge(MailEngine* engine, PrStringView messageId, uint64_t number) {
    PrStatus status = mailAcknowledge(engine->desc.store, engine->appended, messageId, number, false);
    if (status != PrStatus_Ok && status != PrStatus_NotFound)
        mailEngineStoreFailed(engine, status, "the store could not record that a message was saved to the server");
}

} // namespace

bool mailEditWaits(const MailEngine* engine, const MailOp* operation) {
    if (operation->kind != MailOpKind_Edit)
        return false;
    for (const MailOp* other : engine->operations) {
        bool earlier = other->running || other->number < operation->number;
        if (other != operation && other->kind == MailOpKind_Edit && earlier)
            return true;
    }
    return false;
}

void mailEditStart(MailEngine* engine, MailOp* operation) {
    operation->step = MailStep_Send;
    PrImapClient* client = engine->client;
    PrByteView uids = mailBytesView(operation->uids);
    switch (operation->editKind) {
        case MailEditKind_Append: {
            // A handoff discarded or written again since the append was made is not appended: the engine makes another
            // for its newer write.
            PrStatus current = handoffCurrent(engine, operation);
            if (current == PrStatus_NotFound) {
                operation->cancelled = true;
                mailOperationFinish(engine, operation);
            } else if (current != PrStatus_Ok) {
                mailEngineStoreFailed(engine, current, kMailStoreUnread);
                mailOperationFinish(engine, operation, current, kMailStoreUnread);
            } else {
                findCopies(engine, operation);
            }
            return;
        }
        case MailEditKind_DiscardDraft:
            findCopies(engine, operation);
            return;
        case MailEditKind_SetFlags:
            // An edit of no messages, or of no flags, asks the server nothing, and is done at once.
            if (uids.size == 0 || (operation->add == 0 && operation->remove == 0)) {
                finishUnsent(engine, operation);
                return;
            }
            // Not SILENT: the server reports each message's flags, which the store records, as of any other FETCH.
            eachSet(uids, [&](PrStringView set) {
                if (operation->add != 0)
                    sendStore(engine, operation, set, "+FLAGS", operation->add);
                if (operation->remove != 0)
                    sendStore(engine, operation, set, "-FLAGS", operation->remove);
            });
            return;
        case MailEditKind_Move:
        default:
            break;
    }
    if (uids.size == 0) {
        finishUnsent(engine, operation);
        return;
    }
    // A server without UIDPLUS can expunge only every message marked deleted, others' among them, and one without MOVE
    // cannot move a message whole: a copy and a removal can each fail alone, which leaves the message in both folders
    // or in neither.
    PrStringView to = mailBytesText(operation->to);
    if (to.isEmpty()) {
        if (!prImapClientHasCapability(client, "UIDPLUS"))
            finishUnsent(engine, operation, "the server cannot delete messages alone");
        else
            removeUids(engine, operation);
        return;
    }
    if (!prImapClientHasCapability(client, "MOVE")) {
        finishUnsent(engine, operation, "the server cannot move messages");
        return;
    }
    // The server reports the messages expunged from the open folder, which the store records.
    eachSet(uids, [&](PrStringView set) {
        prImapClientBegin(client, "UID MOVE");
        prImapClientAtom(client, set);
        prImapClientString(client, to);
        mailEngineSend(engine, MailPurpose_Operation, operation, true);
    });
}

void mailEditCompleted(MailEngine* engine, MailOp* operation) {
    if (operation->editKind == MailEditKind_Append) {
        switch (operation->step) {
            case MailStep_Look:
                // The append goes whether or not the search found the earlier copies: those that it could not find
                // stay, as duplicates. It looked first, so that what it finds is earlier than what it appends.
                if (operation->failed)
                    operation->uids.clear();
                operation->failed = false;
                operation->failure.clear();
                sendAppend(engine, operation);
                return;
            case MailStep_Append:
                // The server refused the message for good: the handoff is held, for the user to retry or discard. A
                // refusal for now dropped the connection, and the append goes again on the next.
                if (operation->failed) {
                    mailHandoffHold(engine->desc.store, mailBytesText(operation->messageId), operation->handoff,
                        mailBytesText(operation->failure));
                    mailOperationFinish(engine, operation, PrStatus_Io, mailBytesText(operation->failure));
                    return;
                }
                // The message saved, its earlier copies go. Those that the server keeps, or that a server without
                // UIDPLUS cannot remove alone, stay, as duplicates. The handoff stays until then, so that an append
                // that a lost connection cuts runs again from its start, and removes the copy that it left too.
                if (operation->uids.count != 0 && prImapClientHasCapability(engine->client, "UIDPLUS")) {
                    removeUids(engine, operation);
                    return;
                }
                acknowledge(engine, mailBytesText(operation->messageId), operation->handoff);
                mailOperationFinish(engine, operation);
                return;
            default:
                acknowledge(engine, mailBytesText(operation->messageId), operation->handoff);
                mailOperationFinish(engine, operation);
                return;
        }
    }
    if (operation->editKind == MailEditKind_DiscardDraft && operation->step == MailStep_Look && !operation->failed &&
            operation->uids.count != 0) {
        if (prImapClientHasCapability(engine->client, "UIDPLUS")) {
            removeUids(engine, operation);
            return;
        }
        operation->failed = true;
        mailBytesSet(operation->failure, prStringBytes("the server cannot delete messages alone"));
    }
    PrStatus status = operation->failed ? PrStatus_Io : PrStatus_Ok;
    PrStringView why = status == PrStatus_Ok ? PrStringView{} : mailBytesText(operation->failure);
    if (operation->editKind == MailEditKind_Move && status == PrStatus_Ok && operation->to.count != 0)
        mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Messages}, mailBytesText(operation->to));
    mailOperationFinish(engine, operation, status, why);
}

void mailEditSearched(MailOp* operation, const PrImapSearch& search) {
    operation->uids.clear();
    if ((search.results & PrImapSearchResult_All) == 0)
        return;
    PrStringView rest = search.all;
    uint32_t first = 0, last = 0;
    // A damaged or hostile answer may name a range of any size: the copies of one draft are few, so the search keeps no
    // more than a command lists.
    while (prImapSetNext(&rest, &first, &last)) {
        for (uint64_t uid = first; uid <= last && mailUidCount(mailBytesView(operation->uids)) < kSetChunk; ++uid)
            mailAppendU32(operation->uids, uint32_t(uid));
    }
}

void mailEditTakeHandoffs(MailEngine* engine) {
    // The listing names the folders that the handoffs go to, and takes them once it is done.
    if (engine->state != PrMailState_Ready || !engine->listed || engine->link == MailLink_Dropping)
        return;
    mailAcknowledgementsRecord(engine->desc.store, engine->appended);
    PrStatus failed = PrStatus_Ok;
    PrStorageSnapshot* snapshot = mailStoreSnapshot(engine->desc.store, &failed);
    RawArray<MailHandoffRecord> handoffs{};
    mailHandoffsOf(snapshot, engine->desc.account, handoffs, &failed);
    if (failed != PrStatus_Ok) {
        handoffs.reset();
        prStorageSnapshotRelease(snapshot);
        mailEngineStoreFailed(engine, failed, kMailStoreUnread);
        return;
    }
    MailBytes folder{};
    for (const MailHandoffRecord& record : handoffs) {
        if (record.kind == PrMailHandoffKind_Submit || record.held)
            continue;
        bool taken = mailAcknowledgementsContain(engine->appended, record.messageId, record.number);
        // An append of an earlier write of the message that has not started gives way to this one.
        for (uint32_t i = 0; i < engine->operations.count && !taken;) {
            MailOp* operation = engine->operations.data[i];
            bool same = operation->kind == MailOpKind_Edit && operation->editKind == MailEditKind_Append &&
                mailBytesText(operation->messageId) == record.messageId;
            if (same && operation->handoff == record.number) {
                taken = true;
            } else if (same && !operation->running) {
                operation->cancelled = true;
                mailOperationFinish(engine, operation);
                continue;
            }
            ++i;
        }
        if (taken)
            continue;
        PrMailRole role = roleOf(record.kind);
        if (!mailRoleFolder(snapshot, engine->desc.account, role, folder, &failed)) {
            PrStringView why = "the account has no Sent folder";
            if (role == PrMailRole_Drafts)
                why = "the account has no Drafts folder";
            mailHandoffHold(engine->desc.store, record.messageId, record.number, why);
            MailOp* operation = mailEngineMakeOperation(engine, MailOpKind_Edit, MailRank_Edit, "", PrByteView{});
            operation->editKind = MailEditKind_Append;
            mailOperationFinish(engine, operation, PrStatus_NotFound, why);
            continue;
        }
        MailOp* operation =
            mailEngineMakeOperation(engine, MailOpKind_Edit, MailRank_Edit, mailBytesText(folder), PrByteView{});
        operation->editKind = MailEditKind_Append;
        operation->handoff = record.number;
        operation->add = role == PrMailRole_Drafts ? PrMailFlag_Draft | PrMailFlag_Seen : PrMailFlag_Seen;
        mailBytesSet(operation->messageId, prStringBytes(record.messageId));
        mailBytesSet(operation->bytes, record.bytes);
    }
    folder.reset();
    handoffs.reset();
    prStorageSnapshotRelease(snapshot);
}

} // namespace pr_impl
