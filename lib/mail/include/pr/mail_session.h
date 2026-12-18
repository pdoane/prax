// Mail sessions: one account online. A session synchronizes the account's mail store (pr/mail_store.h) with its IMAP
// server over one connection, sends the user's actions on messages to that server, and delivers the account's handoffs:
// messages to send go to its SMTP server, each over a connection of its own, and drafts and copies of sent messages go
// to its Drafts and Sent folders.
//
// Work. A session runs operations: listing the folders, synchronizing a folder's messages, downloading the bytes of
// messages, and the user's actions: setting flags, moving or deleting messages, and discarding a draft's copies. Each
// operation has a number. Reads have a priority, and run after the actions and the appends of handoffs, which run one
// at a time in the order made, each once the one before is done. A caller cancels an operation that it no longer needs.
// An action lives only in the session: one that the server refuses fails, with the server's reason, and one that the
// session ends with is not made. The store shows an action's effect once the server reports it.
//
// Failures. A failure that may pass, as a lost connection or a refusal for now (an IMAP reply of NO [UNAVAILABLE],
// [INUSE] or [OVERQUOTA], or an SMTP reply of 4xx), is reported, and whatever it cut short goes again, from its start,
// after a delay that starts at kPrMailSessionRetryFirstMilliseconds and doubles up to
// kPrMailSessionRetryLastMilliseconds for the IMAP connection, and from kPrMailSendRetryFirstMilliseconds to
// kPrMailSendRetryLastMilliseconds for sending. The delays start again once a connection does useful work: the IMAP
// connection all of its work, or the SMTP server deciding a message. Nothing is given up. Something that the server
// cannot have received again whose answer was lost goes again too, so a message may reach the server twice: a duplicate
// is a better outcome of a failure than a lost message. A refusal for good fails the action, or holds the handoff in
// the store, with the server's reason.
//
// Accounts. One session at a time runs an account, in any process: a second reports PrMailState_Held, and takes the
// account at a later check once the first is gone. The session signs in with a password, or with OAuth 2.0: it trades a
// refresh token for access tokens, renews each kPrMailSessionRefreshEarlyMilliseconds before it expires, and, when the
// server refuses one, renews it once more before it reports the account refused. It starts TLS with SMTP as the
// server's port says: with STARTTLS on the submission port, 587, and port 25, and at once on any other (RFC 8314). A
// message that is sent becomes a Sent handoff, which the session appends to the Sent folder, unless the account's
// provider files sent mail itself (pr/mail_provider.h).
//
// Threads. A session runs on the network's loop, and its events arrive there. It is created and destroyed there, and
// prMailSessionResume is called there. The calls that request work, and prMailSessionCancel, may be made from any
// thread.

#pragma once

#include "pr/base.h"
#include "pr/http.h"
#include "pr/mail_store.h"
#include "pr/net.h"
#include "pr/oauth.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"
#include "pr/tls.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A server and its port.
typedef struct PrMailServer {
    PrStringView host;
    uint16_t port;
} PrMailServer;

// An account: the servers that hold and send its mail, and the identity that it sends as.
typedef struct PrMailAccount {
    PrMailAccountId id;
    PrStringView name;          // the sender's display name, or empty
    PrStringView address;       // the sender's address
    PrStringView username;      // the user name for signing in to the servers
    PrMailServer imap;
    PrMailServer smtp;
} PrMailAccount;

// A session.
typedef struct PrMailSession PrMailSession;

// The number that identifies an operation of a session. Zero means no operation.
typedef uint64_t PrMailOperation;

// The state of a session's IMAP connection.
enum {
    PrMailState_Offline,            // not connected: the session connects again after its delay
    PrMailState_Connecting,
    PrMailState_SigningIn,
    PrMailState_Ready,
    PrMailState_Refused,            // the server refused the sign-in: only prMailSessionResume connects again
    PrMailState_Damaged,            // part of the store is damaged: only prMailSessionResume connects again
    PrMailState_Held,               // another session, in any process, has the account: each check tries again
};
typedef uint8_t PrMailState;

// The priority of a read. A read runs after every waiting read of higher priority.
enum {
    PrMailPriority_Background,
    PrMailPriority_Interactive,     // work that the user is waiting for
};
typedef uint8_t PrMailPriority;

