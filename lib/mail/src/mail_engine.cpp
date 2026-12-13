#include "mail/src/mail_engine.h"

#include "pr/alloc.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/net.h"
#include "pr/string_ops.h"
#include "pr/thread.h"

#include "mail/src/mail_connection.h"
#include "mail/src/mail_edit.h"
#include "mail/src/mail_events.h"
#include "mail/src/mail_store.h"
#include "mail/src/mail_sync.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Requests

void makeEdit(MailEngine* engine, const MailRequest& request, const MailBytes& names);

void drain(void* PR_NULLABLE context) {
    MailEngine* engine = static_cast<MailEngine*>(context);
    prMutexLock(&engine->mutex);
    RawArray<MailRequest> requests = engine->requests;
    MailBytes names = engine->requestNames;
    engine->requests = RawArray<MailRequest>{};
    engine->requestNames = MailBytes{};
    engine->drainPosted = false;
    prMutexUnlock(&engine->mutex);
    if (!engine->destroyed) {
        bool connectNow = false;
        for (const MailRequest& request : requests) {
            PrStringView folder = prStringFromBytes(PrByteView{names.data + request.folderStart, request.folderSize});
            PrByteView uids{names.data + request.uidsStart, request.uidsSize};
            switch (request.kind) {
                case MailRequestKind_Connect:
                    connectNow = true;
                    break;
                case MailRequestKind_Reconnect:
                    if (mailEngineConnected(engine))
                        mailEngineLost(engine, "connecting again", false);
                    connectNow = true;
                    break;
                case MailRequestKind_Drop:
                    // Not reconnecting at once, which a failure that keeps coming would turn into a loop. A connection
                    // lost before the request ran was the drop's already (mailEngineLost), which ended it.
                    if (engine->link == MailLink_Dropping) {
                        mailEngineLost(engine, "", true);
                    } else if (engine->damaged && engine->state == PrMailState_Offline) {
                        mailEngineReportState(engine, PrMailState_Damaged, "part of the store is damaged");
                    }
                    break;
                case MailRequestKind_Check:
                    // If the previous check's own probe, its NOOP or the DONE that ends an IDLE, is still unanswered,
                    // and the server has sent nothing since the check began or sent the NOOP, the connection is dead. A
                    // check that waits for other commands in flight judges nothing: the client's own wait for them
                    // finds a server gone, and starts again with each byte that comes, as a long response arrives.
                    if (engine->state == PrMailState_Ready && !engine->heard &&
                            (engine->checking || (engine->checkWanted && engine->idling))) {
                        mailEngineLost(engine, "the server stopped answering", true);
                    } else if (engine->state == PrMailState_Ready) {
                        engine->checkWanted = engine->checkWanted || !engine->checking;
                        engine->heard = false;
                        // The server may have refused the watched folder for a while, as when it was busy: the engine
                        // opens it again, so that what arrives there is seen. So too it lists the folders again if it
                        // could not, which leaves the store without the folders that the server added since.
                        engine->watchRefused = false;
                        if (engine->listRefused && mailEngineWaiting(engine, MailOpKind_Folders, "", PrByteView{}) == nullptr) {
                            mailEngineMakeOperation(engine, MailOpKind_Folders, MailRank_Background, "", PrByteView{});
                        }
                        engine->listRefused = false;
                        // Another process may have written handoffs, which no local change announces.
                        mailEditTakeHandoffs(engine);
                    } else if (engine->state == PrMailState_Connecting || engine->state == PrMailState_SigningIn) {
                        // A connection that has not greeted or answered the sign-in since the previous check, as one
                        // half open after the computer slept, is dead too.
                        if (engine->startChecked && !engine->heard) {
                            mailEngineLost(engine, "the server stopped answering", true);
                        } else {
                            engine->startChecked = true;
                            engine->heard = false;
                        }
                    }
                    break;
                case MailRequestKind_Edit:
                    makeEdit(engine, request, names);
                    break;
                case MailRequestKind_Handoffs:
                    mailEditTakeHandoffs(engine);
                    break;
                case MailRequestKind_Cancel:
                    for (uint32_t i = 0; i < engine->operations.count; ++i) {
                        MailOp* operation = engine->operations.data[i];
                        if (!operation->ids.removeFirst(request.id))
                            continue;
                        if (operation->ids.count != 0 || !operation->requested)
                            break;
                        operation->cancelled = true;
                        if (!operation->running)
                            mailOperationFinish(engine, operation);
                        break;
                    }
                    break;
                default: {
                    MailOpKind kind = MailOpKind_Body;
                    if (request.kind == MailRequestKind_Folders)
                        kind = MailOpKind_Folders;
                    else if (request.kind == MailRequestKind_Sync)
                        kind = MailOpKind_Sync;
                    // A multi-message body fetch is never merged with another.
                    MailOp* operation = nullptr;
                    if (kind != MailOpKind_Body || mailUidCount(uids) == 1)
                        operation = mailEngineWaiting(engine, kind, folder, uids);
                    if (operation == nullptr) {
                        operation = mailEngineMakeOperation(engine, kind, request.rank, folder, uids);
                        operation->requested = true;
                    }
                    if (request.rank > operation->rank)
                        operation->rank = request.rank;
                    operation->ids.push(request.id);
                    // A folder whose name is too long for the store to keep is none that the engine reads.
                    if (!mailFolderNameFits(folder) && !operation->running)
                        mailOperationFinish(engine, operation, PrStatus_NotFound, "the folder's name is too long");
                    break;
                }
            }
        }
        // The owner's Connect or Reconnect request connects an engine that is offline, refused or damaged.
        if (connectNow && (engine->state == PrMailState_Offline || engine->state == PrMailState_Refused ||
                engine->state == PrMailState_Damaged)) {
            engine->damaged = false;
            mailEngineOpen(engine);
        }
        mailEnginePump(engine);
    }
    requests.reset();
    names.reset();
    mailEngineDropReference(engine);
}

