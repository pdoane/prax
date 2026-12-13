// Mail stores, which keep the mail of accounts available offline and hold the user's work until a server takes it.
//
// A store holds two kinds of records. The cache holds each account's folders, the summaries and flags of their
// messages, and the bytes of downloaded messages, as the server reported them. Only an account's session
// (pr/mail_session.h) writes it, and it can read all of it from the server again. Handoffs hold messages that the user
// wrote and no server has acknowledged: messages to send, drafts, and copies of sent messages for the Sent folder. The
// owner writes and discards handoffs, and the account's session delivers them.
//
// The accounts themselves, their servers and how they sign in, are the owner's: it names each account by an id of its
// own choosing, which it never gives another account, and tells the store which accounts it still has
// (prMailStoreKeepAccounts).
//
// A store is a database (pr/storage_database.h) in a directory, which any number of threads and processes may read and
// write at once. Readers read a view, a snapshot of the store at one moment that later changes do not affect. A handoff
// is durable once the call that writes it returns. Writes to the cache may be lost to a power loss, with every write
// after them.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/date_time.h"
#include "pr/status.h"
#include "pr/storage_database.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The index that stands for no message.
PR_CONSTANT uint32_t kPrMailNone = 0xffffffffu;

// The id of an account, which its owner assigns, and never gives another account. Zero means no account.
typedef uint32_t PrMailAccountId;

// A mail store in a directory. It may be used from any number of threads at once.
typedef struct PrMailStore PrMailStore;

// A snapshot of a store's mail at one moment. A view is used by one thread at a time.
typedef struct PrMailView PrMailView;

// The role of a folder, from its special use (RFC 6154), or from its name on a server without SPECIAL-USE.
enum {
    PrMailRole_Other,
    PrMailRole_Inbox,
    PrMailRole_Drafts,
    PrMailRole_Sent,
    PrMailRole_Archive,
    PrMailRole_Junk,
    PrMailRole_Trash,
};
typedef uint8_t PrMailRole;

// The flags of a message (RFC 9051 section 2.3.2).
enum {
    PrMailFlag_Seen = 1u << 0,
    PrMailFlag_Answered = 1u << 1,
    PrMailFlag_Flagged = 1u << 2,
    PrMailFlag_Deleted = 1u << 3,
    PrMailFlag_Draft = 1u << 4,
};
typedef uint32_t PrMailFlags;

// A folder. The views remain valid as long as the view that the folder was read from.
typedef struct PrMailFolder {
    PrStringView name;          // the full name, as the server spells it in commands
    PrStringView label;         // the full name in UTF-8, for display
    char delimiter;             // the hierarchy delimiter, or zero
    PrMailRole role;
    bool selectable;
    bool kept;                  // its messages are stored here, and its counts are of them, not the server's
    uint32_t messages;
    uint32_t unseen;
    uint32_t uidValidity;       // the numbering that the UIDs of its messages in this view belong to, or 0 if unknown
} PrMailFolder;

// A message in a folder, with what a message list shows and its envelope (RFC 9051 section 7.5.2). The subject and the
// first sender's name are decoded to UTF-8. The address fields are written from the envelope's addresses as a header
// field's value (prMimeHeaderEncodeAddresses), and the other fields are as the message's header spells them. A field is
// empty if the message lacks it or the store did not keep it. The views remain valid as long as the view that the
// message was read from.
typedef struct PrMailSummary {
    uint32_t uid;
    PrMailFlags flags;
    PrDateTime date;            // the message's Date field, or else when it arrived
    uint64_t size;
    PrStringView fromName;      // the first sender's name, or empty
    PrStringView fromAddress;   // the first sender's address, or empty
    PrStringView subject;
    PrStringView from;          // all senders; fromName and fromAddress are the first
    PrStringView sender;
    PrStringView replyTo;
    PrStringView to;
    PrStringView cc;
    PrStringView bcc;
    PrStringView messageId;
    PrStringView inReplyTo;
    bool bodyKept;              // its bytes are stored here (prMailViewBody)
    bool unreadable;            // its summary or flags could not be read, which the store reports (prMailStoreStatus):
                                // only `uid` holds, and nothing else of it is known
} PrMailSummary;

