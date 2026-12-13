#include "mail/src/mail_connection.h"

#include "pr/ascii.h"
#include "pr/imap.h"
#include "pr/imap_response.h"
#include "pr/mime_header.h"
#include "pr/sasl.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "mail/src/mail_edit.h"
#include "mail/src/mail_engine.h"
#include "mail/src/mail_events.h"
#include "mail/src/mail_handoff.h"
#include "mail/src/mail_store.h"
#include "mail/src/mail_sync.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// The connection

// Returns the role of `mailbox`: from its special-use attribute (RFC 6154), or, from a server that has no SPECIAL-USE,
// from the usual names that clients give these folders, matched against the last part of its name.
PrMailRole roleOf(const PrImapMailbox& mailbox, bool specialUse) {
    if (prAsciiEqualsFold(mailbox.name, "INBOX"))
        return PrMailRole_Inbox;
    struct Use {
        PrStringView attribute;     // or the name
        PrMailRole role;
    };
    constexpr Use kUses[] = {
        {"\\Drafts", PrMailRole_Drafts},
        {"\\Sent", PrMailRole_Sent},
        {"\\Archive", PrMailRole_Archive},
        {"\\All", PrMailRole_Archive},
        {"\\Junk", PrMailRole_Junk},
        {"\\Trash", PrMailRole_Trash},
    };
    for (uint32_t i = 0; i < mailbox.attributeCount; ++i) {
        for (const Use& use : kUses) {
            if (prAsciiEqualsFold(mailbox.attributes[i], use.attribute))
                return use.role;
        }
    }
    if (specialUse)
        return PrMailRole_Other;
    constexpr Use kNames[] = {
        {"Drafts", PrMailRole_Drafts},
        {"Draft", PrMailRole_Drafts},
        {"Sent", PrMailRole_Sent},
        {"Sent Items", PrMailRole_Sent},
        {"Sent Messages", PrMailRole_Sent},
        {"Sent Mail", PrMailRole_Sent},
        {"Archive", PrMailRole_Archive},
        {"Archives", PrMailRole_Archive},
        {"Junk", PrMailRole_Junk},
        {"Junk E-mail", PrMailRole_Junk},
        {"Junk Email", PrMailRole_Junk},
        {"Spam", PrMailRole_Junk},
        {"Trash", PrMailRole_Trash},
        {"Deleted Items", PrMailRole_Trash},
        {"Deleted Messages", PrMailRole_Trash},
    };
    PrStringView leaf = mailbox.name;
    if (mailbox.delimiter != 0) {
        size_t last = prStringFindLastByte(leaf, mailbox.delimiter);
        if (last < leaf.size)
            leaf = prStringFrom(leaf, last + 1);
    }
    for (const Use& name : kNames) {
        if (prAsciiEqualsFold(leaf, name.attribute))
            return name.role;
    }
    return PrMailRole_Other;
}

// Records a folder that LIST reported. Its counts come from the LIST's STATUS return option, or from a later STATUS.
void listed(MailEngine* engine, const PrImapMailbox& mailbox) {
    // A name longer than the store keeps names no folder of the account's.
    if (mailbox.name.size > kMailMaxFolderName)
        return;
    bool selectable = true;
    for (uint32_t i = 0; i < mailbox.attributeCount; ++i) {
        PrStringView attribute = mailbox.attributes[i];
        if (prAsciiEqualsFold(attribute, "\\Noselect") || prAsciiEqualsFold(attribute, "\\NonExistent"))
            selectable = false;
    }
    for (MailOp* operation : engine->operations) {
        if (operation->kind == MailOpKind_Folders && operation->running && operation->step == MailStep_List) {
            operation->to.push(selectable ? 1 : 0);
            mailAppendString(operation->to, mailbox.name);
            break;
        }
    }
    PrTextBuffer label{};
    if (!engine->utf8)
        prImapMailboxNameDecode(mailbox.name, &label);
    MailFolderRecord listed{
        .label = engine->utf8 ? mailbox.name : prTextBufferView(&label),
        .delimiter = mailbox.delimiter,
        .role = roleOf(mailbox, prImapClientHasCapability(engine->client, "SPECIAL-USE")),
        .selectable = selectable,
    };
    // What the listing says of the folder replaces what the store knew of it, and its counts and state stay.
    mailEngineWrite(engine, [&](MailModel& model) {
        MailFolderRecord record;
        if (mailModelFolder(model, mailbox.name, &record)) {
            record.label = listed.label;
            record.delimiter = listed.delimiter;
            record.role = listed.role;
            record.selectable = listed.selectable;
            mailModelPutFolder(model, mailbox.name, record);
        } else {
            mailModelPutFolder(model, mailbox.name, listed);
        }
    });
    prTextBufferReset(&label);
}

