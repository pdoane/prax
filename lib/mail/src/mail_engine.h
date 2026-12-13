// Mail engines, which synchronize an account of a mail store (pr/mail_store.h) with its IMAP server (pr/imap.h) over
// one connection, for the account's session (pr/mail_session.h), which holds the account and paces the engine's
// connections.
//
// An engine runs operations: listing the folders, synchronizing a folder's messages with the server, downloading the
// bytes of messages, the owner's edits, and appends of the account's Draft and Sent handoffs, which it reads from the
// store. It keeps its operations in the order they were requested, and starts them by rank: edits and appends first,
// one at a time in the order made, then interactive work, then background work. An operation that needs a folder other
// than the open one waits until the open folder's commands are done, and then the engine opens the operation's folder.
// While it waits, no lower-ranked operation starts in the open folder, and one that proceeds in chunks, such as a long
// sync or download, stops after the chunk in flight and runs again later (mailOperationOutranked), so the switch
// happens soon.
//
// A refusal that may pass later is a failure of the connection, as a lost connection is: the engine goes Offline with
// the server's word, and whatever ran on the connection goes again in its order on the next one, which the owner makes
// once a delay has passed.
//
// The engine pipelines its commands. A connection has one folder selected at a time. The server reports changes to the
// selected folder without being asked, which the engine writes to the store as they arrive, each response in an update
// of its own, and reports the matching events from a task of its own (mailEngineQueueEvent). When it has nothing left
// to do, the engine opens the folder that it watches and waits there for reports, with IDLE (RFC 2177) if the server
// supports it.
//
// An engine runs on the network's loop, and its events arrive there. Calls that request work may be made from any
// thread.

#pragma once

#include "pr/atomic.h"
#include "pr/imap.h"
#include "pr/imap_response.h"
#include "pr/mail_session.h"
#include "pr/raw_array.h"
#include "pr/sasl.h"
#include "pr/storage.h"
#include "pr/text_buffer.h"
#include "pr/thread.h"

#include "mail/src/mail_handoff.h"
#include "mail/src/mail_record.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct MailEngine;

// Appends the secret that a connection signs in with to `out`: the password, or the current access token, which may
// differ each time. Called on the network's loop when the connection signs in.
typedef void (*MailSecretFn)(void* PR_NULLABLE context, PrTextBuffer* out);

// Returns a new connected and secured stream to the IMAP server, or null if a connection cannot be made.
typedef PrNetStream* PR_NULLABLE (*MailConnectFn)(void* PR_NULLABLE context);

// What an engine connects to, signs in with and reports to. The engine copies the strings.
struct MailEngineDesc {
    PrNet* net;
    PrMailStore* store;             // which must outlive the engine
    PrMailAccountId account;        // the account in the store that the engine synchronizes, which its owner holds
    MailConnectFn connect;
    void* PR_NULLABLE connectContext;
    PrStringView username;
    PrMailSignIn signIn;
    MailSecretFn secret;
    void* PR_NULLABLE secretContext;
    PrMailEventFn event;
    void* PR_NULLABLE eventContext;
    PrStringView watch;             // the folder that the engine waits in; empty for INBOX
};

// Creates an engine. It connects only when its owner asks (mailEngineConnect, mailEngineReconnect), at first and after
// each loss: its owner paces its connections. Each loss reports Offline, with a status of Ok if the loss was no
// failure, as of a connection that had done all of its work, or one that the owner had reconnect, and Io otherwise.
// Called on the network's loop.
MailEngine* mailEngineCreate(const MailEngineDesc& desc);

// Closes the engine's connection and frees it. Its operations end without events. Called on the network's loop, also
// during one of the engine's events.
void mailEngineDestroy(MailEngine* PR_NULLABLE engine);

// Connects if the engine is Offline, Refused or Damaged, as at first, after the owner's delay, or once the owner has
// repaired its store.
void mailEngineConnect(MailEngine* engine);

// Drops the connection and connects again at once, also after a refused sign-in. Called when a connection that looks
// open may be dead, for example after the computer wakes from sleep, or once a new secret may succeed. Operations that
// were running on the old connection run again on the new one.
void mailEngineReconnect(MailEngine* engine);

// Checks the connection, which the owner does every few minutes: the engine ends its IDLE, sends NOOP once no commands
// are in flight, and idles again, because a server may end an IDLE after 30 minutes (RFC 2177). If the previous check
// is still waiting, and the server has sent nothing since, the connection is dead, and the engine drops it. It lists
// the folders again if the last listing failed, opens again a watched folder that the server would not open, and looks
// for handoffs that another process wrote. An Offline engine stays so: its owner paces reconnecting.
void mailEngineCheck(MailEngine* engine);