uint64_t newId(MailEngine* engine) {
    return engine->nextOperation.fetchAdd(1);
}

// Queues `request`, with its texts, for the network's loop, which drains the requests in order.
void queue(MailEngine* engine, MailRequest request, PrStringView folder, const uint32_t* PR_NULLABLE uids,
        uint32_t count, PrStringView text) {
    prMutexLock(&engine->mutex);
    MailBytes& names = engine->requestNames;
    request.folderStart = names.count;
    request.folderSize = uint32_t(folder.size);
    mailAppend(names, prStringBytes(folder));
    request.uidsStart = names.count;
    if (uids != nullptr)
        mailAppendUids(names, uids, count);
    request.uidsSize = names.count - request.uidsStart;
    request.textStart = names.count;
    request.textSize = uint32_t(text.size);
    mailAppend(names, prStringBytes(text));
    engine->requests.push(request);
    bool post = !engine->drainPosted;
    engine->drainPosted = true;
    if (post)
        mailEngineAddReference(engine);
    prMutexUnlock(&engine->mutex);
    if (post)
        prNetPost(engine->desc.net, drain, engine);
}

// Makes the operation of the edit `request`, whose texts are in `names`. Each edit is its own operation, which goes
// after the edits asked before it (mailEditWaits).
void makeEdit(MailEngine* engine, const MailRequest& request, const MailBytes& names) {
    PrStringView folder = prStringFromBytes(PrByteView{names.data + request.folderStart, request.folderSize});
    PrByteView uids{names.data + request.uidsStart, request.uidsSize};
    PrByteView text{names.data + request.textStart, request.textSize};
    MailOp* operation = mailEngineMakeOperation(engine, MailOpKind_Edit, MailRank_Edit, folder, uids);
    operation->requested = true;
    operation->ids.push(request.id);
    operation->editKind = request.editKind;
    operation->uidValidity = request.uidValidity;
    operation->add = request.add;
    operation->remove = request.remove;
    if (request.editKind != MailEditKind_DiscardDraft) {
        mailBytesSet(operation->to, text);
        if (!mailFolderNameFits(mailBytesText(operation->folder)))
            mailOperationFinish(engine, operation, PrStatus_NotFound, "the folder's name is too long");
        return;
    }
    // A draft's copies are in the Drafts folder that the store's listing names.
    mailBytesSet(operation->messageId, prStringBytes(mailBareMessageId(prStringFromBytes(text))));
    PrStatus failed = PrStatus_Ok;
    PrStorageSnapshot* snapshot = mailStoreSnapshot(engine->desc.store, &failed);
    bool found = mailRoleFolder(snapshot, engine->desc.account, PrMailRole_Drafts, operation->folder, &failed);
    prStorageSnapshotRelease(snapshot);
    if (failed != PrStatus_Ok)
        mailOperationFinish(engine, operation, failed, kMailStoreUnread);
    else if (!found)
        mailOperationFinish(engine, operation, PrStatus_NotFound, "the account has no Drafts folder");
}