bool hasFlag(const PrImapFetch& fetch, PrStringView flag) {
    for (uint32_t i = 0; i < fetch.flagCount; ++i) {
        if (prAsciiEqualsFold(fetch.flags[i], flag))
            return true;
    }
    return false;
}

PrMailFlags flagsOf(const PrImapFetch& fetch) {
    PrMailFlags flags = 0;
    for (const MailFlagName& name : kMailFlagNames) {
        if (hasFlag(fetch, name.name))
            flags |= name.flag;
    }
    return flags;
}

// Resizes the open folder to `count` messages: any past `count` are gone, and any added have unknown UIDs.
void setUidCount(MailEngine* engine, uint32_t count) {
    if (count < engine->uids.count)
        engine->uids.resize(count);
    while (engine->uids.count < count)
        engine->uids.push(0);
}

// Records what a FETCH in the open folder reports: the UID at its sequence number, and the message's summary, flags or
// body.
void fetched(MailEngine* engine, const PrImapFetch& fetch) {
    if (fetch.sequence == 0)
        return;
    // A server reports a message with EXISTS before it fetches it (RFC 9051 section 7.5.1), so a FETCH past the
    // folder's count names no message.
    if (fetch.sequence > engine->uids.count)
        return;
    if ((fetch.items & PrImapFetchItem_Uid) != 0)
        engine->uids.data[fetch.sequence - 1] = fetch.uid;
    uint32_t uid = engine->uids.data[fetch.sequence - 1];
    if (uid == 0)
        return;
    PrStringView folder = mailBytesText(engine->selected);
    // A sync counts the responses to its current step: each checked UID or fetched summary. A summary that new mail's
    // fetch (MailOpKind_Arrivals) reads at the same time is not the sync's.
    bool arrival = false;
    for (const MailOp* operation : engine->operations) {
        arrival = arrival || (operation->kind == MailOpKind_Arrivals && operation->running &&
            operation->arrivedFrom != 0 && fetch.sequence >= operation->arrivedFrom);
    }
    if (MailOp* sync = arrival ? nullptr : mailSyncRunning(engine)) {
        bool envelope = (fetch.items & PrImapFetchItem_Envelope) != 0;
        bool asked = false;
        for (uint32_t i = sync->chunkMissing; i < sync->nextMissing && !asked; ++i)
            asked = sync->missing.data[i] == uid;
        if ((sync->step == MailStep_Check || sync->step == MailStep_Changed) && !envelope &&
                (fetch.items & PrImapFetchItem_Uid) != 0) {
            ++sync->received;
            mailOperationProgress(engine, sync, PrMailPhase_Checking, sync->received, engine->uids.count);
        } else if (sync->step == MailStep_Fetch && envelope && asked) {
            ++sync->received;
            mailOperationProgress(engine, sync, PrMailPhase_Fetching, sync->received, sync->missing.count);
        } else if (sync->step == MailStep_Fill && envelope) {
            ++sync->received;
            mailOperationProgress(engine, sync, PrMailPhase_Fetching, sync->received, engine->uids.count);
        }
    }
    if ((fetch.items & PrImapFetchItem_Envelope) != 0) {
        const PrImapEnvelope& envelope = fetch.envelope;
        MailSummaryRecord summary{.size = fetch.size, .subject = envelope.subject};
        if ((fetch.items & PrImapFetchItem_GmailMessageId) != 0)
            summary.message = fetch.gmailMessageId;
        if (envelope.fromCount != 0) {
            summary.fromName = envelope.from[0].name;
            summary.fromAddress = envelope.from[0].address;
        }
        if (!prMimeHeaderDate(envelope.date, &summary.date))
            summary.date = fetch.internalDate;
        // The envelope's address lists, formatted as header fields, so that a message can be shown before its body is
        // downloaded, and for the message list's columns.
        const PrMimeAddress* lists[] = {
            envelope.from, envelope.sender, envelope.replyTo, envelope.to, envelope.cc, envelope.bcc,
        };
        const uint32_t counts[] = {
            envelope.fromCount, envelope.senderCount, envelope.replyToCount, envelope.toCount, envelope.ccCount,
            envelope.bccCount,
        };
        PrTextBuffer fields[6] = {};
        for (uint32_t i = 0; i < 6; ++i)
            prMimeHeaderEncodeAddresses(lists[i], counts[i], 0, &fields[i]);
        summary.from = prTextBufferView(&fields[0]);
        summary.sender = prTextBufferView(&fields[1]);
        summary.replyTo = prTextBufferView(&fields[2]);
        summary.to = prTextBufferView(&fields[3]);
        summary.cc = prTextBufferView(&fields[4]);
        summary.bcc = prTextBufferView(&fields[5]);
        summary.messageId = envelope.messageId;
        summary.inReplyTo = envelope.inReplyTo;
        // A message is stored only under the UIDVALIDITY of the opening that reported it, which the folder's record
        // took as it opened. A folder whose record a listing removed while it was open, or made anew, as for a folder
        // of the same name that another client created in its place, holds none of the opened folder's.
        mailEngineWrite(engine, [&](MailModel& model) {
            MailFolderRecord record;
            if (mailModelFolder(model, folder, &record) && record.uidValidity == engine->uidValidity)
                mailModelPutMessage(model, folder, uid, summary, flagsOf(fetch));
        });
        for (PrTextBuffer& field : fields)
            prTextBufferReset(&field);
        mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Messages}, folder);
    } else if ((fetch.items & PrImapFetchItem_Flags) != 0) {
        mailEngineWrite(engine, [&](MailModel& model) { mailModelServerFlags(model, folder, uid, flagsOf(fetch)); });
        mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Messages}, folder);
    }
    for (uint32_t i = 0; i < fetch.sectionCount; ++i) {
        const PrImapSection& section = fetch.sections[i];
        if (!section.section.isEmpty() || section.bytes.isNull() || section.binary || section.origin != 0)
            continue;
        // A body is reported only once the store holds it.
        if (mailEngineWrite(engine, [&](MailModel& model) {
            mailModelPutBody(model, folder, uid, prStringBytes(section.bytes));
        }))
            mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Body, .uid = uid}, folder);
    }
}