// Opens the store in the directory at the UTF-8 `path` of `fs`, which must outlive it, creating an empty one if there
// is none, and sets `*out` to it. Its database opens with `options`, as prStorageDatabaseOpen opens it, whose status
// this returns. A store that a build of another format wrote, of its database's file or of the store's records, starts
// empty, handoffs and all: the store holds only what the build that wrote it reads.
PrStatus prMailStoreOpen(PrFileSystem* fs, PrStringView path, const PrStorageDatabaseOptions* PR_NULLABLE options,
    PrMailStore* PR_NULLABLE* PR_NONNULL out);

// Closes the store. Its views must be released first.
void prMailStoreClose(PrMailStore* PR_NULLABLE store);

// What prMailStoreRepair could not keep.
typedef struct PrMailStoreRepair {
    bool handoffsLost;          // handoffs, which no server gives back, may be lost
} PrMailStoreRepair;

// Repairs the damaged store in the directory at `path` of `fs`, which no store may have open, in any process, by
// putting what can be read of its database in its place (prStorageDatabaseRepair), opened with `options`. It keeps
// every handoff that it can read and drops the whole cache, which each account's session reads from the server again. A
// store of which nothing can be read, or that a build of another format wrote, is left empty, its handoffs lost. Writes
// what was lost to `*out`. Returns Ok once the store is repaired, InvalidState if a store has it open, and otherwise
// the failure of reading or writing it.
PrStatus prMailStoreRepair(PrFileSystem* fs, PrStringView path, const PrStorageDatabaseOptions* PR_NULLABLE options,
    PrMailStoreRepair* out);

// Returns Ok, or the failure that the store met last in saving a change or in reading its mail, until it is closed: Io
// if the disk failed, and InvalidData if part of the store is damaged. A change that meets a failure is not saved, and
// a view shows what can be read. The owner tells the user, whose changes from then on may be lost. A store that the
// disk failed goes on saving changes once the disk takes them.
PrStatus prMailStoreStatus(const PrMailStore* store);

// Returns a view of the store that includes the latest change made by any thread or process. The caller releases it.
PrMailView* prMailStoreView(PrMailStore* store);

// Removes the mail, the handoffs and the lock of every account but the `count` accounts at `accounts`. The owner calls
// this once it no longer has an account, after destroying its session, and when it opens the store, for an account that
// it gave up while the store was closed. The lock of a session that still runs stays until a later call. Returns false
// if the store cannot be written.
bool prMailStoreKeepAccounts(PrMailStore* store, const PrMailAccountId* PR_NULLABLE accounts, uint32_t count);

// A folder named by more bytes than the store keeps, which no listing records, is none: a view finds nothing in one.

// Where a handoff goes.
enum {
    PrMailHandoffKind_Submit,       // to the account's SMTP server, to send
    PrMailHandoffKind_Draft,        // to the account's Drafts folder, in place of the draft's earlier copies there
    PrMailHandoffKind_Sent,         // to the account's Sent folder, as the copy of a message that was sent
};
typedef uint8_t PrMailHandoffKind;

// A handoff to write. The message must have a Message-ID field, which names the handoff.
typedef struct PrMailHandoffDesc {
    PrMailAccountId account;
    PrMailHandoffKind kind;
    PrByteView bytes;                           // the message, with its Bcc field, which a submission leaves out of
                                                // what it sends
    PrStringView from;                          // Submit: the envelope's sender
    const PrStringView* PR_NULLABLE recipients; // Submit: the envelope's recipients
    uint32_t recipientCount;
} PrMailHandoffDesc;

// Writes the handoff `desc` in one durable commit, in place of any handoff with the same Message-ID, of any account and
// kind: so sending a draft replaces its Draft handoff with a Submit handoff. Returns false, changing nothing, if the
// message has no Message-ID, a submission has no recipient, or the store cannot be written.
bool prMailStoreHandoff(PrMailStore* store, const PrMailHandoffDesc* desc);

// Removes the handoff whose Message-ID is `messageId`, which is compared without its angle brackets, in one durable
// commit. Returns false if the store cannot be written. A handoff being delivered may still reach the server.
bool prMailStoreDiscard(PrMailStore* store, PrStringView messageId);

