#include "mail/src/mail_sync.h"

#include "pr/imap.h"
#include "pr/sort.h"
#include "pr/span.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "mail/src/mail_engine.h"
#include "mail/src/mail_events.h"
#include "mail/src/mail_store.h"

namespace pr_impl {

namespace {

// The most message summaries that one sync command requests, and the most messages whose UIDs and flags one check
// command requests. A cancelled sync stops between commands.
constexpr uint32_t kSummaryChunk = 100;

constexpr uint32_t kCheckChunk = 2000;

// The FETCH items of a message summary.
constexpr PrStringView kSummaryItems = "(UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE)";

// The FETCH items of a message summary from Gmail, with Gmail's message id, which is the same in every folder.
constexpr PrStringView kGmailSummaryItems = "(UID FLAGS INTERNALDATE RFC822.SIZE ENVELOPE X-GM-MSGID)";

// Returns the FETCH items that the engine requests for a message summary.
PrStringView summaryItems(const MailEngine* engine) {
    return engine->gmail ? kGmailSummaryItems : kSummaryItems;
}

// Requests the UIDs and flags of the next chunk of the open folder's messages, for a sync check. Returns false if none
// are left or the sync is cancelled.
bool checkNext(MailEngine* engine, MailOp* operation) {
    if (operation->checkedThrough >= engine->uids.count || operation->cancelled)
        return false;
    uint32_t first = operation->checkedThrough + 1;
    uint32_t last = engine->uids.count;
    if (last - operation->checkedThrough > kCheckChunk)
        last = operation->checkedThrough + kCheckChunk;
    PrTextBuffer set{};
    prTextBufferAppendU64(&set, first, 10);
    prTextBufferAppendChar(&set, ':');
    prTextBufferAppendU64(&set, last, 10);
    prImapClientBegin(engine->client, "FETCH");
    prImapClientAtom(engine->client, prTextBufferView(&set));
    prImapClientAtom(engine->client, "(UID FLAGS)");
    prTextBufferReset(&set);
    mailEngineSendSequence(engine, operation);
    operation->checkedThrough = last;
    return true;
}

// Requests the summaries of the next chunk of the open folder's messages by sequence number, newest first, for a sync's
// first fill. Returns false if none are left or the sync is cancelled.
bool fillNext(MailEngine* engine, MailOp* operation) {
    if (operation->filled <= 1 || operation->cancelled)
        return false;
    uint32_t last = operation->filled - 1;
    uint32_t first = last > kSummaryChunk ? last - kSummaryChunk + 1 : 1;
    PrTextBuffer set{};
    prTextBufferAppendU64(&set, first, 10);
    prTextBufferAppendChar(&set, ':');
    prTextBufferAppendU64(&set, last, 10);
    prImapClientBegin(engine->client, "FETCH");
    prImapClientAtom(engine->client, prTextBufferView(&set));
    prImapClientAtom(engine->client, summaryItems(engine));
    prTextBufferReset(&set);
    mailEngineSendSequence(engine, operation);
    operation->filled = first;
    return true;
}

// Requests the summaries of the next chunk of a sync's missing messages. Returns false if none are left.
bool fetchMissing(MailEngine* engine, MailOp* operation) {
    if (operation->nextMissing >= operation->missing.count || operation->cancelled)
        return false;
    PrTextBuffer set{};
    uint32_t end = operation->nextMissing + kSummaryChunk;
    if (end > operation->missing.count)
        end = operation->missing.count;
    for (uint32_t i = operation->nextMissing; i < end; ++i) {
        if (i != operation->nextMissing)
            prTextBufferAppendChar(&set, ',');
        prTextBufferAppendU64(&set, operation->missing.data[i], 10);
    }
    operation->chunkMissing = operation->nextMissing;
    operation->nextMissing = end;
    prImapClientBegin(engine->client, "UID FETCH");
    prImapClientAtom(engine->client, prTextBufferView(&set));
    prImapClientAtom(engine->client, summaryItems(engine));
    prTextBufferReset(&set);
    mailEngineSend(engine, MailPurpose_Operation, operation, true);
    return true;
}

// The most message bodies that one command downloads.
constexpr uint32_t kBodyChunk = 10;

// Sets `*any` to whether the store has any message of `folder`. Returns Ok, or the failure of reading the store.
PrStatus keepsAny(MailEngine* engine, PrStringView folder, bool* any) {
    PrStatus failed = PrStatus_Ok;
    PrStorageSnapshot* snapshot = mailStoreSnapshot(engine->desc.store, &failed);
    MailBytes prefix{};
    mailFolderKey(prefix, engine->desc.account, kMailKeyFlags, folder);
    PrStorageCursor* cursor = mailCursor(snapshot, mailBytesView(prefix));
    PrByteView key{}, value{};
    *any = mailNext(cursor, &key, &value, &failed) && key.size == prefix.count + 4 &&
        prMemEquals(key.data, prefix.data, prefix.count);
    prStorageCursorDestroy(cursor);
    prStorageSnapshotRelease(snapshot);
    prefix.reset();
    return failed;
}

// Sets `out` to the UIDs of the store's messages in `folder`, in ascending order. Returns Ok, or the failure of reading
// the store.
PrStatus keptUids(MailEngine* engine, PrStringView folder, RawArray<uint32_t>& out) {
    out.clear();
    PrStatus failed = PrStatus_Ok;
    PrStorageSnapshot* snapshot = mailStoreSnapshot(engine->desc.store, &failed);
    MailBytes prefix{};
    mailFolderKey(prefix, engine->desc.account, kMailKeyFlags, folder);
    PrStorageCursor* cursor = mailCursor(snapshot, mailBytesView(prefix));
    PrByteView key{}, value{};
    while (mailNext(cursor, &key, &value, &failed) && key.size == prefix.count + 4 &&
            prMemEquals(key.data, prefix.data, prefix.count))
        out.push(mailKeyUid(key));
    prStorageCursorDestroy(cursor);
    prStorageSnapshotRelease(snapshot);
    prefix.reset();
    return failed;
}

// Starts a sync of the open folder that reads only what changed since the store's last full sync: the flags changed
// since the stored modification sequence, and the folder's UIDs. A folder synced since it opened already maps its
// sequence numbers, which arrivals and expunges keep up to date, but the modification sequence that it reported as it
// opened is stale by then, so the flags are asked for whatever it said. Otherwise, if UIDNEXT is unchanged, no message
// arrived since that sync, so the server holds some of the messages that the store holds, has left, or has yet to move
// away. If it holds as many as those, it holds those, and the UIDs are taken from the store instead of the server.
// Returns false, and sends nothing, if the server or the store has no modification sequence for the folder.
bool syncChanged(MailEngine* engine, MailOp* operation) {
    if (!engine->condstore || !engine->keptFolder || engine->keptModseq == 0 || engine->highestModseq == 0)
        return false;
    operation->step = MailStep_Changed;
    mailOperationProgress(engine, operation, PrMailPhase_Checking, 0, engine->uids.count);
    PrImapClient* client = engine->client;
    if (engine->mapped || engine->highestModseq != engine->keptModseq) {
        PrTextBuffer changed{};
        prTextBufferAppend(&changed, "(CHANGEDSINCE ");
        prTextBufferAppendU64(&changed, engine->keptModseq, 10);
        prTextBufferAppendChar(&changed, ')');
        prImapClientBegin(client, "UID FETCH");
        prImapClientAtom(client, "1:*");
        prImapClientAtom(client, "(UID FLAGS)");
        prImapClientAtom(client, prTextBufferView(&changed));
        prTextBufferReset(&changed);
        mailEngineSend(engine, MailPurpose_Operation, operation, true);
    }
    if (engine->mapped)
        return true;
    if (engine->uidNext != 0 && engine->uidNext == engine->keptNext) {
        RawArray<uint32_t> kept{};
        PrStatus read = keptUids(engine, mailBytesText(operation->folder), kept);
        if (read != PrStatus_Ok) {
            kept.reset();
            mailOperationFailStoreRead(engine, operation, read);
            return true;
        }
        bool same = kept.count == engine->uids.count;
        if (same) {
            engine->uids.clear();
            engine->uids.append(kept.data, kept.count);
        }
        kept.reset();
        if (same)
            return true;
    }
    prImapClientBegin(client, "UID SEARCH");
    if (prImapClientHasCapability(client, "ESEARCH") || prImapClientHasCapability(client, "IMAP4rev2")) {
        prImapClientAtom(client, "RETURN");
        prImapClientAtom(client, "(ALL)");
    }
    prImapClientAtom(client, "ALL");
    mailEngineSendSearch(engine, operation);
    return true;
}

// Ends a sync's first step: removes the messages that the server no longer has, and lists the messages to add, newest
// first. Returns false if the store cannot be read, and fails the sync (mailOperationFailStoreRead).
bool compare(MailEngine* engine, MailOp* operation) {
    PrStringView folder = mailBytesText(operation->folder);
    RawArray<uint32_t> kept{};
    PrStatus read = keptUids(engine, folder, kept);
    if (read != PrStatus_Ok) {
        kept.reset();
        mailOperationFailStoreRead(engine, operation, read);
        return false;
    }
    // A message whose UID the sync did not learn, as an expunge between its chunks can leave, may be any kept message,
    // so none is removed then: the next sync settles them.
    RawArray<uint32_t> server{};
    bool whole = true;
    for (uint32_t uid : engine->uids) {
        if (uid != 0)
            server.push(uid);
        whole = whole && uid != 0;
    }
    // Both lists are in ascending order: the server's by sequence number, and the store's by key.
    uint32_t i = 0, j = 0;
    operation->missing.clear();
    RawArray<uint32_t> gone{};
    while (i < server.count || j < kept.count) {
        if (j == kept.count || (i < server.count && server.data[i] < kept.data[j])) {
            operation->missing.push(server.data[i++]);
        } else if (i == server.count || kept.data[j] < server.data[i]) {
            if (whole)
                gone.push(kept.data[j]);
            ++j;
        } else {
            ++i;
            ++j;
        }
    }
    mailEngineWrite(engine, [&](MailModel& model) {
        for (uint32_t uid : gone)
            mailModelRemove(model, folder, uid);
    });
    gone.reset();
    for (uint32_t a = 0, b = operation->missing.count; a + 1 < b; ++a, --b) {
        uint32_t swap = operation->missing.data[a];
        operation->missing.data[a] = operation->missing.data[b - 1];
        operation->missing.data[b - 1] = swap;
    }
    operation->nextMissing = 0;
    operation->received = 0;
    if (operation->missing.count != 0)
        mailOperationProgress(engine, operation, PrMailPhase_Fetching, 0, operation->missing.count);
    engine->mapped = whole;
    kept.reset();
    server.reset();
    return true;
}

// Ends a sync: writes the folder's state and counts, which the next sync of the open folder reads changes since.
void synced(MailEngine* engine, MailOp* operation) {
    PrStringView folder = mailBytesText(operation->folder);
    uint64_t modseq = engine->highestModseq;
    engine->keptFolder = true;
    engine->keptNext = engine->uidNext;
    engine->keptModseq = modseq;
    mailEngineWrite(engine, [&](MailModel& model) {
        MailFolderRecord record;
        if (mailModelFolder(model, folder, &record)) {
            record.uidValidity = engine->uidValidity;
            record.uidNext = engine->uidNext;
            record.highestModseq = modseq;
            mailModelPutFolder(model, folder, record);
        }
    });
    // A recount reads what the updates before it wrote, so it is an update of its own.
    mailEngineWrite(engine, [&](MailModel& model) { mailModelRecount(model, folder); });
    mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Messages}, folder);
    mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Folders});
    mailOperationFinish(engine, operation);
}

} // namespace

