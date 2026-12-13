// Mail engines: asking the server for what the owner asks (MailOpKind_Edit), as setting flags, moving messages or
// discarding a draft, and appending the account's Draft and Sent handoffs (pr/mail_store.h). An edit lives only in its
// engine, and runs on the engine's connections, one after another in the order made, until the server answers it: one
// that a lost connection cut runs again from its start on the next. A handoff lives in the store, and the engine makes
// an append of it whenever it looks at the handoffs, unless it has one already.

#pragma once

#include "pr/imap.h"

#include "mail/src/mail_engine.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if `operation`, an edit, waits for one made before it. They go one at a time, in the order made, so each
// finds the messages that it changes as the user saw them when asking it.
bool mailEditWaits(const MailEngine* engine, const MailOp* operation);

// Starts the edit `operation`, whose folder, if it needs one open, is.
void mailEditStart(MailEngine* engine, MailOp* operation);

// Handles the end of the last command in flight of the edit `operation`, whose failure it holds: sends what comes next,
// or ends the edit.
void mailEditCompleted(MailEngine* engine, MailOp* operation);

// Handles the response to the UID SEARCH of `operation`, an append or a discard: the copies of the message.
void mailEditSearched(MailOp* operation, const PrImapSearch& search);

// Makes an append of each of the account's Draft and Sent handoffs that is not held and has no append already, once a
// listing on this connection has named their folders. A handoff whose folder the listing did not name is held.
void mailEditTakeHandoffs(MailEngine* engine);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