// The kinds of event.
enum {
    PrMailEventKind_State,          // the connection entered `state`; `text` says why, unless the state is Ready
    PrMailEventKind_Folders,        // the folders in the store changed
    PrMailEventKind_Messages,       // the messages of `folder` in the store changed
    PrMailEventKind_Body,           // the bytes of message `uid` of `folder` arrived and are in the store
    PrMailEventKind_Finished,       // `operation`, of kind `work`, finished with `status`: Ok, or a failure with `text`
                                    // saying why; operation 0, Arrivals, for the session's watch of `folder`, where it
                                    // waits for new mail, which the server would not open
    PrMailEventKind_Progress,       // `operation` on `folder` completed `done` of the `total` steps of its `phase`
    PrMailEventKind_Sent,           // what became of the message to send `messageId`: `outcome`, with `text` saying why
                                    // and `tries`, as PrMailSendOutcome says
};
typedef uint8_t PrMailEventKind;

// The kinds of operation.
enum {
    PrMailWork_ListFolders,         // lists the folders (prMailSessionListFolders)
    PrMailWork_Sync,                // synchronizes `folder` (prMailSessionSync)
    PrMailWork_FetchBodies,         // downloads the bytes of messages of `folder` (prMailSessionFetchBodies)
    PrMailWork_Arrivals,            // adds the new messages in `folder` that the server reported
    PrMailWork_SetFlags,            // sets and clears flags of messages of `folder` (prMailSessionSetFlags)
    PrMailWork_Move,                // moves or deletes messages of `folder` (prMailSessionMove)
    PrMailWork_DiscardDraft,        // deletes the copies of a draft from `folder` (prMailSessionDiscardDraft)
    PrMailWork_Append,              // appends a handoff to `folder`, its Drafts or Sent folder
};
typedef uint8_t PrMailWork;

// The phases of a sync, which its progress events report.
enum {
    PrMailPhase_Checking,           // reading the UID and flags of each message on the server
    PrMailPhase_Fetching,           // reading the summaries of messages that the store lacks
    PrMailPhase_Downloading,        // reading the bytes of messages
};
typedef uint8_t PrMailPhase;

// What became of a message to send (PrMailEventKind_Sent).
enum {
    PrMailSendOutcome_Sent,         // the server accepted it; `text` is empty unless the store could not record so
    PrMailSendOutcome_Held,         // the server refused it for good, and the store holds it
    PrMailSendOutcome_Deferred,     // it could not go now, and waits for the session to try again; a store that fails
                                    // before a message starts defers them all, with an empty `messageId`
};
typedef uint8_t PrMailSendOutcome;

// The first and last delays before a session sends again, in milliseconds.
enum {
    kPrMailSendRetryFirstMilliseconds = 60000,
    kPrMailSendRetryLastMilliseconds = 960000,
};

// An event of a session. Its views are valid only during the call that delivers it.
typedef struct PrMailEvent {
    PrMailEventKind kind;
    PrMailState state;
    PrStatus status;
    PrStringView text;
    PrStringView folder;
    uint32_t uid;
    PrMailOperation operation;
    PrMailWork work;

    PrMailPhase phase;
    uint32_t done;
    uint32_t total;

    // With a State of Offline: the connections in a row that failed, from 1, since one last did all of its work or the
    // owner resumed the session; zero for a loss that is no failure, as of a connection that had done its work. With
    // Sent and an outcome of Deferred: the tries in a row that failed since the server last decided a message, this one
    // among them.
    uint32_t tries;

    // Sent: the message's bare Message-ID, and what became of it.
    PrStringView messageId;
    PrMailSendOutcome outcome;
} PrMailEvent;

// How a session signs in.
enum {
    PrMailSignIn_Password,          // by a password, with the strongest mechanism that the server offers
    PrMailSignIn_Token,             // by an OAuth 2.0 access token, with XOAUTH2
};
typedef uint8_t PrMailSignIn;

// Called on the network's loop with each event of a session, from a task that runs none of the session's other work, so
// the owner may destroy the session during the call.
typedef void (*PrMailEventFn)(void* PR_NULLABLE context, const PrMailEvent* event);

// How long before an access token expires the session renews it, and the least time between renewals, in milliseconds.
enum { kPrMailSessionRefreshEarlyMilliseconds = 300000, kPrMailSessionRefreshLeastMilliseconds = 60000 };

// The first and last delays before an offline IMAP connection connects again, and the time between checks, in
// milliseconds.
enum {
    kPrMailSessionRetryFirstMilliseconds = 5000,
    kPrMailSessionRetryLastMilliseconds = 300000,
    kPrMailSessionCheckMilliseconds = 600000,
};

// The servers that a session connects to.
enum {
    PrMailSessionServer_Imap,
    PrMailSessionServer_Smtp,
};
typedef uint8_t PrMailSessionServer;

// Returns a new connected and secured stream to `host` at `port`, the account's `which` server, after running `prelude`
// if it is not empty, as for STARTTLS, or null if a connection cannot be made. The function takes `prelude`: it hands
// it to the TLS session (prTlsConnect), or releases it if it makes none.
typedef PrNetStream* PR_NULLABLE (*PrMailSessionConnectFn)(void* PR_NULLABLE context, PrMailSessionServer which,
    PrStringView host, uint16_t port, PrTlsPrelude prelude);