// Starts work for new messages that arrived in the open folder, once the folder has been synced.
void arrived(MailEngine* engine, uint32_t exists) {
    uint32_t first = engine->uids.count + 1;
    if (exists <= engine->uids.count) {
        setUidCount(engine, exists);
        return;
    }
    setUidCount(engine, exists);
    if (!engine->open || engine->selecting)
        return;
    // The UIDNEXT that the folder reported as it opened is past no more than the messages before these, so a sync
    // cannot take it to mean that nothing arrived since the store's.
    engine->uidNext = 0;
    PrStringView folder = mailBytesText(engine->selected);
    // New mail is read at once, by its sequence numbers if the folder's UIDs are not all known yet, unless no sync of
    // the folder runs or waits to learn them: then a sync reads what is new.
    bool syncing = mailSyncRunning(engine) != nullptr ||
        mailEngineWaiting(engine, MailOpKind_Sync, folder, PrByteView{}) != nullptr;
    if (!engine->mapped && !syncing) {
        if (mailEngineWaiting(engine, MailOpKind_Sync, folder, PrByteView{}) == nullptr)
            mailEngineMakeOperation(engine, MailOpKind_Sync, MailRank_Background, folder, PrByteView{});
    } else if (MailOp* waiting = mailEngineWaiting(engine, MailOpKind_Arrivals, folder, PrByteView{})) {
        if (waiting->arrivedFrom != 0 && first < waiting->arrivedFrom)
            waiting->arrivedFrom = first;
    } else {
        MailOp* arrivals =
            mailEngineMakeOperation(engine, MailOpKind_Arrivals, MailRank_Interactive, folder, PrByteView{});
        arrivals->arrivedFrom = first;
    }
    mailEnginePump(engine);
}

void expunged(MailEngine* engine, uint32_t sequence) {
    if (sequence == 0 || sequence > engine->uids.count)
        return;
    // The messages that arrived after it move down one.
    for (MailOp* operation : engine->operations) {
        if (operation->kind == MailOpKind_Arrivals && !operation->running && operation->arrivedFrom > sequence)
            --operation->arrivedFrom;
    }
    uint32_t uid = engine->uids.data[sequence - 1];
    engine->uids.erase(sequence - 1);
    PrStringView folder = mailBytesText(engine->selected);
    // A message whose UID the engine has yet to learn went. A sync of the folder that runs or waits learns the UIDs
    // that are left; otherwise one is made to, which removes the message if the store holds it.
    if (uid == 0) {
        bool syncing = false;
        for (MailOp* operation : engine->operations)
            syncing = syncing || (operation->kind == MailOpKind_Sync && mailBytesText(operation->folder) == folder);
        if (!syncing) {
            mailEngineMakeOperation(engine, MailOpKind_Sync, MailRank_Background, folder, PrByteView{});
            mailEnginePump(engine);
        }
        return;
    }
    mailEngineWrite(engine, [&](MailModel& model) { mailModelRemove(model, folder, uid); });
    mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Messages}, folder);
}