void freeOperation(MailOp* operation) {
    operation->ids.reset();
    operation->folder.reset();
    operation->uids.reset();
    operation->messageId.reset();
    operation->to.reset();
    operation->bytes.reset();
    operation->missing.reset();
    operation->failure.reset();
    prMemoryFree(operation);
}

// Returns the work that `operation` does, as its events report it.
PrMailWork workOf(const MailOp* operation) {
    switch (operation->kind) {
        case MailOpKind_Folders:
            return PrMailWork_ListFolders;
        case MailOpKind_Sync:
            return PrMailWork_Sync;
        case MailOpKind_Body:
            return PrMailWork_FetchBodies;
        case MailOpKind_Arrivals:
            return PrMailWork_Arrivals;
        case MailOpKind_Edit:
            switch (operation->editKind) {
                case MailEditKind_SetFlags:
                    return PrMailWork_SetFlags;
                case MailEditKind_Move:
                    return PrMailWork_Move;
                case MailEditKind_Append:
                    return PrMailWork_Append;
                default:
                    return PrMailWork_DiscardDraft;
            }
    }
    return PrMailWork_Sync;
}

// The store's handoffs changed: the engine looks for appends to make. Called on any thread.
void handoffsChanged(void* PR_NULLABLE context, PrMailAccountId account) {
    MailEngine* engine = static_cast<MailEngine*>(context);
    if (account == engine->desc.account)
        mailEngineRequest(engine, MailRequestKind_Handoffs, MailRank_Interactive, "", nullptr, 0, 0);
}

// The rank of work asked for at `priority`, which is below an edit's: one out of range would outrank the owner's edits.
MailRank rankOf(PrMailPriority priority) {
    PR_ASSERT(priority <= PrMailPriority_Interactive);
    return priority == PrMailPriority_Interactive ? MailRank_Interactive : MailRank_Background;
}

} // namespace

MailEngine* mailEngineCreate(const MailEngineDesc& desc) {
    MailEngine* engine = allocZeroed<MailEngine>();
    engine->references.storeRelaxed(1);
    engine->nextOperation.storeRelaxed(1);
    engine->desc = desc;
    mailBytesSet(engine->username, prStringBytes(desc.username));
    engine->desc.username = PrStringView{};
    mailBytesSet(engine->watch, prStringBytes(desc.watch.isEmpty() ? PrStringView("INBOX") : desc.watch));
    engine->desc.watch = PrStringView{};
    prMutexInit(&engine->mutex);
    mailStoreWatch(desc.store, handoffsChanged, engine);
    return engine;
}

void mailEngineDestroy(MailEngine* PR_NULLABLE engine) {
    if (engine == nullptr)
        return;
    mailStoreUnwatch(engine->desc.store, engine);
    engine->destroyed = true;
    prImapClientDestroy(engine->client);
    engine->client = nullptr;
    prSaslClientDestroy(engine->sasl);
    engine->sasl = nullptr;
    mailEngineDropReference(engine);
}