// The owner's requests: as prMailSessionListFolders, Sync, FetchBodies, SetFlags, Move, DiscardDraft and Cancel.
PrMailOperation mailEngineListFolders(MailEngine* engine, PrMailPriority priority);
PrMailOperation mailEngineSync(MailEngine* engine, PrStringView folder, PrMailPriority priority);
PrMailOperation mailEngineFetchBodies(MailEngine* engine, PrStringView folder, const uint32_t* uids, uint32_t count,
    PrMailPriority priority);
PrMailOperation mailEngineSetFlags(MailEngine* engine, PrStringView folder, uint32_t uidValidity,
    const uint32_t* uids, uint32_t count, PrMailFlags add, PrMailFlags remove);
PrMailOperation mailEngineMove(MailEngine* engine, PrStringView folder, uint32_t uidValidity, const uint32_t* uids,
    uint32_t count, PrStringView to);
PrMailOperation mailEngineDiscardDraft(MailEngine* engine, PrStringView messageId);
void mailEngineCancel(MailEngine* engine, PrMailOperation operation);

// MailOp kinds.
enum {
    MailOpKind_Folders,                 // list the folders and their counts
    MailOpKind_Sync,                    // bring a folder's messages up to date
    MailOpKind_Body,                    // download messages' bytes into the store
    MailOpKind_Arrivals,                // add messages that arrived in the open folder, during its sync or after
    MailOpKind_Edit,                    // what the owner asked of the server, or a handoff to append (`editKind`)
};
typedef uint8_t MailOpKind;

// The kinds of edit.
enum {
    MailEditKind_SetFlags,              // set and clear flags of messages
    MailEditKind_Move,                  // move messages to `to`, or delete them if it is empty
    MailEditKind_Append,                // append the handoff `messageId`, as written by write `handoff`, to `folder`,
                                        // then delete the message's earlier copies there
    MailEditKind_DiscardDraft,          // delete the copies of the draft `messageId` from `folder`
};
typedef uint8_t MailEditKind;

// MailOp ranks, from lowest priority to highest.
enum {
    MailRank_Background,
    MailRank_Interactive,
    MailRank_Edit,
};
typedef uint8_t MailRank;

// How far an operation has got. Each kind has steps of its own, and every operation begins at MailStep_None, as it does
// again when the engine requeues it.
enum {
    MailStep_None,
    MailStep_List,                      // a listing: its LIST, which reports the folders
    MailStep_Count,                     // a listing: the STATUS of each folder that LIST did not count
    MailStep_Check,                     // a sync: the UID and flags of each message, a chunk at a time
    MailStep_Changed,                   // a sync: only what changed since the store's last full sync
    MailStep_Fill,                      // a sync: the summaries of a folder new to the store, newest first
    MailStep_Fetch,                     // a sync: the summaries of the messages that the store does not have
    MailStep_Send,                      // an edit: its commands
    MailStep_Look,                      // an append or a discard: the search for the message's copies
    MailStep_Append,                    // an append: its APPEND
    MailStep_Remove,                    // an append or a discard: removing the copies that it found
};
typedef uint8_t MailStep;

// An operation: the numbers of the requests that it answers, what it works on, and its progress. An append carries a
// copy of its message.
struct MailOp {
    uint64_t number;                // its own number, which its events use if no request is waiting for it
    RawArray<uint64_t> ids;         // the requests that it answers, to each of which its events are reported
    MailOpKind kind;
    MailRank rank;
    MailBytes folder;
    uint32_t uid;                   // the message in `uids` if there is exactly one, or zero
    MailBytes uids;                 // the messages that an edit or a body fetch is for (mailUidAt), or the copies of a
                                    // message that an append or a discard found
    MailEditKind editKind;
    uint32_t uidValidity;           // an edit: the UIDVALIDITY that its UIDs belong to
    bool paused;                    // a sync that waits for the commands that may expunge to end (mailEngineMayExpunge)
    MailBytes messageId;            // the bare Message-ID of the message whose copies an append or a discard removes
    uint64_t handoff;               // an append: the number of the handoff's write that it appends
    PrMailFlags add;                // flags to set, or an appended message's flags
    PrMailFlags remove;
    MailBytes to;
    MailBytes bytes;
    bool running;
    bool checked;                   // a body fetch has checked which bodies the store has
    bool cancelled;
    bool requested;                 // made for a request, and so cancelled once no request waits for it; the engine's
                                    // own operations, which requests may join, run however their requests end
    bool failed;
    uint32_t inFlight;              // commands sent and not yet completed
    MailStep step;
    RawArray<uint32_t> missing;     // a sync's UIDs to add, newest first, or a body fetch's UIDs to download
    uint32_t chunkMissing;          // the first of `missing` that the chunk in flight asks for
    uint32_t nextMissing;
    uint32_t received;              // responses received in the sync's current step
    uint32_t checkedThrough;        // a sync check: sequence numbers whose UIDs and flags were requested
    uint32_t filled;                // a first fill: the lowest sequence number whose summary was requested
    bool rechecked;                 // a sync has read every UID again after an expunge left one unknown
    uint32_t arrivedFrom;           // arrivals: the sequence number of the first message that arrived in the folder's
                                    // current opening, or zero for messages that arrived in an earlier one
    MailBytes failure;              // the failure message
};