// Ends the reports of the folder that a SELECT closed (MailEngine::closing).
void endClosing(MailEngine* engine) {
    engine->closing.clear();
    engine->closingUids.clear();
}

// Records a message that the closed folder reports gone before it closes. One whose UID the engine has yet to learn is
// found gone as the folder is synced again.
void closedExpunged(MailEngine* engine, uint32_t sequence) {
    if (sequence == 0 || sequence > engine->closingUids.count)
        return;
    uint32_t uid = engine->closingUids.data[sequence - 1];
    engine->closingUids.erase(sequence - 1);
    if (uid == 0)
        return;
    PrStringView folder = mailBytesText(engine->closing);
    mailEngineWrite(engine, [&](MailModel& model) { mailModelRemove(model, folder, uid); });
    mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Messages}, folder);
}

// Records the flags that the closed folder reports of a message before it closes, which is all that it reports unasked.
void closedFetched(MailEngine* engine, const PrImapFetch& fetch) {
    if (fetch.sequence == 0 || fetch.sequence > engine->closingUids.count)
        return;
    if ((fetch.items & PrImapFetchItem_Uid) != 0)
        engine->closingUids.data[fetch.sequence - 1] = fetch.uid;
    uint32_t uid = engine->closingUids.data[fetch.sequence - 1];
    if (uid == 0 || (fetch.items & PrImapFetchItem_Flags) == 0)
        return;
    PrStringView folder = mailBytesText(engine->closing);
    mailEngineWrite(engine, [&](MailModel& model) { mailModelServerFlags(model, folder, uid, flagsOf(fetch)); });
    mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Messages}, folder);
}

// Handles the response to the oldest UID SEARCH that has none yet, since each SEARCH has exactly one, in order.
void searched(MailEngine* engine, const PrImapSearch& search) {
    MailCommand* command = nullptr;
    for (MailCommand& c : engine->commands) {
        if (c.search) {
            command = &c;
            break;
        }
    }
    if (command == nullptr || command->operation == nullptr)
        return;
    command->search = false;
    MailOp* operation = command->operation;
    if (operation->kind == MailOpKind_Edit)
        mailEditSearched(operation, search);
    else
        mailSyncSearched(engine, operation, search);
}

void signIn(MailEngine* engine) {
    // A token signs in only with XOAUTH2, and a password with the strongest mechanism that the server offers, or with
    // LOGIN where it offers none that the engine knows and allows LOGIN.
    PrSaslMechanism mechanism = PrSaslMechanism_Count;
    if (engine->desc.signIn == PrMailSignIn_Token) {
        if (prImapClientHasCapability(engine->client, "AUTH=XOAUTH2"))
            mechanism = PrSaslMechanism_XOauth2;
    } else if (prImapClientHasCapability(engine->client, "AUTH=SCRAM-SHA-256")) {
        mechanism = PrSaslMechanism_ScramSha256;
    } else if (prImapClientHasCapability(engine->client, "AUTH=PLAIN")) {
        mechanism = PrSaslMechanism_Plain;
    }
    bool login = mechanism == PrSaslMechanism_Count && engine->desc.signIn == PrMailSignIn_Password &&
        !prImapClientHasCapability(engine->client, "LOGINDISABLED");
    if (mechanism == PrSaslMechanism_Count && !login) {
        prImapClientDestroy(engine->client);
        engine->client = nullptr;
        PrStringView why = "the server offers no way to sign in that the engine knows";
        if (engine->desc.signIn == PrMailSignIn_Token)
            why = "the server does not take OAuth tokens";
        mailEngineReportState(engine, PrMailState_Refused, why);
        return;
    }
    mailEngineReportState(engine, PrMailState_SigningIn);
    PrTextBuffer secret = {};
    engine->desc.secret(engine->desc.secretContext, &secret);
    if (login) {
        uint32_t number = prImapClientLogin(engine->client, mailBytesText(engine->username), prTextBufferView(&secret));
        prTextBufferReset(&secret);
        engine->commands.push(MailCommand{.number = number, .purpose = MailPurpose_Authenticate});
        return;
    }
    PrSaslClientDesc desc = {
        .mechanism = mechanism,
        .username = mailBytesText(engine->username),
        .password = prTextBufferView(&secret),
        .authorization = "",
        .nonce = "",
    };
    engine->sasl = prSaslClientCreate(&desc);
    prTextBufferReset(&secret);
    uint32_t number = prImapClientAuthenticate(engine->client, engine->sasl, mechanism);
    engine->commands.push(MailCommand{.number = number, .purpose = MailPurpose_Authenticate});
}

