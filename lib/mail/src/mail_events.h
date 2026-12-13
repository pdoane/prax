// Mail engines: what they write to the store as the server reports it, and the events that they report.

#pragma once

#include "pr/imap.h"
#include "pr/imap_response.h"
#include "pr/mail_session.h"

#include "mail/src/mail_engine.h"
#include "mail/src/mail_model.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Queues an event, which the engine reports from a task of its own, with none of its work on the stack, so that its
// owner may destroy it during any event. A folder's messages event is not queued twice, and an operation's progress
// event replaces its earlier queued progress.
void mailEngineQueueEvent(MailEngine* engine, PrMailEvent event, PrStringView folder = {}, PrStringView text = {});

// Enters `state`, and queues its event, with `status`: for Offline, Io if the loss was a failure.
void mailEngineReportState(MailEngine* engine, PrMailState state, PrStringView text = {},
    PrStatus status = PrStatus_Ok);

// Returns true if `status`, a write's, is Ok; otherwise fails the engine as the store did (mailEngineStoreFailed).
bool mailEngineWritten(MailEngine* engine, PrStatus status);

// Writes what the server reported to the store, as `fn` applies it to the account's model, in one update. Returns true
// if the store kept it; otherwise the engine fails as the store did (mailEngineStoreFailed).
template <typename Fn>
bool mailEngineWrite(MailEngine* engine, const Fn& fn) {
    return mailEngineWritten(engine, mailModelWrite(engine->desc.store, engine->desc.account, fn));
}

// Notes that the store failed with `status`, a read's or a commit's, as `why` says: each operation that finishes or
// runs on this connection from now on fails with it, and the engine drops the connection, to read once more what the
// store lacks. The drop waits for the engine's next task, since its callers go on with the connection meanwhile: until
// then the engine starts nothing (mailEnginePump), and each caller leaves its operation safe, as one that read the
// store fails (mailOperationFailStoreRead).
void mailEngineStoreFailed(MailEngine* engine, PrStatus status, PrStringView why);

// Fails `operation`, which could not read the store, with `status`, the read's failure, and drops the connection
// (mailEngineStoreFailed). The operation sends nothing more: its next step finishes it with the failure.
void mailOperationFailStoreRead(MailEngine* engine, MailOp* operation, PrStatus status);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