void mailFoldersList(MailEngine* engine, MailOp* operation) {
    // A listing that a dropped connection cut short reported names that this one must report again.
    operation->to.clear();
    operation->step = MailStep_List;
    PrImapClient* client = engine->client;
    prImapClientBegin(client, "LIST");
    prImapClientString(client, "");
    prImapClientString(client, "*");
    // Use only return options that the server announced; servers reject the command if it has others.
    bool specialUse = prImapClientHasCapability(client, "SPECIAL-USE");
    bool status = prImapClientHasCapability(client, "LIST-STATUS");
    if (specialUse || status) {
        prImapClientAtom(client, "RETURN");
        prImapClientListBegin(client);
        if (specialUse)
            prImapClientAtom(client, "SPECIAL-USE");
        if (status) {
            prImapClientAtom(client, "STATUS");
            prImapClientListBegin(client);
            prImapClientAtom(client, "MESSAGES");
            prImapClientAtom(client, "UNSEEN");
            prImapClientListEnd(client);
        }
        prImapClientListEnd(client);
    }
    mailEngineSend(engine, MailPurpose_Operation, operation, false);
}

bool mailFoldersListedAll(MailEngine* engine, MailOp* operation) {
    operation->step = MailStep_Count;
    // The folders that the listing did not name are gone from the server, and from the store.
    RawArray<PrStringView> names{};
    MailReader reader{.rest = mailBytesView(operation->to), .failed = false};
    while (reader.rest.size != 0 && !reader.failed) {
        mailReadU8(reader);
        names.push(mailReadString(reader));
    }
    mailNamesSort(names.data, names.count);
    mailEngineWrite(engine, [&](MailModel& model) {
        MailBytes prefix{};
        mailKindKey(prefix, model.account, kMailKeyFolder);
        PrStorageCursor* cursor = mailCursor(model.snapshot, mailBytesView(prefix));
        PrByteView key{}, value{};
        while (mailNext(cursor, &key, &value, &model.status) && mailStartsWith(key, mailBytesView(prefix))) {
            PrStringView name = prStringFromBytes(mailKeyRest(key));
            // The snapshot does not change as the model writes, so the cursor goes on past the removal.
            if (!mailNamesContain(names.data, names.count, name))
                mailModelRemoveFolder(model, name);
        }
        prStorageCursorDestroy(cursor);
        prefix.reset();
    });
    names.reset();
    reader = MailReader{.rest = mailBytesView(operation->to), .failed = false};
    bool statuses = !prImapClientHasCapability(engine->client, "LIST-STATUS");
    while (reader.rest.size != 0 && !reader.failed) {
        bool selectable = mailReadU8(reader) != 0;
        PrStringView name = mailReadString(reader);
        if (!statuses || !selectable || mailBytesText(engine->selected) == name)
            continue;
        prImapClientBegin(engine->client, "STATUS");
        prImapClientString(engine->client, name);
        prImapClientListBegin(engine->client);
        prImapClientAtom(engine->client, "MESSAGES");
        prImapClientAtom(engine->client, "UNSEEN");
        prImapClientListEnd(engine->client);
        mailEngineSend(engine, MailPurpose_Operation, operation, false);
    }
    return operation->inFlight != 0;
}