// After sign-in, enables the extensions that the engine uses, and lists the folders. A server that supports both
// versions behaves as IMAP4rev1 until the client enables IMAP4rev2 (RFC 9051 section 6.3.1). An IMAP4rev1-only server
// writes mailbox names in UTF-8 once the client enables UTF8=ACCEPT (RFC 6855). A CONDSTORE server reports folders'
// modification sequences once CONDSTORE is enabled (RFC 7162 section 3.1).
void ready(MailEngine* engine) {
    PrImapClient* client = engine->client;
    engine->watchRefused = false;
    engine->listRefused = false;
    engine->listed = false;
    engine->idleRefused = false;
    PrStringView extension = {};
    if (prImapClientHasCapability(client, "IMAP4rev2"))
        extension = "IMAP4rev2";
    else if (prImapClientHasCapability(client, "UTF8=ACCEPT"))
        extension = "UTF8=ACCEPT";
    // The server writes mailbox names in UTF-8 only once it says that it enabled UTF-8, which it does before it answers
    // any command after ENABLE. CONDSTORE needs no such answer: the engine's first use of it enables it as well (RFC
    // 7162 section 3.1).
    engine->utf8 = false;
    engine->condstore = prImapClientHasCapability(client, "CONDSTORE");
    // ENABLE is IMAP4rev2's own, and an extension of IMAP4rev1 (RFC 5161), which a server without it answers with BAD.
    // There, a SELECT with the CONDSTORE parameter enables CONDSTORE (RFC 7162 section 3.1), and UTF-8 stays off.
    bool enables = extension == "IMAP4rev2" || prImapClientHasCapability(client, "ENABLE");
    engine->selectsCondstore = engine->condstore && !enables;
    if (enables && (!extension.isEmpty() || engine->condstore)) {
        prImapClientBegin(client, "ENABLE");
        if (!extension.isEmpty())
            prImapClientAtom(client, extension);
        if (engine->condstore)
            prImapClientAtom(client, "CONDSTORE");
        mailEngineSend(engine, MailPurpose_Enable, nullptr, false);
    }
    engine->gmail = prImapClientHasCapability(client, "X-GM-EXT-1");
    mailEngineReportState(engine, PrMailState_Ready);
    // Each connection lists the folders first, once: a listing that a lost connection left waiting is the one.
    MailOp* listing = mailEngineWaiting(engine, MailOpKind_Folders, "", PrByteView{});
    if (listing == nullptr)
        mailEngineMakeOperation(engine, MailOpKind_Folders, MailRank_Interactive, "", PrByteView{});
    else if (listing->rank < MailRank_Interactive)
        listing->rank = MailRank_Interactive;
    mailEnginePump(engine);
}

// Fails the operations waiting for `folder`, which the server would not open for good, with `result`'s text. The
// handoff of an append is held, so that it is not appended again until the user asks. Returns true if it failed any,
// which reports why.
bool failFolder(MailEngine* engine, PrStringView folder, const PrImapStatusResponse& result) {
    PrStringView why = result.text;
    bool failed = false;
    for (uint32_t i = 0; i < engine->operations.count;) {
        MailOp* operation = engine->operations.data[i];
        bool waits = !operation->running && mailBytesText(operation->folder) == folder;
        if (waits && mailOperationNeedsFolder(operation)) {
            if (operation->kind == MailOpKind_Edit && operation->editKind == MailEditKind_Append)
                mailHandoffHold(engine->desc.store, mailBytesText(operation->messageId), operation->handoff, why);
            failed = true;
            mailOperationFinish(engine, operation, PrStatus_NotFound, why);
            continue;
        }
        ++i;
    }
    return failed;
}