void mailEngineConnect(MailEngine* engine) {
    mailEngineRequest(engine, MailRequestKind_Connect, MailRank_Interactive, "", nullptr, 0, 0);
}

void mailEngineReconnect(MailEngine* engine) {
    mailEngineRequest(engine, MailRequestKind_Reconnect, MailRank_Interactive, "", nullptr, 0, 0);
}

void mailEngineCheck(MailEngine* engine) {
    mailEngineRequest(engine, MailRequestKind_Check, MailRank_Interactive, "", nullptr, 0, 0);
}

PrMailOperation mailEngineListFolders(MailEngine* engine, PrMailPriority priority) {
    return mailEngineRequest(engine, MailRequestKind_Folders, rankOf(priority), "", nullptr, 0, 0);
}

PrMailOperation mailEngineSync(MailEngine* engine, PrStringView folder, PrMailPriority priority) {
    return mailEngineRequest(engine, MailRequestKind_Sync, rankOf(priority), folder, nullptr, 0, 0);
}

PrMailOperation mailEngineFetchBodies(MailEngine* engine, PrStringView folder, const uint32_t* uids, uint32_t count,
        PrMailPriority priority) {
    return mailEngineRequest(engine, MailRequestKind_Body, rankOf(priority), folder, uids, count, 0);
}

PrMailOperation mailEngineSetFlags(MailEngine* engine, PrStringView folder, uint32_t uidValidity,
        const uint32_t* uids, uint32_t count, PrMailFlags add, PrMailFlags remove) {
    MailEdit edit{
        .kind = MailEditKind_SetFlags,
        .folder = folder,
        .uidValidity = uidValidity,
        .uids = uids,
        .count = count,
        .add = add,
        .remove = remove,
    };
    return mailEngineRequestEdit(engine, edit);
}

PrMailOperation mailEngineMove(MailEngine* engine, PrStringView folder, uint32_t uidValidity, const uint32_t* uids,
        uint32_t count, PrStringView to) {
    MailEdit edit{
        .kind = MailEditKind_Move,
        .folder = folder,
        .uidValidity = uidValidity,
        .uids = uids,
        .count = count,
        .to = to,
    };
    return mailEngineRequestEdit(engine, edit);
}

PrMailOperation mailEngineDiscardDraft(MailEngine* engine, PrStringView messageId) {
    MailEdit edit{.kind = MailEditKind_DiscardDraft, .messageId = messageId};
    return mailEngineRequestEdit(engine, edit);
}

void mailEngineCancel(MailEngine* engine, PrMailOperation operation) {
    if (operation != 0)
        mailEngineRequest(engine, MailRequestKind_Cancel, MailRank_Interactive, "", nullptr, 0, operation);
}

void mailEngineAddReference(MailEngine* engine) {
    engine->references.fetchAddRelaxed(1);
}

void mailEngineDropReference(MailEngine* engine) {
    if (engine->references.fetchSub(1) != 1)
        return;
    for (MailOp* operation : engine->operations)
        freeOperation(operation);
    engine->operations.reset();
    mailAcknowledgementsReset(engine->appended);
    engine->username.reset();
    engine->watch.reset();
    engine->requests.reset();
    engine->requestNames.reset();
    engine->commands.reset();
    engine->selected.reset();
    engine->uids.reset();
    engine->closing.reset();
    engine->closingUids.reset();
    engine->storeWhy.reset();
    engine->dropWhy.reset();
    engine->events.reset();
    engine->eventTexts.reset();
    prMutexReset(&engine->mutex);
    prMemoryFree(engine);
}

bool mailRefusedForNow(PrStringView code) {
    return code == "UNAVAILABLE" || code == "INUSE" || code == "OVERQUOTA";
}