// Called with a refresh token that the provider issued in place of the session's, which is no longer valid, for the
// owner to keep. The token is valid only during the call.
typedef void (*PrMailSessionTokenFn)(void* PR_NULLABLE context, PrStringView refreshToken);

// What a session runs on, how it signs in, and where it reports. The session copies the strings and the provider.
typedef struct PrMailSessionDesc {
    PrNet* net;
    PrMailStore* store;                 // which must outlive the session
    PrMailAccount account;              // the account, which the session copies
    PrMailSessionConnectFn connect;
    void* PR_NULLABLE connectContext;
    PrMailSignIn signIn;
    PrStringView secret;                // the password, or for Token, the refresh token
    PrStringView watch;                 // the folder that the session waits in for new mail; empty for INBOX

    // For Token: the HTTP client that reaches the provider, and the provider.
    PrHttp* PR_NULLABLE http;
    const PrOauthProvider* PR_NULLABLE provider;

    // The session's events, the state Refused when the provider refuses the refresh token among them.
    PrMailEventFn event;
    void* PR_NULLABLE eventContext;
    PrMailSessionTokenFn PR_NULLABLE refreshed;
    void* PR_NULLABLE refreshedContext;
} PrMailSessionDesc;

// Creates a session for the account, which takes the account, signs in, lists the folders and sends what the store
// holds to send.
PrMailSession* prMailSessionCreate(const PrMailSessionDesc* desc);

// Ends the session's connections and frees it. Its operations end without events. Called on the network's loop, also
// during one of the session's events.
void prMailSessionDestroy(PrMailSession* PR_NULLABLE session);

// Connects again at once, and sends again at once, each with its delays from the first, as after the computer wakes
// from sleep or the user asks: both once the access token is renewed, if it expired meanwhile. Connects again after a
// refused sign-in or once the owner repaired a damaged store, and takes an account that another session held.
void prMailSessionResume(PrMailSession* session);

// Lists the folders again, with their message counts.
PrMailOperation prMailSessionListFolders(PrMailSession* session, PrMailPriority priority);

// Synchronizes the messages of `folder` with the server. Adds summaries of the messages that the store lacks, newest
// first, removes messages that the server no longer has, and updates the flags of the rest. If a sync of the folder is
// already waiting, the request joins it, and the sync takes the higher of the two priorities. Each request finishes
// under its own number when the sync does. Cancelling one request leaves the sync running for the others.
PrMailOperation prMailSessionSync(PrMailSession* session, PrStringView folder, PrMailPriority priority);

// Downloads the bytes of the `count` messages `uids` of `folder` that the store lacks, a few at a time and in order.
// Reports each message as it arrives, and the progress of the whole request. A request for a message that another
// request is already waiting for joins that request, as with syncs.
PrMailOperation prMailSessionFetchBodies(PrMailSession* session, PrStringView folder, const uint32_t* uids,
    uint32_t count, PrMailPriority priority);

// Sets `add` and clears `remove` on the `count` messages `uids` of `folder`, which the caller read under the folder's
// UIDVALIDITY `uidValidity` (PrMailFolder::uidValidity). It fails, with the server's reason, if the server refuses it
// or has numbered the folder's messages afresh since.
PrMailOperation prMailSessionSetFlags(PrMailSession* session, PrStringView folder, uint32_t uidValidity,
    const uint32_t* uids, uint32_t count, PrMailFlags add, PrMailFlags remove);

// Moves the `count` messages `uids` of `folder` to the folder `to`, or deletes them permanently if `to` is empty, as
// prMailSessionSetFlags does. The messages leave the store's `folder` once the server reports them gone. A move needs a
// server with MOVE (RFC 6851), and a deletion one with UIDPLUS (RFC 4315), whose UID EXPUNGE removes these messages
// alone: on another, the action fails.
PrMailOperation prMailSessionMove(PrMailSession* session, PrStringView folder, uint32_t uidValidity,
    const uint32_t* uids, uint32_t count, PrStringView to);

// Deletes the copies that the server holds of the draft whose Message-ID field is `messageId` from the account's Drafts
// folder, as once it is sent or given up. `messageId` is compared without its angle brackets. A copy that it leaves, as
// when the server refuses, is a duplicate, which the user may delete.
PrMailOperation prMailSessionDiscardDraft(PrMailSession* session, PrStringView messageId);

// Cancels `operation`: drops it if it has not started, and stops it if it has. No event reports its end.
void prMailSessionCancel(PrMailSession* session, PrMailOperation operation);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