void selected(MailEngine* engine, const PrImapStatusResponse& result) {
    engine->selecting = false;
    // The server reports nothing more of the folder that this closed.
    endClosing(engine);
    PrStringView folder = mailBytesText(engine->selected);
    if (result.status != PrImapStatus_Ok) {
        engine->open = false;
        MailBytes name{};
        mailBytesSet(name, mailBytesView(engine->selected));
        engine->selected.clear();
        bool watch = mailBytesText(name) == mailBytesText(engine->watch);
        engine->watchRefused = engine->watchRefused || watch;
        // The engine opens the folder that it watches for no operation, so no operation reports why it would not.
        if (!failFolder(engine, mailBytesText(name), result) && watch) {
            PrMailEvent event{
                .kind = PrMailEventKind_Finished,
                .status = PrStatus_NotFound,
                .work = PrMailWork_Arrivals,
            };
            mailEngineQueueEvent(engine, event, mailBytesText(name), result.text);
        }
        name.reset();
        return;
    }
    // If UIDVALIDITY changed, the store's UIDs no longer identify the same messages (RFC 9051 section 2.3.1.1).
    PrStatus failed = PrStatus_Ok;
    PrStorageSnapshot* snapshot = mailStoreSnapshot(engine->desc.store, &failed);
    MailBytes key{};
    mailFolderKey(key, engine->desc.account, kMailKeyFolder, folder);
    PrByteView record{};
    MailFolderRecord folderRecord;
    bool known = mailRead(snapshot, mailBytesView(key), &record, &failed) && mailDecodeFolder(record, &folderRecord);
    if (failed != PrStatus_Ok) {
        // A folder whose UIDVALIDITY the store may not know stays closed, so that nothing is stored under the wrong
        // one.
        key.reset();
        prStorageSnapshotRelease(snapshot);
        mailEngineStoreFailed(engine, failed, kMailStoreUnread);
        return;
    }
    engine->open = true;
    // An opening that reports no UIDVALIDITY, which IMAP requires of it, tells of no renumbering: the folder keeps the
    // one that the store knows, and its messages and the changes to them stay.
    if (engine->uidValidity == 0 && known)
        engine->uidValidity = folderRecord.uidValidity;
    // The folder's UIDVALIDITY is recorded before any of its messages is stored, so that every stored UID belongs to a
    // known UIDVALIDITY, and so does every change made to them. Messages that the store holds of a folder without a
    // record, or of another UIDVALIDITY, name no message that the server knows by their UIDs now. A folder that the
    // store held under another numbering shows none of its messages until the sync reads them.
    bool cleared = false;
    if (!known || folderRecord.uidValidity != engine->uidValidity) {
        bool clear = !known || folderRecord.uidValidity != 0;
        mailEngineWrite(engine, [&](MailModel& model) {
            if (clear)
                mailModelClearFolder(model, folder);
            mailModelSetValidity(model, folder, engine->uidValidity);
        });
        if (clear) {
            mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_Messages}, folder);
            cleared = known;
        }
    } else if (folderRecord.kept) {
        engine->keptFolder = true;
        engine->keptNext = folderRecord.uidNext;
        engine->keptModseq = folderRecord.highestModseq;
    }
    key.reset();
    prStorageSnapshotRelease(snapshot);
    // The watched folder, where the engine waits for the server to report changes, may have changed in any way while it
    // was closed, as while the engine worked in another folder or was offline, and the server reports none of it: a
    // sync brings the store up to date, reading no more than the server's state leaves in doubt (syncChanged). One that
    // the server numbered afresh is read again whole.
    if ((engine->keptFolder || cleared) && folder == mailBytesText(engine->watch)) {
        bool syncing = false;
        for (MailOp* operation : engine->operations)
            syncing = syncing || (operation->kind == MailOpKind_Sync && mailBytesText(operation->folder) == folder);
        if (!syncing)
            mailEngineMakeOperation(engine, MailOpKind_Sync, MailRank_Background, folder, PrByteView{});
    }
}

void completed(MailEngine* engine, uint32_t number, const PrImapStatusResponse& result) {
    uint32_t index = 0;
    while (index < engine->commands.count && engine->commands.data[index].number != number)
        ++index;
    if (index == engine->commands.count)
        return;
    MailCommand command = engine->commands.data[index];
    engine->commands.erase(index);
    if (command.folderBound)
        --engine->folderCommands;
    bool ok = result.status == PrImapStatus_Ok;
    // A connection that drops ends nothing that ran on it, which goes again on the next. A refusal that may pass later,
    // as a busy server's, drops it: no word on the account's secret, nor on what was asked.
    if (engine->link == MailLink_Dropping)
        return;
    if (!ok && mailRefusedForNow(result.code.name)) {
        mailEngineDrop(engine, result.text);
        return;
    }
    // A folder that the server says does not exist, as one that another client deleted, is gone from the store's list
    // once the folders are listed again.
    if (!ok && (result.code.name == "NONEXISTENT" || result.code.name == "TRYCREATE") &&
            mailEngineWaiting(engine, MailOpKind_Folders, "", PrByteView{}) == nullptr)
        mailEngineMakeOperation(engine, MailOpKind_Folders, MailRank_Background, "", PrByteView{});
    switch (command.purpose) {
        case MailPurpose_Greeted:
            signIn(engine);
            return;
        case MailPurpose_Authenticate:
            prSaslClientDestroy(engine->sasl);
            engine->sasl = nullptr;
            if (!ok) {
                prImapClientDestroy(engine->client);
                engine->client = nullptr;
                mailEngineReportState(engine, PrMailState_Refused, result.text);
                return;
            }
            // Capabilities can change after sign-in, so request them if the server did not include them in its OK
            // response.
            if (result.code.name == "CAPABILITY") {
                ready(engine);
            } else {
                prImapClientBegin(engine->client, "CAPABILITY");
                mailEngineSend(engine, MailPurpose_Capability, nullptr, false);
            }
            return;
        case MailPurpose_Capability:
            ready(engine);
            return;
        case MailPurpose_Enable:
            break;
        case MailPurpose_Select:
            selected(engine, result);
            break;
        case MailPurpose_Idle:
            engine->idling = false;
            // A server that refuses IDLE, as some do in some folders, would refuse it again at once. The owner's checks
            // (mailEngineCheck) report changes meanwhile.
            engine->idleRefused = engine->idleRefused || result.status != PrImapStatus_Ok;
            break;
        case MailPurpose_Check:
            engine->checking = false;
            break;
        case MailPurpose_Operation:
            mailOperationCompleted(engine, command.operation, result);
            break;
        default:
            break;
    }
    mailEnginePump(engine);
}