bool mailEngineConnected(const MailEngine* engine) {
    return engine->state == PrMailState_Connecting || engine->state == PrMailState_SigningIn ||
        engine->state == PrMailState_Ready;
}

void mailEngineDrop(MailEngine* engine, PrStringView why) {
    // Only a connection is dropped: one that ends meanwhile, as mailEngineLost ends it, decides for itself.
    if (engine->link == MailLink_Dropping || !mailEngineConnected(engine) || engine->client == nullptr)
        return;
    engine->link = MailLink_Dropping;
    mailBytesSet(engine->dropWhy, prStringBytes(why));
    mailEngineRequest(engine, MailRequestKind_Drop, MailRank_Interactive, "", nullptr, 0, 0);
}

bool mailOperationNeedsFolder(const MailOp* operation) {
    return operation->kind != MailOpKind_Folders;
}

bool mailEngineIsOpen(const MailEngine* engine, PrStringView folder) {
    return engine->open && !engine->selecting && mailBytesText(engine->selected) == folder;
}

void mailOperationRequeue(MailOp* operation) {
    PR_ASSERT(operation->inFlight == 0);
    operation->running = false;
    operation->failed = false;
    operation->paused = false;
    operation->failure.clear();
    operation->step = MailStep_None;
    operation->missing.clear();
    operation->chunkMissing = 0;
    operation->nextMissing = 0;
    operation->received = 0;
    operation->checkedThrough = 0;
    operation->filled = 0;
    operation->checked = false;
    operation->rechecked = false;
    // An append or a discard finds the message's copies again: the search fills its UIDs.
    if (operation->kind == MailOpKind_Edit &&
            (operation->editKind == MailEditKind_Append || operation->editKind == MailEditKind_DiscardDraft))
        operation->uids.clear();
}

bool mailOperationOutranked(const MailEngine* engine, const MailOp* operation) {
    for (const MailOp* other : engine->operations) {
        if (other != operation && !other->running && !other->cancelled && other->rank > operation->rank &&
                mailOperationNeedsFolder(other) && !mailEngineIsOpen(engine, mailBytesText(other->folder)) &&
                !mailEditWaits(engine, other))
            return true;
    }
    return false;
}

MailOp* mailEngineMakeOperation(MailEngine* engine, MailOpKind kind, MailRank rank, PrStringView folder, PrByteView uids) {
    MailOp* operation = allocZeroed<MailOp>();
    operation->number = newId(engine);
    operation->kind = kind;
    operation->rank = rank;
    mailBytesSet(operation->uids, uids);
    operation->uid = mailUidCount(uids) == 1 ? mailUidAt(uids, 0) : 0;
    mailBytesSet(operation->folder, prStringBytes(folder));
    engine->operations.push(operation);
    return operation;
}

MailOp* PR_NULLABLE mailEngineWaiting(MailEngine* engine, MailOpKind kind, PrStringView folder, PrByteView uids) {
    for (MailOp* operation : engine->operations) {
        PrByteView held = mailBytesView(operation->uids);
        if (operation->kind == kind && !operation->running && !operation->cancelled &&
                mailBytesText(operation->folder) == folder &&
                held.size == uids.size && (uids.size == 0 || prMemEquals(held.data, uids.data, uids.size)))
            return operation;
    }
    return nullptr;
}

void mailOperationQueueEvent(MailEngine* engine, const MailOp* operation, PrMailEvent event, PrStringView folder,
        PrStringView text) {
    if (operation->ids.count == 0) {
        event.operation = operation->number;
        mailEngineQueueEvent(engine, event, folder, text);
        return;
    }
    for (uint64_t id : operation->ids) {
        event.operation = id;
        mailEngineQueueEvent(engine, event, folder, text);
    }
}