void mailOperationProgress(MailEngine* engine, const MailOp* operation, PrMailPhase phase, uint32_t done, uint32_t total) {
    PrMailEvent event{.kind = PrMailEventKind_Progress, .phase = phase, .done = done, .total = total};
    mailOperationQueueEvent(engine, operation, event, mailBytesText(operation->folder));
}

MailOp* PR_NULLABLE mailSyncRunning(MailEngine* engine) {
    for (MailOp* operation : engine->operations) {
        if (operation->kind == MailOpKind_Sync && operation->running &&
                mailBytesText(operation->folder) == mailBytesText(engine->selected))
            return operation;
    }
    return nullptr;
}

PrStatus mailBodiesListMissing(MailEngine* engine, MailOp* operation) {
    PrStatus failed = PrStatus_Ok;
    PrStorageSnapshot* snapshot = mailStoreSnapshot(engine->desc.store, &failed);
    if (snapshot == nullptr) {
        mailEngineStoreFailed(engine, failed, kMailStoreUnread);
        return failed;
    }
    PrMailView* view = mailStoreViewOf(engine->desc.store, snapshot);
    prStorageSnapshotRelease(snapshot);
    PrByteView uids = mailBytesView(operation->uids);
    operation->missing.clear();
    for (uint32_t i = 0; i < mailUidCount(uids); ++i) {
        PrByteView bytes{};
        uint32_t uid = mailUidAt(uids, i);
        if (!prMailViewBody(view, engine->desc.account, mailBytesText(operation->folder), uid, &bytes))
            operation->missing.push(uid);
    }
    prMailViewRelease(view);
    operation->nextMissing = 0;
    return PrStatus_Ok;
}