// Why a command was sent.
enum {
    MailPurpose_Greeted,                // CAPABILITY before signing in, if the greeting didn't list them
    MailPurpose_Authenticate,
    MailPurpose_Capability,             // CAPABILITY after signing in
    MailPurpose_Enable,
    MailPurpose_Select,
    MailPurpose_Idle,
    MailPurpose_Check,                  // NOOP, to check that the server still responds
    MailPurpose_Operation,
};
typedef uint8_t MailPurpose;

// A command in flight, in the order sent, which its completion removes.
struct MailCommand {
    uint32_t number = 0;
    MailPurpose purpose = MailPurpose_Operation;
    MailOp* PR_NULLABLE operation = nullptr;
    bool folderBound = false;       // it refers to the open folder's sequence numbers
    bool search = false;            // a UID SEARCH, whose one response has not arrived yet
    bool sequence = false;          // a FETCH by sequence numbers, during which no message is expunged
};

// A request from another thread, which the network's loop handles.
enum {
    MailRequestKind_Connect,
    MailRequestKind_Folders,
    MailRequestKind_Sync,
    MailRequestKind_Body,
    MailRequestKind_Cancel,
    MailRequestKind_Reconnect,
    MailRequestKind_Drop,               // drops the connection, which the owner's retries connect again later
    MailRequestKind_Check,
    MailRequestKind_Edit,               // an edit of messages (MailOpKind_Edit)
    MailRequestKind_Handoffs,           // the store's handoffs changed (mailEditTakeHandoffs)
};
typedef uint8_t MailRequestKind;

// A request in the engine's queue, whose folder and UIDs are in the engine's request names.
struct MailRequest {
    MailRequestKind kind;
    MailRank rank;
    uint64_t id;
    uint32_t folderStart;           // offset into the engine's request names
    uint32_t folderSize;
    uint32_t uidsStart;             // offset into the engine's request names, four bytes per UID (mailUidAt)
    uint32_t uidsSize;

    // An edit: what it does, to messages numbered under `uidValidity`, and, in the engine's request names, the folder
    // that a move goes to or the Message-ID of the draft that a discard removes.
    MailEditKind editKind;
    uint32_t uidValidity;
    PrMailFlags add;
    PrMailFlags remove;
    uint32_t textStart;
    uint32_t textSize;
};

// What an edit request asks (mailEngineRequestEdit).
struct MailEdit {
    MailEditKind kind;
    PrStringView folder;
    uint32_t uidValidity;
    const uint32_t* PR_NULLABLE uids;
    uint32_t count;
    PrMailFlags add;
    PrMailFlags remove;
    PrStringView to;
    PrStringView messageId;         // the draft whose copies a DiscardDraft removes
};

// Where the engine's connection is in its life, which decides whether its loss is a failure.
enum {
    MailLink_Working,                   // with work not yet done: its loss is a failure
    MailLink_Settled,                   // it did all its work, which proves it sound: its loss, as of an idle
                                        // connection that the server closed, is none
    MailLink_Dropping,                  // dropping (mailEngineDrop): nothing more starts or ends on it
};
typedef uint8_t MailLink;

// An event to report from the engine's next task (mailEngineQueueEvent).
struct MailQueuedEvent {
    PrMailEvent event;
    uint32_t folderStart;           // offset into the engine's event texts
    uint32_t folderSize;
    uint32_t textStart;
    uint32_t textSize;
};

// An engine: its connection, the open folder, its operations, and what it has yet to report.
struct MailEngine {
    Atomic<uint32_t> references;
    MailEngineDesc desc;