void responded(MailEngine* engine, const PrImapResponse& response) {
    switch (response.kind) {
        case PrImapResponseKind_Status: {
            const PrImapStatusResponse& status = response.status;
            if (!engine->greeted) {
                engine->greeted = true;
                if (status.status == PrImapStatus_Preauth) {
                    if (status.code.name == "CAPABILITY") {
                        ready(engine);
                    } else {
                        prImapClientBegin(engine->client, "CAPABILITY");
                        mailEngineSend(engine, MailPurpose_Capability, nullptr, false);
                    }
                } else if (status.status == PrImapStatus_Ok && status.code.name == "CAPABILITY") {
                    signIn(engine);
                } else if (status.status == PrImapStatus_Ok) {
                    prImapClientBegin(engine->client, "CAPABILITY");
                    mailEngineSend(engine, MailPurpose_Greeted, nullptr, false);
                }
                return;
            }
            if (status.code.name == "UIDVALIDITY")
                engine->uidValidity = uint32_t(status.code.number);
            else if (status.code.name == "UIDNEXT")
                engine->uidNext = uint32_t(status.code.number);
            else if (status.code.name == "HIGHESTMODSEQ")
                engine->highestModseq = status.code.number;
            else if (status.code.name == "NOMODSEQ")
                engine->highestModseq = 0;
            break;
        }
        case PrImapResponseKind_Enabled:
            for (uint32_t i = 0; i < response.atomCount; ++i) {
                PrStringView extension = response.atoms[i];
                if (prAsciiEqualsFold(extension, "IMAP4rev2") || prAsciiEqualsFold(extension, "UTF8=ACCEPT"))
                    engine->utf8 = true;
            }
            break;
        case PrImapResponseKind_List:
            listed(engine, response.mailbox);
            break;
        case PrImapResponseKind_MailboxStatus: {
            const PrImapMailboxStatus& status = response.mailboxStatus;
            if ((status.items & (PrImapStatusItem_Messages | PrImapStatusItem_Unseen)) == 0 ||
                    status.mailbox.size > kMailMaxFolderName)
                break;
            // A folder whose messages the store keeps counts them itself.
            mailEngineWrite(engine, [&](MailModel& model) {
                MailFolderRecord record;
                if (mailModelFolder(model, status.mailbox, &record) && !record.kept) {
                    record.messages = status.messages;
                    record.unseen = status.unseen;
                    mailModelPutFolder(model, status.mailbox, record);
                }
            });
            break;
        }
        case PrImapResponseKind_Exists:
            if (response.number > kMailMaxFolderMessages) {
                mailEngineDrop(engine, "the folder holds more messages than the store keeps");
                break;
            }
            arrived(engine, response.number);
            break;
        case PrImapResponseKind_Expunge:
            if (engine->closing.count != 0)
                closedExpunged(engine, response.number);
            else
                expunged(engine, response.number);
            break;
        case PrImapResponseKind_Fetch:
            if (engine->closing.count != 0)
                closedFetched(engine, response.fetch);
            else
                fetched(engine, response.fetch);
            break;
        case PrImapResponseKind_Search:
            searched(engine, response.search);
            break;
        default:
            break;
    }
}