// Lets the held handoff whose Message-ID is `messageId` be delivered again. Returns false if the store holds no such
// handoff or cannot be written.
bool prMailStoreRetry(PrMailStore* store, PrStringView messageId);

// Removes the stored bytes of the `count` messages `uids` of `folder` from this store only. The server keeps them, and
// the engine downloads them again when they are requested (prMailSessionFetchBodies). If the server gives a message the
// same id in every folder, its bytes are removed for every folder. Returns the number of messages whose bytes were
// stored.
uint32_t prMailStorePurge(PrMailStore* store, PrMailAccountId account, PrStringView folder, const uint32_t* uids,
    uint32_t count);

// Adds a reference to the view, which prMailViewRelease drops. A view starts with one reference and is freed when the
// last is released.
void prMailViewRetain(PrMailView* view);
void prMailViewRelease(PrMailView* PR_NULLABLE view);

// Returns a new view of the same moment as `view`, which the caller releases. Another thread may read the new view
// while the thread of `view` reads `view`.
PrMailView* prMailViewCopy(PrMailView* view);

// A handoff. The views stay valid as long as the view.
typedef struct PrMailHandoff {
    PrMailAccountId account;
    PrMailHandoffKind kind;
    uint64_t number;                // later writes have greater numbers
    PrStringView messageId;         // without its angle brackets
    bool held;                      // the server refused it for good: it waits for prMailStoreRetry or Discard
    PrStringView reason;            // why it is held, or empty
    PrByteView bytes;               // the message, with its Bcc field
} PrMailHandoff;

// Writes the first `capacity` of `account`'s handoffs, or of every account's if `account` is zero, in the order they
// were written, to `out`, and returns how many there are.
uint32_t prMailViewHandoffs(PrMailView* view, PrMailAccountId account, PrMailHandoff* PR_NULLABLE out, uint32_t capacity);

// Returns the number of folders of `account`. prMailViewFolder reads them in order of their names.
uint32_t prMailViewFolderCount(PrMailView* view, PrMailAccountId account);

// Returns the folder of `account` at `index`, below prMailViewFolderCount.
PrMailFolder prMailViewFolder(PrMailView* view, PrMailAccountId account, uint32_t index);

// Reads the folder `name` of `account` into `*out` and returns true, or returns false if there is no such folder.
bool prMailViewFindFolder(PrMailView* view, PrMailAccountId account, PrStringView name, PrMailFolder* out);

// Returns the number of messages of `folder` in the store.
uint32_t prMailViewMessageCount(PrMailView* view, PrMailAccountId account, PrStringView folder);

// Reads up to `count` messages of `folder` into `out`, starting at index `first` in order from the newest, and returns
// how many it read: `out[i]` is the message at index `first + i`. Messages are ordered by date, and messages of the
// same date by when they arrived. A message whose summary cannot be read reads as unreadable
// (PrMailSummary::unreadable).
uint32_t prMailViewMessages(PrMailView* view, PrMailAccountId account, PrStringView folder, uint32_t first,
    uint32_t count, PrMailSummary* out);

// Reads the UIDs of up to `count` messages of `folder` into `out`, starting at index `first` in order from the newest,
// and returns how many it read.
uint32_t prMailViewMessageUids(PrMailView* view, PrMailAccountId account, PrStringView folder, uint32_t first,
    uint32_t count, uint32_t* out);

// Returns the index of message `uid` among the messages of `folder`, in order from the newest, or kPrMailNone if the
// store does not hold it.
uint32_t prMailViewMessageIndex(PrMailView* view, PrMailAccountId account, PrStringView folder, uint32_t uid);

// Reads message `uid` of `folder` into `*out` and returns true, or returns false if the store does not hold it. A
// message whose summary cannot be read reads as unreadable (PrMailSummary::unreadable).
bool prMailViewMessage(PrMailView* view, PrMailAccountId account, PrStringView folder, uint32_t uid, PrMailSummary* out);

// Reads the bytes of message `uid` of `folder` into `*out` and returns true, or returns false if they are not stored.
// If the server gives a message the same id in every folder, as Gmail does, its bytes are stored once and can be read
// from any folder that holds it. The bytes remain valid as long as the view.
bool prMailViewBody(PrMailView* view, PrMailAccountId account, PrStringView folder, uint32_t uid, PrByteView* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
