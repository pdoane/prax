// Mail engines: the connection to the server, signing in, the open folder, and what the server reports.

#pragma once

#include "pr/imap.h"
#include "pr/imap_response.h"
#include "pr/mail_session.h"

#include "mail/src/mail_engine.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Opens `folder`, which the engine reads nothing of until its SELECT completes.
void mailEngineSelect(MailEngine* engine, PrStringView folder);

// Drops the connection, and requeues the operations that were running on it, to run again on the next connection.
void mailEngineLost(MailEngine* engine, PrStringView why, bool failed);

// Connects to the server, and signs in once it greets the engine.
void mailEngineOpen(MailEngine* engine);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