void onEvent(void* PR_NULLABLE context, PrImapClient*, const PrImapEvent* event) {
    MailEngine* engine = static_cast<MailEngine*>(context);
    mailEngineAddReference(engine);
    engine->heard = engine->heard || event->kind == PrImapEventKind_Response ||
        event->kind == PrImapEventKind_Completed;
    if (event->kind == PrImapEventKind_Response)
        responded(engine, *event->response);
    else if (event->kind == PrImapEventKind_Completed)
        completed(engine, event->command, event->result);
    else if (event->error == PrNetError_TimedOut)
        mailEngineLost(engine, "the server stopped answering", true);
    else
        mailEngineLost(engine, "the connection to the server closed", true);
    mailEngineDropReference(engine);
}

} // namespace

void mailEngineSelect(MailEngine* engine, PrStringView folder) {
    // The server may report on the folder that this closes until the SELECT completes.
    endClosing(engine);
    if (engine->selected.count != 0) {
        mailBytesSet(engine->closing, mailBytesView(engine->selected));
        engine->closingUids.clear();
        engine->closingUids.append(engine->uids.data, engine->uids.count);
    }
    mailBytesSet(engine->selected, prStringBytes(folder));
    // Sequence numbers name the messages of one opening: those that arrived in an earlier one are known by none now.
    for (MailOp* operation : engine->operations) {
        if (operation->kind == MailOpKind_Arrivals && !operation->running)
            operation->arrivedFrom = 0;
    }
    engine->selecting = true;
    engine->open = false;
    engine->mapped = false;
    engine->uids.clear();
    engine->uidValidity = 0;
    engine->uidNext = 0;
    engine->highestModseq = 0;
    engine->keptFolder = false;
    prImapClientBegin(engine->client, "SELECT");
    prImapClientString(engine->client, folder);
    if (engine->selectsCondstore) {
        prImapClientListBegin(engine->client);
        prImapClientAtom(engine->client, "CONDSTORE");
        prImapClientListEnd(engine->client);
    }
    mailEngineSend(engine, MailPurpose_Select, nullptr, true);
}

void mailEngineLost(MailEngine* engine, PrStringView why, bool failed) {
    // A connection lost while a drop waits to run is the drop's, with the drop's reason.
    bool settled = engine->link == MailLink_Settled;
    MailBytes dropWhy{};
    if (engine->link == MailLink_Dropping) {
        mailBytesSet(dropWhy, mailBytesView(engine->dropWhy));
        engine->dropWhy.clear();
        if (dropWhy.count != 0)
            why = mailBytesText(dropWhy);
    }
    engine->link = MailLink_Working;
    // A connection that did its work, lost as when the server closes an idle one, is no failure, nor is the owner's
    // reconnecting.
    PrStatus status = failed && !settled ? PrStatus_Io : PrStatus_Ok;
    prImapClientDestroy(engine->client);
    engine->client = nullptr;
    prSaslClientDestroy(engine->sasl);
    engine->sasl = nullptr;
    engine->commands.clear();
    engine->selected.clear();
    endClosing(engine);
    engine->selecting = false;
    engine->open = false;
    engine->mapped = false;
    engine->uids.clear();
    engine->folderCommands = 0;
    engine->idling = false;
    engine->checkWanted = false;
    engine->checking = false;
    engine->heard = false;
    for (uint32_t i = 0; i < engine->operations.count;) {
        MailOp* operation = engine->operations.data[i];
        if (operation->cancelled || operation->kind == MailOpKind_Arrivals) {
            operation->cancelled = true;
            mailOperationFinish(engine, operation);
            continue;
        }
        // One that ran as the store failed fails with it (mailEngineStoreFailed): the owner connects again once it
        // chooses to.
        if (operation->running && engine->storeFailed != PrStatus_Ok) {
            mailOperationFinish(engine, operation);
            continue;
        }
        // The operation runs again from its start on the next connection, with nothing of this one's.
        operation->inFlight = 0;
        mailOperationRequeue(operation);
        ++i;
    }
    if (engine->damaged)
        mailEngineReportState(engine, PrMailState_Damaged, "part of the store is damaged");
    else if (engine->state != PrMailState_Refused)
        mailEngineReportState(engine, PrMailState_Offline, why, status);
    dropWhy.reset();
}

void mailEngineOpen(MailEngine* engine) {
    engine->startChecked = false;
    engine->storeFailed = PrStatus_Ok;
    engine->storeWhy.clear();
    mailEngineReportState(engine, PrMailState_Connecting);
    PrNetStream* stream = engine->desc.connect(engine->desc.connectContext);
    if (stream == nullptr) {
        mailEngineReportState(engine, PrMailState_Offline, "cannot connect to the server", PrStatus_Io);
        return;
    }
    engine->greeted = false;
    engine->link = MailLink_Working;
    PrImapClientDesc desc{.net = engine->desc.net, .stream = stream, .event = onEvent, .context = engine};
    engine->client = prImapClientCreate(&desc);
}

} // namespace pr_impl