    MailBytes username;
    MailBytes watch;                 // the folder that the engine waits in when it has nothing to do
    bool watchRefused;               // the server would not open `watch` since the last check
    bool listRefused;                // the last listing of the folders on this connection failed
    bool listed;                     // a listing of the folders succeeded on this connection
    MailAcknowledgements appended;   // handoffs appended whose acknowledgement the store has yet to record
    bool idleRefused;                // the server refused IDLE on this connection, which then waits for checks
    bool destroyed;
    Atomic<uint64_t> nextOperation;

    // Requests from other threads, guarded by `mutex`.
    PrMutex mutex;
    RawArray<MailRequest> requests;
    MailBytes requestNames;
    bool drainPosted;

    // The connection.
    PrImapClient* PR_NULLABLE client;
    PrSaslClient* PR_NULLABLE sasl;
    PrMailState state;
    bool greeted;
    bool utf8;                      // the server writes mailbox names in UTF-8, as its ENABLED response said
    bool gmail;                     // the server has Gmail's extensions (X-GM-EXT-1), which give messages ids
    MailLink link;                  // while connected
    bool damaged;                   // the store failed with damage: the drop leaves the engine Damaged
    MailBytes dropWhy;              // MailLink_Dropping: why
    RawArray<MailCommand> commands;

    // The open folder: its name, and the UID at each sequence number, or zero where the UID is not yet known.
    MailBytes selected;
    bool selecting;
    bool open;
    bool mapped;                    // `uids` is complete: the folder has been synced since it opened
    RawArray<uint32_t> uids;
    uint32_t uidValidity;
    uint32_t uidNext;
    uint64_t highestModseq;         // as reported when the folder opened, or zero without CONDSTORE

    // The folder that a SELECT closes, and the UID at each of its sequence numbers, until the SELECT completes. A
    // SELECT's own response reports no message by FETCH or EXPUNGE, so those that come before it completes are the
    // closed folder's, which the server may still report (RFC 9051 section 7.1, CLOSED). An EXISTS is the new folder's:
    // the SELECT's own, which every SELECT reports, comes after any of the closed folder's.
    MailBytes closing;
    RawArray<uint32_t> closingUids;

    // What the store held for the open folder when it opened: whether it has the folder's messages, and the server
    // state they reflect (CONDSTORE, RFC 7162), so that a sync reads only what changed since.
    bool keptFolder;
    uint32_t keptNext;
    uint64_t keptModseq;
    bool condstore;                 // the engine has enabled CONDSTORE, so the server reports modification sequences
    bool selectsCondstore;          // the server has CONDSTORE without ENABLE, so each SELECT enables it
    uint32_t folderCommands;        // commands in flight that use the open folder
    bool idling;
    bool checkWanted;               // a check is waiting for IDLE to end so it can send NOOP
    bool checking;                  // the check's NOOP has not been answered yet
    bool heard;                     // the server has sent a response since the last check began or sent its NOOP
    bool startChecked;              // a check found the connection connecting or signing in, and nothing heard since

    RawArray<MailOp*> operations;

    // The store's failure on this connection, which each operation that finishes on it then reports
    // (mailEngineStoreFailed), and the events to report.
    PrStatus storeFailed;
    MailBytes storeWhy;
    RawArray<MailQueuedEvent> events;
    MailBytes eventTexts;
    bool flushPosted;
};

// Message flags and their IMAP names.
struct MailFlagName {
    PrMailFlags flag;
    PrStringView name;
};

// The flags that the engine sends and reads, by IMAP name.
constexpr MailFlagName kMailFlagNames[] = {
    {PrMailFlag_Seen, "\\Seen"},
    {PrMailFlag_Answered, "\\Answered"},
    {PrMailFlag_Flagged, "\\Flagged"},
    {PrMailFlag_Deleted, "\\Deleted"},
    {PrMailFlag_Draft, "\\Draft"},
};

// The most messages that the engine maps in its open folder, far more than any mailbox holds. A server that reports
// more is not believed, since it would have the engine hold four bytes for each.
constexpr uint32_t kMailMaxFolderMessages = 1u << 24;

// The reason that an operation fails when the store cannot be read.
constexpr PrStringView kMailStoreUnread = "the store could not be read";

// Adds a reference to the engine, and removes one, freeing the engine with the last.
void mailEngineAddReference(MailEngine* engine);
void mailEngineDropReference(MailEngine* engine);

// Returns true if a refusal with response code `code` may pass later, as a busy server's or a full mailbox's does (RFC
// 5530 section 3), so that what was refused is asked again later rather than given up. A limit of the server's (LIMIT)
// stays, so asking again would only fail again: it is the user's to hear of.
bool mailRefusedForNow(PrStringView code);