bool mailBodiesFetchNext(MailEngine* engine, MailOp* operation) {
    if (operation->nextMissing >= operation->missing.count || operation->cancelled)
        return false;
    uint32_t count = operation->missing.count - operation->nextMissing;
    count = count < kBodyChunk ? count : kBodyChunk;
    PrTextBuffer set{};
    for (uint32_t i = 0; i < count; ++i) {
        if (i != 0)
            prTextBufferAppendChar(&set, ',');
        prTextBufferAppendU64(&set, operation->missing.data[operation->nextMissing + i], 10);
    }
    operation->nextMissing += count;
    prImapClientBegin(engine->client, "UID FETCH");
    prImapClientAtom(engine->client, prTextBufferView(&set));
    prImapClientAtom(engine->client, "BODY.PEEK[]");
    prTextBufferReset(&set);
    mailEngineSend(engine, MailPurpose_Operation, operation, true);
    return true;
}

void mailSyncStep(MailEngine* engine, MailOp* operation) {
    if (operation->inFlight != 0)
        return;
    if (operation->cancelled || operation->failed) {
        mailOperationFinish(engine, operation, PrStatus_Io, mailBytesText(operation->failure));
        return;
    }
    bool chunksLeft = (operation->step == MailStep_Check && operation->checkedThrough < engine->uids.count) ||
        (operation->step == MailStep_Fill && operation->filled > 1) ||
        (operation->step == MailStep_Fetch && operation->nextMissing < operation->missing.count);
    if (chunksLeft && mailOperationOutranked(engine, operation)) {
        mailOperationRequeue(operation);
        return;
    }
    // A check and a first fill read by sequence numbers, so each waits while an expunge is in flight, and goes on once
    // it ends (mailEnginePump).
    if ((operation->step == MailStep_Check || operation->step == MailStep_Fill) && mailEngineMayExpunge(engine)) {
        operation->paused = true;
        return;
    }
    // A check and a first fill proceed one chunk at a time.
    if (operation->step == MailStep_Check && checkNext(engine, operation))
        return;
    if (operation->step == MailStep_Fill) {
        mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Messages}, mailBytesText(operation->folder));
        if (fillNext(engine, operation))
            return;
    }
    // A message expunged between chunks shifts the sequence numbers after it, which can skip a message, so a check
    // follows that reads them all again, once.
    if (operation->step == MailStep_Check || operation->step == MailStep_Fill) {
        bool whole = true;
        for (uint32_t uid : engine->uids)
            whole = whole && uid != 0;
        if (!whole && !operation->rechecked) {
            operation->rechecked = true;
            operation->step = MailStep_Check;
            operation->checkedThrough = 0;
            checkNext(engine, operation);
            return;
        }
    }
    // What the check, the changes or the fill read shows which messages the store does not have.
    if (operation->step != MailStep_Fetch) {
        if (!compare(engine, operation)) {
            mailOperationFinish(engine, operation, PrStatus_Io, mailBytesText(operation->failure));
            return;
        }
        operation->step = MailStep_Fetch;
    } else {
        mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Messages}, mailBytesText(operation->folder));
    }
    if (!fetchMissing(engine, operation))
        synced(engine, operation);
}