void mailOperationFinish(MailEngine* engine, MailOp* operation, PrStatus status, PrStringView text) {
    for (uint32_t i = 0; i < engine->operations.count; ++i) {
        if (engine->operations.data[i] == operation) {
            engine->operations.erase(i);
            break;
        }
    }
    if (status == PrStatus_Ok && engine->storeFailed != PrStatus_Ok) {
        status = engine->storeFailed;
        text = mailBytesText(engine->storeWhy);
    }
    if (!operation->cancelled) {
        PrMailEvent event{
            .kind = PrMailEventKind_Finished,
            .status = status,
            .uid = operation->uid,
            .work = workOf(operation),
        };
        mailOperationQueueEvent(engine, operation, event, mailBytesText(operation->folder), text);
    }
    freeOperation(operation);
}

uint32_t mailEngineSend(MailEngine* engine, MailPurpose purpose, MailOp* PR_NULLABLE operation, bool folderBound) {
    uint32_t number = prImapClientSend(engine->client);
    engine->commands.push(MailCommand{
        .number = number,
        .purpose = purpose,
        .operation = operation,
        .folderBound = folderBound,
    });
    if (operation != nullptr)
        ++operation->inFlight;
    if (folderBound)
        ++engine->folderCommands;
    return number;
}

void mailEngineSendSearch(MailEngine* engine, MailOp* operation) {
    mailEngineSend(engine, MailPurpose_Operation, operation, true);
    engine->commands.data[engine->commands.count - 1].search = true;
}

void mailEngineSendSequence(MailEngine* engine, MailOp* operation) {
    mailEngineSend(engine, MailPurpose_Operation, operation, true);
    engine->commands.data[engine->commands.count - 1].sequence = true;
}

bool mailEngineMayExpunge(const MailEngine* engine) {
    for (const MailCommand& command : engine->commands) {
        if (!command.sequence)
            return true;
    }
    return false;
}

void mailOperationStart(MailEngine* engine, MailOp* operation) {
    operation->running = true;
    switch (operation->kind) {
        case MailOpKind_Folders:
            mailFoldersList(engine, operation);
            break;
        case MailOpKind_Sync:
            mailSyncStart(engine, operation);
            break;
        case MailOpKind_Body:
            mailBodiesFetchNext(engine, operation);
            break;
        case MailOpKind_Arrivals:
            mailArrivalsStart(engine, operation);
            break;
        case MailOpKind_Edit:
            mailEditStart(engine, operation);
            break;
        default:
            break;
    }
}

void mailOperationCompleted(MailEngine* engine, MailOp* operation, const PrImapStatusResponse& result) {
    --operation->inFlight;
    // A listing's STATUS answers for one folder, which keeps the counts that it had if the server refuses them, as for
    // a folder removed since the listing: the listing itself holds.
    bool counted = operation->kind == MailOpKind_Folders && operation->step == MailStep_Count;
    if (result.status != PrImapStatus_Ok && !operation->failed && !counted) {
        operation->failed = true;
        mailBytesSet(operation->failure, prStringBytes(result.text));
    }
    if (operation->kind == MailOpKind_Sync) {
        mailSyncStep(engine, operation);
        return;
    }
    if (operation->inFlight != 0)
        return;
    PrStatus status = operation->failed ? PrStatus_Io : PrStatus_Ok;
    PrStringView why = mailBytesText(operation->failure);
    switch (operation->kind) {
        case MailOpKind_Folders:
            if (operation->step == MailStep_List && !operation->failed && mailFoldersListedAll(engine, operation))
                return;
            engine->listRefused = status != PrStatus_Ok;
            engine->listed = engine->listed || status == PrStatus_Ok;
            mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Folders});
            mailOperationFinish(engine, operation, status, why);
            // The listing named the folders that the handoffs go to.
            mailEditTakeHandoffs(engine);
            break;
        case MailOpKind_Body:
            // A fetch of many bodies reports progress as each chunk arrives.
            if (operation->missing.count > 1) {
                mailOperationProgress(engine, operation, PrMailPhase_Downloading, operation->nextMissing,
                    operation->missing.count);
            }
            if (!operation->failed && operation->nextMissing < operation->missing.count &&
                    mailOperationOutranked(engine, operation)) {
                mailOperationRequeue(operation);
                break;
            }
            if (operation->failed || !mailBodiesFetchNext(engine, operation))
                mailOperationFinish(engine, operation, status, why);
            break;
        case MailOpKind_Arrivals:
            mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Messages},
                mailBytesText(operation->folder));
            mailOperationFinish(engine, operation, status, why);
            break;
        case MailOpKind_Edit:
            mailEditCompleted(engine, operation);
            break;
        default:
            mailOperationFinish(engine, operation, status, why);
            break;
    }
}

