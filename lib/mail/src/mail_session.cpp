// Mail sessions (pr/mail_session.h): an account's engine (mail_engine.h) and sender (mail_send.h), kept signed in and
// connected while the session holds the account.

#include "pr/mail_session.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/atomic.h"
#include "pr/file.h"
#include "pr/mail_provider.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "mail/src/mail_engine.h"
#include "mail/src/mail_send.h"
#include "mail/src/mail_store.h"

namespace pr_impl {

struct MailSession;

// What a task that delivers the sender's reports reaches the session through. The task holds a reference, since the
// session may be gone when it runs.
struct MailSessionLink {
    Atomic<uint32_t> references;
    MailSession* PR_NULLABLE session;   // null once the session is destroyed; read and written on the loop
};

// A report of the sender's, copied to deliver as an event (PrMailEventKind_Sent).
struct MailSentReport {
    PrRawString messageId;
    PrMailSendOutcome outcome;
    uint32_t tries;
    PrRawString reason;
};

// A run of failures in a row, and the delays before each next try: from `first`, doubling with each failure up to
// `last`. The run ends once a try does useful work, or the owner resumes the session.
struct MailBackoff {
    double first;
    double last;
    uint32_t tries;
};

// A session. Its strings are its own copies. `secret` is the password, or the refresh token, and `access` the access
// token.
struct MailSession {
    PrMailSessionDesc desc;
    PrTextBuffer secret;
    PrTextBuffer access;
    PrRawString address;
    PrRawString username;
    PrRawString watch;
    PrRawString imapHost;
    uint16_t imapPort;
    PrRawString smtpHost;
    uint16_t smtpPort;
    PrRawString deviceEndpoint;
    PrRawString tokenEndpoint;
    PrRawString clientId;
    PrRawString scope;
    MailEngine* engine;                 // from creation; it connects once the session holds the account
    MailSender* PR_NULLABLE sender;     // once the session holds the account and has its secret
    PrFileHandle* PR_NULLABLE hold;     // the store's lock on the account (mailStoreHold)
    MailBackoff connecting;             // failures of the IMAP connection, and of taking the account
    MailBackoff sending;                // failures of sending, which a message that the server decides ends
    MailBackoff renewing;               // the renewals of the access token that could not reach the provider
    PrNetTimer* sendTimer;              // resumes the sender once the delay after its failure passes
    bool heldElsewhere;                 // another session has the account, as last reported
    bool started;                       // the engine connected, and the sender started, with the session's secret
    MailSessionLink* link;
    RawArray<MailSentReport> reports;   // the sender's reports to deliver, in order
    bool reportsPosted;
    PrOauthExchange* PR_NULLABLE refreshing;
    PrNetTimer* refreshTimer;           // renews the access token before it expires
    PrNetTimer* expiryTimer;            // set while the access token is valid
    PrNetTimer* checkTimer;
    PrNetTimer* retryTimer;             // takes the account, or connects the engine, once the delay passes
    bool connectWhenRefreshed;          // the engine was refused, and signs in again once the token is renewed
    bool refreshedForRefusal;           // a refusal renewed the token since the engine was last Ready
    bool reconnectWhenRefreshed;
    bool resumeSenderWhenRefreshed;     // the owner resumed the sender while its token was renewed
    PrStatus refreshFailure;            // why a renewal could not start, which the refresh timer reports
};

namespace {

// Reports a state of the session's own, as the engine reports its states, with `tries` for Offline. The owner may
// destroy the session during the call, so the caller touches it no more.
void reportState(MailSession* session, PrMailState state, PrStringView text, uint32_t tries = 0) {
    PrMailEvent event{.kind = PrMailEventKind_State, .state = state, .text = text, .tries = tries};
    session->desc.event(session->desc.eventContext, &event);
}

void refresh(MailSession* session);
void refreshDue(MailSession* session);

// Returns true if the account's IMAP and SMTP servers are both a provider's that saves the messages that its SMTP
// server sends (PrMailProvider::keepsSent).
bool providerKeepsSent(const MailSession* session) {
    const PrMailProvider* provider = prMailProviderReceiving(prRawStringView(&session->imapHost));
    return provider != nullptr && provider->keepsSent &&
        prAsciiEqualsFold(prRawStringView(&session->smtpHost), provider->smtp.host);
}

// Returns true if both of the account's servers are those of one provider whose accounts sign in with OAuth 2.0, to
// which alone its access tokens may go.
bool servesToken(const MailSession* session) {
    const PrMailProvider* provider = prMailProviderReceiving(prRawStringView(&session->imapHost));
    return provider != nullptr && provider->signIn == PrMailSignIn_Token &&
        prMailProviderReceiving(prRawStringView(&session->smtpHost)) == provider;
}

// Notes one more failure of the run, and returns the delay before the next try.
double failed(MailBackoff& backoff) {
    ++backoff.tries;
    double delay = backoff.first;
    for (uint32_t i = 1; i < backoff.tries && delay < backoff.last; ++i)
        delay *= 2;
    return delay < backoff.last ? delay : backoff.last;
}

// Follows the engine's states: an Offline engine reconnects after the delay of its run of failures, a Refused one with
// an access token renews it once and signs in again, since tokens can end early, and a Damaged one waits for its owner.
// A loss that is no failure, as of a connection that did all of its work, ends the run, and the engine reconnects after
// the first delay. Being Ready, or doing some of the work, ends no run: an engine that loses each connection before its
// work is done, as one whose server drops it at some response or whose store fails does, keeps backing off. Reports
// each event to the owner, an Offline one with the failures in a row.
void engineEvent(void* PR_NULLABLE context, const PrMailEvent* event) {
    MailSession* session = static_cast<MailSession*>(context);
    PrMailEvent reported = *event;
    if (event->kind == PrMailEventKind_State) {
        switch (event->state) {
            case PrMailState_Ready:
                session->refreshedForRefusal = false;
                prNetTimerCancel(session->retryTimer);
                break;
            case PrMailState_Offline:
                if (event->status != PrStatus_Ok) {
                    prNetTimerSet(session->retryTimer, failed(session->connecting));
                } else {
                    session->connecting.tries = 0;
                    prNetTimerSet(session->retryTimer, session->connecting.first);
                }
                reported.status = PrStatus_Ok;
                reported.tries = session->connecting.tries;
                break;
            case PrMailState_Refused:
                // A refused account waits for no reconnect. One with an access token renews it once first, and the
                // owner learns of the refusal only if the renewed token is refused too, or the renewal fails.
                prNetTimerCancel(session->retryTimer);
                if (session->desc.signIn == PrMailSignIn_Token && !session->refreshedForRefusal) {
                    session->refreshedForRefusal = true;
                    session->connectWhenRefreshed = true;
                    refresh(session);
                    return;
                }
                break;
            case PrMailState_Damaged:
                prNetTimerCancel(session->retryTimer);
                break;
            default:
                break;
        }
    }
    session->desc.event(session->desc.eventContext, &reported);
}

void releaseLink(MailSessionLink* link) {
    if (link->references.fetchSub(1) == 1)
        prMemoryFree(link);
}

// Delivers the sender's reports as events, from a task of its own, so that the owner may destroy the session during any
// of them.
void deliverReports(void* PR_NULLABLE context) {
    MailSessionLink* link = static_cast<MailSessionLink*>(context);
    MailSession* session = link->session;
    if (session != nullptr) {
        session->reportsPosted = false;
        RawArray<MailSentReport> reports = session->reports;
        session->reports = RawArray<MailSentReport>{};
        for (MailSentReport& report : reports) {
            if (link->session != nullptr) {
                PrMailEvent event{
                    .kind = PrMailEventKind_Sent,
                    .text = prRawStringView(&report.reason),
                    .tries = report.tries,
                    .messageId = prRawStringView(&report.messageId),
                    .outcome = report.outcome,
                };
                link->session->desc.event(link->session->desc.eventContext, &event);
            }
            prRawStringReset(&report.messageId);
            prRawStringReset(&report.reason);
        }
        reports.reset();
    }
    releaseLink(link);
}

// Paces the sender: one that failed waits the delay of its run of failures before it is resumed, and a message that the
// server decides ends the run. Queues the report, to deliver once the sender's work returns.
void senderSent(void* PR_NULLABLE context, const MailSendReport* report) {
    MailSession* session = static_cast<MailSession*>(context);
    if (report->outcome == PrMailSendOutcome_Deferred)
        prNetTimerSet(session->sendTimer, failed(session->sending));
    else
        session->sending.tries = 0;
    session->reports.push(MailSentReport{
        .messageId = prRawStringCopy(report->messageId),
        .outcome = report->outcome,
        .tries = report->outcome == PrMailSendOutcome_Deferred ? session->sending.tries : 0,
        .reason = prRawStringCopy(report->reason),
    });
    if (session->reportsPosted)
        return;
    session->reportsPosted = true;
    session->link->references.fetchAdd(1);
    prNetPost(session->desc.net, deliverReports, session->link);
}

// Writes the secret that the engine and sender sign in with: the password, or the access token.
void secretOf(void* PR_NULLABLE context, PrTextBuffer* out) {
    MailSession* session = static_cast<MailSession*>(context);
    bool token = session->desc.signIn == PrMailSignIn_Token;
    prTextBufferAppend(out, prTextBufferView(token ? &session->access : &session->secret));
}

// Connects the engine, and starts the sender, which sign in with the session's secret, now that it holds the account
// and has the secret.
void start(MailSession* session) {
    session->started = true;
    PrStringView address = prRawStringView(&session->address);
    MailSenderDesc sender{
        .net = session->desc.net,
        .store = session->desc.store,
        .account = session->desc.account.id,
        .connect = [](void* PR_NULLABLE context, PrTlsPrelude prelude) -> PrNetStream* {
            MailSession* held = static_cast<MailSession*>(context);
            return held->desc.connect(held->desc.connectContext, PrMailSessionServer_Smtp,
                prRawStringView(&held->smtpHost), held->smtpPort, prelude);
        },
        .connectContext = session,
        .startTls = session->smtpPort == 587 || session->smtpPort == 25,
        .domain = prStringFrom(address, prStringFindByte(address, '@') + 1),
        .username = prRawStringView(&session->username),
        .signIn = session->desc.signIn,
        .secret = secretOf,
        .secretContext = session,
        .sent = senderSent,
        .sentContext = session,
        .copySent = !providerKeepsSent(session),
    };
    session->sender = mailSenderCreate(sender);
    mailEngineConnect(session->engine);
}

// Starts the session once it holds the account: at once with a password, and once the first access token arrives with
// OAuth 2.0.
void begin(MailSession* session) {
    prNetTimerSet(session->checkTimer, kPrMailSessionCheckMilliseconds);
    if (session->desc.signIn != PrMailSignIn_Token) {
        start(session);
    } else if (servesToken(session)) {
        refresh(session);
    } else {
        // An access token works wherever it is sent, so a server of another provider could use it: none is sent.
        session->refreshFailure = PrStatus_NotAllowed;
        prNetTimerSet(session->refreshTimer, 0);
    }
}

// Takes the account, unless the session holds it, and begins once it does. Another session's holding it is reported,
// once until it changes, and tried again at each check; a store that fails is reported, and tried again after the delay
// of its failures in a row. Reports last, since the owner may destroy the session during the report.
void take(MailSession* session) {
    if (session->hold != nullptr)
        return;
    PrStatus held = mailStoreHold(session->desc.store, session->desc.account.id, &session->hold);
    if (held == PrStatus_Ok) {
        session->connecting.tries = 0;
        session->heldElsewhere = false;
        begin(session);
        return;
    }
    prNetTimerSet(session->checkTimer, kPrMailSessionCheckMilliseconds);
    if (held == PrStatus_InvalidState) {
        if (session->heldElsewhere)
            return;
        session->heldElsewhere = true;
        reportState(session, PrMailState_Held, "the account is in use elsewhere");
        return;
    }
    prNetTimerSet(session->retryTimer, failed(session->connecting));
    reportState(session, PrMailState_Offline, "the store could not take the account", session->connecting.tries);
}

// Handles the outcome of a renewal of the access token. A new token starts the engine, or has it sign in again, and
// sets when the next renewal is due. A failure without the provider's error, as when it cannot be reached, leaves the
// account offline and tries again after the retry delay, which doubles. A refusal by the provider means that the user
// must sign in again. A report to the owner is the last thing that this does, since the owner may destroy the session
// during it.
void refreshed(void* PR_NULLABLE context, const PrOauthEvent* event) {
    MailSession* session = static_cast<MailSession*>(context);
    prOauthExchangeDestroy(session->refreshing);
    session->refreshing = nullptr;
    if (event->kind != PrOauthEventKind_Tokens) {
        bool unreachable = event->error.isEmpty();
        if (unreachable) {
            prNetTimerSet(session->refreshTimer, failed(session->renewing));
        }
        PrTextBuffer why = {};
        prTextBufferAppend(&why, unreachable ? "cannot renew the account's sign-in: " :
            "the provider refused the account's sign-in: ");
        prTextBufferAppend(&why, event->description);
        session->resumeSenderWhenRefreshed = false;
        uint32_t tries = unreachable ? session->renewing.tries : 0;
        reportState(session, unreachable ? PrMailState_Offline : PrMailState_Refused, prTextBufferView(&why), tries);
        prTextBufferReset(&why);
        return;
    }
    session->renewing.tries = 0;
    prTextBufferClear(&session->access);
    prTextBufferAppend(&session->access, event->accessToken);
    prNetTimerSet(session->expiryTimer, double(event->expiresIn) * 1000);
    // A provider that issues a new refresh token ends the old one.
    if (!event->refreshToken.isNull() && event->refreshToken != prTextBufferView(&session->secret)) {
        prTextBufferClear(&session->secret);
        prTextBufferAppend(&session->secret, event->refreshToken);
        if (session->desc.refreshed != nullptr)
            session->desc.refreshed(session->desc.refreshedContext, event->refreshToken);
    }
    // An engine that was refused the old token, or that the owner resumed while it was renewed, signs in again with the
    // new one. Any other keeps to its own delay: a renewal says nothing of its server.
    if (!session->started)
        start(session);
    else if (session->reconnectWhenRefreshed)
        mailEngineReconnect(session->engine);
    else if (session->connectWhenRefreshed)
        mailEngineConnect(session->engine);
    session->reconnectWhenRefreshed = false;
    session->connectWhenRefreshed = false;
    if (session->resumeSenderWhenRefreshed && session->sender != nullptr)
        mailSenderResume(session->sender);
    session->resumeSenderWhenRefreshed = false;
    // The token's life is in the provider's seconds.
    double expiresIn = double(event->expiresIn) * 1000;
    double early = kPrMailSessionRefreshEarlyMilliseconds;
    double least = kPrMailSessionRefreshLeastMilliseconds;
    double lasts = expiresIn > early + least ? expiresIn - early : least;
    prNetTimerSet(session->refreshTimer, lasts);
}

// Trades the refresh token for an access token, unless a renewal is running. A renewal that cannot start reports from
// the refresh timer, never during the call, so that its callers may go on using the session.
void refresh(MailSession* session) {
    if (session->refreshing != nullptr)
        return;
    PrOauthProvider provider{
        .deviceEndpoint = prRawStringView(&session->deviceEndpoint),
        .tokenEndpoint = prRawStringView(&session->tokenEndpoint),
        .clientId = prRawStringView(&session->clientId),
        .scope = prRawStringView(&session->scope),
    };
    PrStatus status = PrStatus_NotSupported;
    if (session->desc.http != nullptr) {
        status = prOauthExchangeBeginRefresh(session->desc.http, &provider, prTextBufferView(&session->secret), refreshed,
            session, &session->refreshing);
    }
    if (status != PrStatus_Ok) {
        session->refreshFailure = status;
        prNetTimerSet(session->refreshTimer, 0);
    }
}

// Renews the access token when the refresh timer fires, or reports why the last renewal could not start. A session
// without an HTTP source can never renew it.
void refreshDue(MailSession* session) {
    PrStatus failure = session->refreshFailure;
    session->refreshFailure = PrStatus_Ok;
    if (failure == PrStatus_Ok) {
        refresh(session);
    } else if (failure == PrStatus_NotSupported) {
        reportState(session, PrMailState_Refused, "the session has no HTTP source to renew the account's sign-in with");
    } else if (failure == PrStatus_NotAllowed) {
        reportState(session, PrMailState_Refused, "the account's servers are not those of the provider whose sign-in it uses");
    } else {
        PrOauthEvent failed{.kind = PrOauthEventKind_Failed, .description = "the provider could not be reached"};
        refreshed(session, &failed);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrMailSession : MailSession {};

PrMailSession* prMailSessionCreate(const PrMailSessionDesc* desc) {
    const PrMailAccount& account = desc->account;
    PrMailSession* session = allocZeroed<PrMailSession>();
    session->desc = *desc;
    session->desc.account = PrMailAccount{.id = account.id};
    session->desc.secret = PrStringView{};
    session->desc.watch = PrStringView{};
    session->watch = prRawStringCopy(desc->watch);
    session->desc.provider = nullptr;
    prTextBufferAppend(&session->secret, desc->secret);
    session->address = prRawStringCopy(account.address);
    session->username = prRawStringCopy(account.username);
    session->imapHost = prRawStringCopy(account.imap.host);
    session->imapPort = account.imap.port;
    session->smtpHost = prRawStringCopy(account.smtp.host);
    session->smtpPort = account.smtp.port;
    if (desc->provider != nullptr) {
        session->deviceEndpoint = prRawStringCopy(desc->provider->deviceEndpoint);
        session->tokenEndpoint = prRawStringCopy(desc->provider->tokenEndpoint);
        session->clientId = prRawStringCopy(desc->provider->clientId);
        session->scope = prRawStringCopy(desc->provider->scope);
    }
    MailSessionLink* link = allocZeroed<MailSessionLink>();
    link->references.storeRelaxed(1);
    link->session = session;
    session->link = link;
    MailEngineDesc engine{
        .net = desc->net,
        .store = desc->store,
        .account = account.id,
        .connect = [](void* PR_NULLABLE context) -> PrNetStream* {
            MailSession* held = static_cast<MailSession*>(context);
            return held->desc.connect(held->desc.connectContext, PrMailSessionServer_Imap,
                prRawStringView(&held->imapHost), held->imapPort, PrTlsPrelude{});
        },
        .connectContext = session,
        .username = prRawStringView(&session->username),
        .signIn = desc->signIn,
        .secret = secretOf,
        .secretContext = session,
        .event = engineEvent,
        .eventContext = session,
        .watch = prRawStringView(&session->watch),
    };
    session->engine = mailEngineCreate(engine);
    session->refreshTimer = prNetTimerCreate(desc->net, [](void* PR_NULLABLE context) {
        refreshDue(static_cast<MailSession*>(context));
    }, session);
    session->expiryTimer = prNetTimerCreate(desc->net, [](void* PR_NULLABLE) {}, session);
    session->checkTimer = prNetTimerCreate(desc->net, [](void* PR_NULLABLE context) {
        MailSession* held = static_cast<MailSession*>(context);
        prNetTimerSet(held->checkTimer, kPrMailSessionCheckMilliseconds);
        if (held->hold == nullptr) {
            take(held);
            return;
        }
        mailEngineCheck(held->engine);
        if (held->sender != nullptr)
            mailSenderCheck(held->sender);
    }, session);
    session->retryTimer = prNetTimerCreate(desc->net, [](void* PR_NULLABLE context) {
        MailSession* held = static_cast<MailSession*>(context);
        if (held->hold == nullptr)
            take(held);
        else if (held->started)
            mailEngineConnect(held->engine);
    }, session);
    session->sendTimer = prNetTimerCreate(desc->net, [](void* PR_NULLABLE context) {
        MailSession* held = static_cast<MailSession*>(context);
        if (held->sender != nullptr)
            mailSenderResume(held->sender);
    }, session);
    session->connecting =
        MailBackoff{double(kPrMailSessionRetryFirstMilliseconds), double(kPrMailSessionRetryLastMilliseconds)};
    session->renewing = session->connecting;
    session->sending = MailBackoff{double(kPrMailSendRetryFirstMilliseconds), double(kPrMailSendRetryLastMilliseconds)};
    // The session takes the account from a task of its own, so that what it reports comes after this call.
    prNetTimerSet(session->retryTimer, 0);
    return session;
}

void prMailSessionDestroy(PrMailSession* PR_NULLABLE session) {
    if (session == nullptr)
        return;
    prNetTimerDestroy(session->refreshTimer);
    prNetTimerDestroy(session->expiryTimer);
    prNetTimerDestroy(session->checkTimer);
    prNetTimerDestroy(session->retryTimer);
    prNetTimerDestroy(session->sendTimer);
    prOauthExchangeDestroy(session->refreshing);
    mailSenderDestroy(session->sender);
    mailEngineDestroy(session->engine);
    // The next session of the account may start at once.
    prFileHandleClose(session->hold);
    session->link->session = nullptr;
    releaseLink(session->link);
    for (MailSentReport& report : session->reports) {
        prRawStringReset(&report.messageId);
        prRawStringReset(&report.reason);
    }
    session->reports.reset();
    prTextBufferReset(&session->secret);
    prTextBufferReset(&session->access);
    PrRawString* texts[] = {
        &session->address, &session->username, &session->watch, &session->imapHost, &session->smtpHost,
        &session->deviceEndpoint, &session->tokenEndpoint, &session->clientId, &session->scope,
    };
    for (PrRawString* text : texts)
        prRawStringReset(text);
    prMemoryFree(session);
}

void prMailSessionResume(PrMailSession* session) {
    // The owner's resuming ends every run of failures.
    session->connecting.tries = 0;
    session->sending.tries = 0;
    session->renewing.tries = 0;
    prNetTimerCancel(session->sendTimer);
    if (session->hold == nullptr) {
        session->heldElsewhere = false;
        prNetTimerSet(session->retryTimer, 0);
        return;
    }
    bool expired = session->desc.signIn == PrMailSignIn_Token && !prNetTimerIsSet(session->expiryTimer);
    // An expired token is renewed first, as the engine and the sender would only be refused it.
    if (expired || session->refreshing != nullptr) {
        session->reconnectWhenRefreshed = true;
        session->resumeSenderWhenRefreshed = true;
        refresh(session);
        return;
    }
    if (!session->started)
        return;
    mailEngineReconnect(session->engine);
    if (session->sender != nullptr)
        mailSenderResume(session->sender);
}

PrMailOperation prMailSessionListFolders(PrMailSession* session, PrMailPriority priority) {
    return mailEngineListFolders(session->engine, priority);
}

PrMailOperation prMailSessionSync(PrMailSession* session, PrStringView folder, PrMailPriority priority) {
    return mailEngineSync(session->engine, folder, priority);
}

PrMailOperation prMailSessionFetchBodies(PrMailSession* session, PrStringView folder, const uint32_t* uids,
        uint32_t count, PrMailPriority priority) {
    return mailEngineFetchBodies(session->engine, folder, uids, count, priority);
}

PrMailOperation prMailSessionSetFlags(PrMailSession* session, PrStringView folder, uint32_t uidValidity,
        const uint32_t* uids, uint32_t count, PrMailFlags add, PrMailFlags remove) {
    return mailEngineSetFlags(session->engine, folder, uidValidity, uids, count, add, remove);
}

PrMailOperation prMailSessionMove(PrMailSession* session, PrStringView folder, uint32_t uidValidity,
        const uint32_t* uids, uint32_t count, PrStringView to) {
    return mailEngineMove(session->engine, folder, uidValidity, uids, count, to);
}

PrMailOperation prMailSessionDiscardDraft(PrMailSession* session, PrStringView messageId) {
    return mailEngineDiscardDraft(session->engine, messageId);
}

void prMailSessionCancel(PrMailSession* session, PrMailOperation operation) {
    mailEngineCancel(session->engine, operation);
}