// Whether the engine has a connection, from the start of connecting until it is lost.
bool mailEngineConnected(const MailEngine* engine);

// Drops the connection for `why`, once the commands' handlers return: the results that arrive meanwhile are ignored, so
// that no operation ends on what the connection did, and everything that ran on it goes again, in its order, on the
// next connection. The engine goes Offline, and connects again only when its owner asks. The first `why` is the one
// reported. An engine that is not connected has nothing to drop.
void mailEngineDrop(MailEngine* engine, PrStringView why);

// Returns true if `operation` runs in its folder, which the engine must open first.
bool mailOperationNeedsFolder(const MailOp* operation);

// Returns true if `folder` is the open folder, and its SELECT has completed.
bool mailEngineIsOpen(const MailEngine* engine, PrStringView folder);

// Puts `operation`, which has no command in flight, back among those that wait, to run again from its start with
// nothing of this run's but what the store kept.
void mailOperationRequeue(MailOp* operation);

// Returns true if an operation that outranks `operation`, such as an edit, waits for another folder than the open one.
// The engine opens that folder only once no command uses the open one, so `operation`, which proceeds in chunks, stops
// between two of them to let it, and runs again later from its start, with what the store kept.
bool mailOperationOutranked(const MailEngine* engine, const MailOp* operation);

// Makes an operation on the messages `uids` of `folder`, with a number of its own.
MailOp* mailEngineMakeOperation(MailEngine* engine, MailOpKind kind, MailRank rank, PrStringView folder, PrByteView uids);

// Returns an operation of `kind` on the messages `uids` of `folder` that has not started yet, or null.
MailOp* PR_NULLABLE mailEngineWaiting(MailEngine* engine, MailOpKind kind, PrStringView folder, PrByteView uids);

// Queues `event` for each request that `operation` answers, or under the operation's own number if it answers none,
// with `folder` and `text`.
void mailOperationQueueEvent(MailEngine* engine, const MailOp* operation, PrMailEvent event, PrStringView folder,
    PrStringView text = {});

// Removes the operation, and reports to each request that it answers that it finished.
void mailOperationFinish(MailEngine* engine, MailOp* operation, PrStatus status = PrStatus_Ok, PrStringView text = {});

// Sends the command that the client has begun, for `operation` or for the engine itself, and returns its number. A
// command that is `folderBound` refers to the open folder, which stays open until it completes.
uint32_t mailEngineSend(MailEngine* engine, MailPurpose purpose, MailOp* PR_NULLABLE operation, bool folderBound);

// Sends the UID SEARCH that the client has begun for `operation` in the open folder, whose one response arrives in
// order.
void mailEngineSendSearch(MailEngine* engine, MailOp* operation);

// Sends the FETCH by sequence numbers that the client has begun for `operation` in the open folder
// (mailEngineMayExpunge).
void mailEngineSendSequence(MailEngine* engine, MailOp* operation);

// Returns true while a command is in flight during which the server may report an expunge, which renumbers the messages
// after it: any but a FETCH, STORE or SEARCH by sequence numbers (RFC 9051 section 5.5), of which the engine sends only
// FETCH. A command by sequence numbers waits until none is.
bool mailEngineMayExpunge(const MailEngine* engine);

// Starts `operation`, whose folder, if it needs one, is open.
void mailOperationStart(MailEngine* engine, MailOp* operation);

// Handles the completion of an operation's command with `result`, and ends the operation after its last command.
void mailOperationCompleted(MailEngine* engine, MailOp* operation, const PrImapStatusResponse& result);

// Returns true if the engine has operations to run.
bool mailEngineHasWork(const MailEngine* engine);

// Starts whatever can start. Operations start in rank order. Operations that need the open folder start only while no
// higher-ranked operation is waiting for another folder. Once the open folder's commands are done, the engine opens the
// folder that the first waiting operation needs. With nothing left to do, it waits in the folder that it watches, with
// IDLE.
void mailEnginePump(MailEngine* engine);

// Queues a request for the network's loop, and returns the request's number.
uint64_t mailEngineRequest(MailEngine* engine, MailRequestKind kind, MailRank rank, PrStringView folder,
    const uint32_t* PR_NULLABLE uids, uint32_t count, uint64_t id);

// Queues an edit of messages for the network's loop, and returns the request's number.
uint64_t mailEngineRequestEdit(MailEngine* engine, const MailEdit& edit);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