void mailSyncStart(MailEngine* engine, MailOp* operation) {
    operation->received = 0;
    if (syncChanged(engine, operation))
        return;
    if (engine->uids.count == 0) {
        operation->step = MailStep_Changed;
        operation->inFlight = 0;
        return;
    }
    // If the store has nothing for the folder, every message is new, so the sync fills from the newest message at once.
    bool any = engine->keptFolder;
    PrStatus read = any ? PrStatus_Ok : keepsAny(engine, mailBytesText(operation->folder), &any);
    if (read != PrStatus_Ok) {
        mailOperationFailStoreRead(engine, operation, read);
        return;
    }
    // Each reads by sequence numbers, so its first chunk waits while an expunge is in flight (mailSyncStep).
    if (!any) {
        operation->step = MailStep_Fill;
        operation->filled = engine->uids.count + 1;
        if (!mailEngineMayExpunge(engine))
            fillNext(engine, operation);
        mailOperationProgress(engine, operation, PrMailPhase_Fetching, 0, engine->uids.count);
        return;
    }
    // Otherwise, check each message's UID and flags, which also map each sequence number to its UID.
    operation->step = MailStep_Check;
    operation->checkedThrough = 0;
    if (!mailEngineMayExpunge(engine))
        checkNext(engine, operation);
    mailOperationProgress(engine, operation, PrMailPhase_Checking, 0, engine->uids.count);
}

