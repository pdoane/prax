// Mail engines: listing folders, synchronizing a folder's messages, and downloading their bytes.

#pragma once

#include "pr/imap.h"
#include "pr/imap_response.h"
#include "pr/mail_session.h"

#include "mail/src/mail_engine.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Lists the folders, with their counts where the server reports them in the listing.
void mailFoldersList(MailEngine* engine, MailOp* operation);

// Handles the end of a folder listing's LIST: the store keeps exactly the listed folders. A server without LIST-STATUS
// reports each folder's counts through a separate STATUS command, which the listing then waits for, except for the
// selected folder, which a client should not ask STATUS of (RFC 9051 section 6.3.11), and whose counts the store keeps
// from its messages. Returns true if it waits.
bool mailFoldersListedAll(MailEngine* engine, MailOp* operation);

// Reports the progress of `operation` in `phase`.
void mailOperationProgress(MailEngine* engine, const MailOp* operation, PrMailPhase phase, uint32_t done, uint32_t total);

// Returns the running sync of the open folder, or null.
MailOp* PR_NULLABLE mailSyncRunning(MailEngine* engine);

// Sets a body fetch's `missing` to the requested messages whose bodies the store does not have, in the order they were
// requested. A body that the store has but cannot read is missing too, and downloading it again writes over the damage.
// Returns Ok, or the failure of reading the store (mailEngineStoreFailed).
PrStatus mailBodiesListMissing(MailEngine* engine, MailOp* operation);

// Requests the bodies of the next chunk of a fetch's messages. Returns false if none are left.
bool mailBodiesFetchNext(MailEngine* engine, MailOp* operation);

// Advances a sync after one of its commands completes.
void mailSyncStep(MailEngine* engine, MailOp* operation);

// Starts a sync of the open folder: reads only what changed since the store's last full sync where it can, fills a
// folder that the store keeps nothing of from the newest message, and otherwise checks each message's UID and flags.
void mailSyncStart(MailEngine* engine, MailOp* operation);

// Returns true if `operation`, new mail's fetch, must wait to start: it reads by sequence numbers, which an expunge
// during it would shift (mailEngineMayExpunge).
bool mailArrivalsWait(const MailEngine* engine, const MailOp* operation);

// Starts reading the messages that arrived in the open folder: by UID once its sync has mapped them, and otherwise by
// sequence number, alongside the sync that maps them.
void mailArrivalsStart(MailEngine* engine, MailOp* operation);

// Handles the response to the UID SEARCH of `operation`, a sync: the UIDs that the open folder holds.
void mailSyncSearched(MailEngine* engine, MailOp* operation, const PrImapSearch& search);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
