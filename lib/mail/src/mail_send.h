// Mail senders, which submit an account's Submit handoffs (pr/mail_store.h) to its SMTP server (pr/smtp.h), for its
// session (pr/mail_session.h), which holds the account.
//
// A sender sends the submissions one at a time, in the order they were written, each over a new connection that signs
// in. A message that the server accepts leaves the store, or becomes its Sent handoff (MailSenderDesc::copySent), in
// the commit that records the acceptance. A message that the server refuses for good, as for its sender, a recipient or
// its content (an SMTP reply of 5xx), is held with the server's reason, for the owner to retry or discard. Every other
// failure leaves it waiting: the server could not be reached, refused the connection or the sign-in, refused for now
// (4xx, RFC 5321 section 4.2.1), or the connection closed before the server answered. A message whose connection closed
// after its body went out may have reached the server, and is sent again: a duplicate is a better outcome of a failure
// than a lost message.
//
// A try that fails is reported as Deferred, and the sender then starts nothing until its owner resumes it, after a
// delay of the owner's: the sender keeps no clock. Reports of Sent and Held say that the server decided a message.
//
// A sender runs on the network's loop, like the SMTP client that it uses. Its functions are called there, and it
// reports there.

#pragma once

#include "pr/base.h"
#include "pr/mail_session.h"
#include "pr/mail_store.h"
#include "pr/net.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"
#include "pr/tls.h"

#include "mail/src/mail_engine.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct MailSender;

// Returns a new connected and secured stream to the server, or null if a connection cannot be made. If the server uses
// STARTTLS, `prelude` is the exchange before TLS, which the stream's TLS session must run first. Otherwise `prelude` is
// empty. The function takes `prelude`: it hands it to the TLS session (prTlsConnect), or releases it if it makes none.
typedef PrNetStream* PR_NULLABLE (*MailSendConnectFn)(void* PR_NULLABLE context, PrTlsPrelude prelude);

// What became of a message, valid for the call that reports it (MailSentFn).
struct MailSendReport {
    // The message's bare Message-ID, or empty for a failure of the store before the sender starts a message, which
    // defers them all.
    PrStringView messageId;
    PrMailSendOutcome outcome;

    // Why, for a person to read: empty for a message sent, unless the store could not record so.
    PrStringView reason;
};

// Reports what became of a message. Called during the sender's work, so the owner calls no function of the sender
// during the call, nor destroys it: one that acts on a report does so once the call returns.
typedef void (*MailSentFn)(void* PR_NULLABLE context, const MailSendReport* report);

// The account whose messages a sender sends, and how it connects, signs in and reports. The sender copies the strings.
struct MailSenderDesc {
    PrNet* net;                     // whose loop the sender runs on
    PrMailStore* store;             // which must outlive the sender
    PrMailAccountId account;
    MailSendConnectFn connect;
    void* PR_NULLABLE connectContext;
    bool startTls;                  // the server uses STARTTLS, as on port 587
    PrStringView domain;            // the host name that the sender gives in EHLO
    PrStringView username;
    PrMailSignIn signIn;
    MailSecretFn secret;
    void* PR_NULLABLE secretContext;
    MailSentFn sent;
    void* PR_NULLABLE sentContext;
    bool copySent;                  // an accepted message becomes a Sent handoff, for the account's Sent folder;
                                    // otherwise it leaves the store, as for a provider that files sent mail itself
};

// Creates a sender, which sends the account's submissions, those that the store holds and those written later. Its
// owner holds the account (mailStoreHold).
MailSender* mailSenderCreate(const MailSenderDesc& desc);

// Closes the sender's connection and frees it. A message that it was sending waits, to be sent again.
void mailSenderDestroy(MailSender* PR_NULLABLE sender);

// Tries again, as once the owner's delay after a failure has passed, the computer wakes from sleep or the user asks.
// What the try finds at once, as a failure, is reported during the call (MailSentFn).
void mailSenderResume(MailSender* sender);

// Looks for submissions that another process wrote, which no local change announces, and starts the first unless the
// sender is sending or waits for its owner. It may report during the call, as mailSenderResume does.
void mailSenderCheck(MailSender* sender);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