bool mailArrivalsWait(const MailEngine* engine, const MailOp* operation) {
    return !engine->mapped && operation->arrivedFrom != 0 && mailEngineMayExpunge(engine);
}

void mailArrivalsStart(MailEngine* engine, MailOp* operation) {
    PrImapClient* client = engine->client;
    if (!engine->mapped) {
        // The folder was opened again since the messages arrived, and its UIDs are not known yet, so a sync reads what
        // is new instead of every message.
        if (operation->arrivedFrom == 0) {
            operation->kind = MailOpKind_Sync;
            mailSyncStart(engine, operation);
            return;
        }
        // The messages that arrived in this opening follow those that were there, so their sequence numbers name them
        // while a sync learns the folder's UIDs. Every one that arrived may have been expunged since.
        if (operation->arrivedFrom > engine->uids.count) {
            mailOperationFinish(engine, operation);
            return;
        }
        PrTextBuffer set{};
        prTextBufferAppendU64(&set, operation->arrivedFrom, 10);
        prTextBufferAppendChar(&set, ':');
        prTextBufferAppendU64(&set, engine->uids.count, 10);
        prImapClientBegin(client, "FETCH");
        prImapClientAtom(client, prTextBufferView(&set));
        prImapClientAtom(client, summaryItems(engine));
        prTextBufferReset(&set);
        mailEngineSendSequence(engine, operation);
        return;
    }
    uint32_t last = 0;
    for (uint32_t uid : engine->uids)
        last = uid > last ? uid : last;
    prImapClientBegin(client, "UID FETCH");
    PrTextBuffer set{};
    prTextBufferAppendU64(&set, uint64_t(last) + 1, 10);
    prTextBufferAppend(&set, ":*");
    prImapClientAtom(client, prTextBufferView(&set));
    prTextBufferReset(&set);
    prImapClientAtom(client, summaryItems(engine));
    mailEngineSend(engine, MailPurpose_Operation, operation, true);
}

// The UIDs are in ascending order, so they map the folder's sequence numbers in order.
void mailSyncSearched(MailEngine* engine, MailOp* operation, const PrImapSearch& search) {
    bool any = (search.results & PrImapSearchResult_All) != 0 && search.all.size != 0;
    if (!any || !mailEngineIsOpen(engine, mailBytesText(operation->folder)))
        return;
    // The folder holds as many messages as EXISTS said, so a set that names more, such as 1:4294967295, is cut there. A
    // set that names fewer was found before messages that EXISTS has reported since arrived: they follow, with UIDs not
    // yet known, so that their sequence numbers keep their places.
    uint32_t exists = engine->uids.count;
    engine->uids.clear();
    PrStringView rest = search.all;
    uint32_t first = 0, last = 0;
    while (prImapSetNext(&rest, &first, &last)) {
        for (uint64_t uid = first; uid <= last && engine->uids.count < exists; ++uid)
            engine->uids.push(uint32_t(uid));
    }
    sortItems(Span<uint32_t>(engine->uids.data, engine->uids.count), [](uint32_t a, uint32_t b) { return a < b; });
    while (engine->uids.count < exists)
        engine->uids.push(0);
}

} // namespace pr_impl