bool mailEngineHasWork(const MailEngine* engine) {
    return engine->operations.count != 0;
}

void mailEnginePump(MailEngine* engine) {
    if (engine->destroyed || engine->link == MailLink_Dropping)
        return;
    if (engine->state != PrMailState_Ready)
        return;
    bool waitingWork = false;
    for (const MailOp* operation : engine->operations)
        waitingWork = waitingWork || !operation->running;
    if (engine->idling) {
        if (waitingWork || engine->checkWanted)
            prImapClientIdleDone(engine->client);
        return;
    }
    if (engine->checkWanted && engine->commands.count == 0) {
        engine->checkWanted = false;
        engine->checking = true;
        engine->heard = false;
        prImapClientBegin(engine->client, "NOOP");
        mailEngineSend(engine, MailPurpose_Check, nullptr, false);
        return;
    }
    // A sync that paused for an expunge goes on once none can come. Until then, nothing else starts, so that the
    // commands of other operations do not keep it waiting.
    bool expunging = mailEngineMayExpunge(engine);
    for (uint32_t i = 0; i < engine->operations.count && !expunging;) {
        MailOp* operation = engine->operations.data[i];
        if (!operation->paused) {
            ++i;
            continue;
        }
        operation->paused = false;
        mailSyncStep(engine, operation);
        if (engine->destroyed || engine->state != PrMailState_Ready || engine->link == MailLink_Dropping)
            return;
        expunging = mailEngineMayExpunge(engine);
        if (i < engine->operations.count && engine->operations.data[i] == operation)
            ++i;
    }
    for (const MailOp* operation : engine->operations) {
        if (operation->paused)
            return;
    }
    const MailOp* elsewhere = nullptr;
    for (int32_t rank = MailRank_Edit; rank >= MailRank_Background; --rank) {
        for (uint32_t i = 0; i < engine->operations.count;) {
            MailOp* operation = engine->operations.data[i];
            if (operation->running || operation->rank != rank) {
                ++i;
                continue;
            }
            // Bodies that the store already has, such as one stored for the same message in another folder, are not
            // downloaded again, and their folder is not opened for them.
            if (operation->kind == MailOpKind_Body && !operation->checked) {
                operation->checked = true;
                // The check reads the store, which may fail and drop the connection (mailEngineStoreFailed): nothing
                // more starts on it.
                PrStatus read = mailBodiesListMissing(engine, operation);
                bool done = read != PrStatus_Ok || operation->missing.count == 0;
                if (done) {
                    operation->running = true;
                    if (read != PrStatus_Ok)
                        mailOperationFinish(engine, operation, read, kMailStoreUnread);
                    else
                        mailOperationFinish(engine, operation);
                }
                if (engine->link == MailLink_Dropping)
                    return;
                if (done)
                    continue;
            }
            if (mailEditWaits(engine, operation) ||
                    (operation->kind == MailOpKind_Arrivals && mailArrivalsWait(engine, operation))) {
                ++i;
                continue;
            }
            if (!mailOperationNeedsFolder(operation)) {
                mailOperationStart(engine, operation);
            } else if (elsewhere == nullptr && mailEngineIsOpen(engine, mailBytesText(operation->folder))) {
                // An edit asked of messages before the server renumbered the folder's messages names other messages now
                // (RFC 9051 section 2.3.1.1), so it fails, and sends nothing. A draft's save or discard names none.
                bool numbered = operation->kind == MailOpKind_Edit && (operation->editKind == MailEditKind_SetFlags ||
                    operation->editKind == MailEditKind_Move);
                if (numbered && operation->uidValidity != engine->uidValidity) {
                    mailOperationFinish(engine, operation, PrStatus_NotFound,
                        "the server renumbered the folder's messages");
                } else {
                    // Starting may finish an edit and free it, as one that sends no command does. No other kind
                    // finishes as it starts, though one may become a sync, as arrivals do: a sync with nothing to read
                    // finishes in its next step, at once.
                    bool edit = operation->kind == MailOpKind_Edit;
                    mailOperationStart(engine, operation);
                    if (!edit && operation->kind == MailOpKind_Sync && operation->inFlight == 0)
                        mailSyncStep(engine, operation);
                }
            } else if (elsewhere == nullptr) {
                elsewhere = operation;
            }
            if (engine->destroyed || engine->state != PrMailState_Ready || engine->link == MailLink_Dropping)
                return;
            // If the operation finished, it was removed, and the next operation is now at index `i`.
            if (i < engine->operations.count && engine->operations.data[i] == operation)
                ++i;
        }
    }
    // Another folder opens once the open folder's commands are done, and, while a folder is open, once no command is
    // out: the server may report on the open folder during any of them, as of messages that arrive during an APPEND,
    // and a report that came after the SELECT would be taken for the new folder's.
    if (elsewhere != nullptr) {
        bool quiet = engine->folderCommands == 0 && (engine->selected.count == 0 || engine->commands.count == 0);
        if (!engine->selecting && quiet)
            mailEngineSelect(engine, mailBytesText(elsewhere->folder));
        return;
    }
    if (engine->commands.count != 0 || engine->operations.count != 0 || engine->selecting)
        return;
    // With nothing left to do, the engine waits in the folder that it watches, where the server reports new mail.
    if (!engine->watchRefused && !mailEngineIsOpen(engine, mailBytesText(engine->watch))) {
        mailEngineSelect(engine, mailBytesText(engine->watch));
        return;
    }
    // A connection that did all its work is sound: its loss is no failure. Succeeding at some of the work proves
    // nothing, as a server that drops each connection at the same response lets each succeed at the same part.
    if (engine->link == MailLink_Working)
        engine->link = MailLink_Settled;
    if (engine->open && !engine->idleRefused && prImapClientHasCapability(engine->client, "IDLE")) {
        engine->idling = true;
        engine->commands.push(MailCommand{.number = prImapClientIdle(engine->client), .purpose = MailPurpose_Idle});
    }
}

uint64_t mailEngineRequest(MailEngine* engine, MailRequestKind kind, MailRank rank, PrStringView folder,
        const uint32_t* PR_NULLABLE uids, uint32_t count, uint64_t id) {
    bool control = kind == MailRequestKind_Connect || kind == MailRequestKind_Reconnect || kind == MailRequestKind_Drop ||
        kind == MailRequestKind_Check;
    if (id == 0 && !control)
        id = newId(engine);
    queue(engine, MailRequest{.kind = kind, .rank = rank, .id = id}, folder, uids, count, {});
    return id;
}

uint64_t mailEngineRequestEdit(MailEngine* engine, const MailEdit& edit) {
    MailRequest request{
        .kind = MailRequestKind_Edit,
        .rank = MailRank_Edit,
        .id = newId(engine),
        .editKind = edit.kind,
        .uidValidity = edit.uidValidity,
        .add = edit.add,
        .remove = edit.remove,
    };
    bool draft = edit.kind == MailEditKind_DiscardDraft;
    queue(engine, request, edit.folder, edit.uids, edit.count, draft ? edit.messageId : edit.to);
    return request.id;
}

} // namespace pr_impl
