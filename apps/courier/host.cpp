#include "apps/courier/host.h"

#include "pr/callback.h"
#include "pr/string_ops.h"

#include "apps/courier/message_list.h"
#include "apps/courier/problems.h"
#include "apps/courier/reader.h"
#include "apps/courier/settings.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

// An account's session, which runs on the network's loop. The window's thread creates and destroys it, and otherwise
// reads only what it set before the session started.
struct HostSession {
    Host* host = nullptr;
    PrMailAccountId account = 0;
    uint64_t serial = 0;                     // tells this session apart from the account's earlier ones
    Account record;                          // the account as the profile held it when the session started
    PrMailSignIn by = PrMailSignIn_Password; // Token signs in with Microsoft, through `provider`
    MicrosoftProvider provider;
    String secret;                             // the password or refresh token, until the session starts with it
    String token;                              // with Token, the refresh token in use, on the loop
    PrMailSession* PR_NULLABLE mail = nullptr; // on the loop
};

namespace {

HostSession& sessionOf(void* context) {
    return *static_cast<HostSession*>(context);
}

// Starts a session on the loop. A refresh token that Microsoft issues in place of the account's reaches the window in a
// Renewed report.
void startSession(void* PR_NULLABLE context) {
    HostSession& session = sessionOf(context);
    Host& host = *session.host;
    PrOauthProvider provider = session.provider.provider();
    PrMailSessionDesc desc{
        .net = host.net,
        .store = host.store,
        .account = session.record.mailAccount(),
        .connect = [](void* PR_NULLABLE context, PrMailSessionServer which, PrStringView server, uint16_t port,
            PrTlsPrelude prelude) -> PrNetStream* PR_NULLABLE {
                HostSession& held = sessionOf(context);
                Host& host = *held.host;
                if (!host.connect) {
                    if (prelude.release != nullptr)
                        prelude.release(prelude.context);
                    return nullptr;
                }
                return host.connect(held.account, held.record.address, which, server, port, prelude);
            },
        .connectContext = &session,
        .signIn = session.by,
        .secret = session.secret.view(),
        .http = host.http,
        .provider = session.by == PrMailSignIn_Token ? &provider : nullptr,
        .event = [](void* PR_NULLABLE context, const PrMailEvent* event) {
            HostSession& held = sessionOf(context);
            Report reported{.notice = mailNoticeOf(*event), .session = held.serial};
            reported.notice.account = held.account;
            hostReport(*held.host, static_cast<Report&&>(reported));
        },
        .eventContext = &session,
        .refreshed = [](void* PR_NULLABLE context, PrStringView token) {
            // The credential store is written on the window's thread: it may wait, as for the user to allow Courier to
            // change it, and the network's loop does not wait for it.
            HostSession& held = sessionOf(context);
            hostReport(*held.host, Report{
                .kind = ReportKind_Renewed,
                .account = held.account,
                .session = held.serial,
                .secret = String(token),
                .replaced = static_cast<String&&>(held.token),
            });
            held.token = String(token);
        },
        .refreshedContext = &session,
    };
    session.mail = prMailSessionCreate(&desc);
    // The session keeps its own copy of the secret, and a refresh token in use to tell renewals of it apart.
    if (session.by == PrMailSignIn_Token)
        session.token = static_cast<String&&>(session.secret);
    session.secret.clear();
}

// Stops the session. Its messages to send stay in the store for its next session.
void stopSession(void* PR_NULLABLE context) {
    HostSession& session = sessionOf(context);
    prMailSessionDestroy(session.mail);
    session.mail = nullptr;
}

// Returns `account`'s session, or null if it has none.
HostSession* PR_NULLABLE findSession(Host& host, PrMailAccountId account) {
    for (HostSession* session : host.sessions) {
        if (session->account == account)
            return session;
    }
    return nullptr;
}

// Keeps the refresh token that a session's renewal reported. Microsoft ended the old token, so a new one that the
// credential store does not keep leaves the account to be refused after Courier restarts. Whatever became of the
// session since, as when it stopped at quit, the new token is kept if the credential store still holds the one that it
// replaced: one that holds another was signed in again since, which the renewal must not undo.
void keepRenewed(Host& host, const Report& reported) {
    const Account* account = findAccount(host.courier->profile, reported.account);
    if (account == nullptr)
        return;
    String credential = account->credential;
    String held;
    PrStatus read = hostReadSecret(host, credential, &held);
    // A credential store that does not read loses the renewal, which the user is told; one that holds no secret was
    // signed out since.
    if (read != PrStatus_Ok && read != PrStatus_NotFound) {
        reportProblem(*host.courier, reported.account, "keeping the account's sign-in",
            format("the credential store did not read the account's sign-in to renew it ({}); sign in again in "
                "Settings", prStatusName(read)), ProblemSource_Background);
        return;
    }
    if (read != PrStatus_Ok || held.view() != storedSecret(PrMailSignIn_Token, reported.replaced.view()).view())
        return;
    if (!hostKeepSecret(host, credential, storedSecret(PrMailSignIn_Token, reported.secret.view()).view())) {
        reportProblem(*host.courier, reported.account, "keeping the account's sign-in",
            "the credential store did not keep the account's renewed sign-in; sign in again in Settings",
            ProblemSource_Background);
    }
}

// Keeps the renewals that sessions reported and the window has not yet taken, which a session that stops leaves behind,
// so that none is lost with it.
void keepRenewals(Host& host) {
    prMutexLock(&host.mutex);
    Array<Report> renewals;
    for (uint32_t i = 0; i < host.reports.count();) {
        if (host.reports[i].kind == ReportKind_Renewed) {
            renewals.push(static_cast<Report&&>(host.reports[i]));
            host.reports.erase(i);
            continue;
        }
        ++i;
    }
    prMutexUnlock(&host.mutex);
    for (const Report& reported : renewals)
        keepRenewed(host, reported);
}

// Handles an event of the settings form's sign-in, on the loop, ending the sign-in once it has tokens or has failed.
void signInEvent(void* PR_NULLABLE context, const PrOauthEvent* event) {
    Host& host = *static_cast<Host*>(context);
    Report reported{
        .kind = ReportKind_SignIn,
        .signIn = {
            .serial = host.signInSerial,
            .kind = event->kind,
            .userCode = event->userCode,
            .verificationUri = event->verificationUri,
            .refreshToken = String(event->refreshToken),
            .description = event->description,
        },
    };
    // Once the code is shown, the exchange waits for the user by itself; any other event ends it.
    if (event->kind != PrOauthEventKind_Code) {
        prOauthExchangeDestroy(host.signIn);
        host.signIn = nullptr;
    }
    hostReport(host, static_cast<Report&&>(reported));
}

void endSignIn(void* PR_NULLABLE context) {
    Host& host = *static_cast<Host*>(context);
    prOauthExchangeDestroy(host.signIn);
    host.signIn = nullptr;
}

} // namespace

void hostInit(Host& host) {
    prMutexInit(&host.mutex);
    Courier& c = *host.courier;
    c.keepSecret = [&host](PrStringView credential, PrStringView secret) {
        return hostKeepSecret(host, credential, secret);
    };
    c.forgetSecret = [&host](PrStringView credential) { return hostForgetSecret(host, credential); };
    c.beginSignIn = [&host](const SignIn& signIn, uint32_t serial) { hostBeginSignIn(host, signIn, serial); };
    c.cancelSignIn = [&host] { hostCancelSignIn(host); };
    c.startAccount = [&host](PrMailAccountId account) { hostStartAccount(host, account); };
    c.stopAccount = [&host](PrMailAccountId account) { hostStopAccount(host, account); };
}

void hostReset(Host& host) {
    PR_ASSERT(host.sessions.isEmpty());
    prMutexReset(&host.mutex);
}

void hostReport(Host& host, Report&& reported) {
    prMutexLock(&host.mutex);
    host.reports.push(static_cast<Report&&>(reported));
    prMutexUnlock(&host.mutex);
    if (host.wake)
        host.wake();
}

void hostTakeReports(Host& host) {
    Courier& c = *host.courier;
    prMutexLock(&host.mutex);
    Array<Report> reports = static_cast<Array<Report>&&>(host.reports);
    host.reports = Array<Report>();
    prMutexUnlock(&host.mutex);
    for (const Report& reported : reports) {
        switch (reported.kind) {
            case ReportKind_Mail: {
                // An event of a session that has since stopped is applied as such, though the account has no session
                // now, as while the store is repaired, unless the account is gone.
                HostSession* session = findSession(host, reported.notice.account);
                if (session != nullptr && session->serial == reported.session)
                    applyMailEvent(c, reported.notice);
                else if (findAccount(c.profile, reported.notice.account) != nullptr)
                    applyStoppedMailEvent(c, reported.notice);
                break;
            }
            case ReportKind_SignIn:
                applySignIn(c, reported.signIn);
                break;
            case ReportKind_SenderImages:
                applySenderImages(c);
                break;
            case ReportKind_SenderProgress:
                c.sendersWaiting = reported.waiting;
                c.sendersLookedUp = reported.running;
                break;
            case ReportKind_Listing:
                takeListing(c);
                break;
            case ReportKind_Renewed:
                keepRenewed(host, reported);
                break;
            case ReportKind_Repaired:
                applyRepair(c, reported.status, reported.repair);
                break;
        }
    }
}

bool hostKeepSecret(Host& host, PrStringView credential, PrStringView secret) {
    return host.credentials != nullptr && prCredentialStoreWrite(host.credentials, credential, secret) == PrStatus_Ok;
}

PrStatus hostReadSecret(Host& host, PrStringView credential, String* secret) {
    if (host.credentials == nullptr)
        return PrStatus_NotSupported;
    PrTextBuffer bytes = {};
    PrStatus status = prCredentialStoreRead(host.credentials, credential, &bytes);
    secret->assign(prTextBufferView(&bytes));
    prTextBufferReset(&bytes);
    return status;
}

bool hostForgetSecret(Host& host, PrStringView credential) {
    // No credential store holds no secret.
    if (host.credentials == nullptr)
        return true;
    PrStatus status = prCredentialStoreRemove(host.credentials, credential);
    return status == PrStatus_Ok || status == PrStatus_NotFound;
}

void hostStartAccount(Host& host, PrMailAccountId account) {
    Courier& c = *host.courier;
    const Account* record = findAccount(c.profile, account);
    if (record == nullptr)
        return;
    String stored;
    PrStatus status = hostReadSecret(host, record->credential, &stored);
    const SignIn& signIn = record->signIn;
    // A secret kept for the account's other way of signing in is none for this one.
    PrStringView kept{};
    bool ofKind = status == PrStatus_Ok && secretFor(stored.view(), signIn.by, &kept);
    if (!ofKind) {
        MailNotice refused{.account = account, .state = PrMailState_Refused};
        if (status == PrStatus_Ok)
            refused.text = "the kept secret is for another way of signing in; sign in again in Settings";
        else if (status == PrStatus_NotFound && signIn.by == PrMailSignIn_Token)
            refused.text = "the account is not signed in to Microsoft; sign in in Settings";
        else if (status == PrStatus_NotFound)
            refused.text = "no password is kept; enter it in Settings";
        else
            refused.text = format("the credential store would not read the secret: {}", prStatusName(status));
        applyMailEvent(c, refused);
        return;
    }
    HostSession* session = new HostSession;
    session->host = &host;
    session->account = account;
    session->serial = ++host.sessionSerial;
    session->record = *record;
    session->by = signIn.by;
    if (signIn.by == PrMailSignIn_Token)
        session->provider = microsoftProvider(signIn);
    session->secret = String(kept);
    // What an earlier session reported, such as a refusal of a secret that the user has since replaced, no longer
    // holds.
    applyMailEvent(c, MailNotice{.account = account, .state = PrMailState_Connecting});
    host.sessions.push(session);
    prNetPostBlocking(host.net, startSession, session);
    // The session takes requests from this thread as soon as it exists.
    setAccountSession(c, account, session->mail);
}

void hostStopAccount(Host& host, PrMailAccountId account) {
    HostSession* session = findSession(host, account);
    if (session == nullptr)
        return;
    setAccountSession(*host.courier, account, nullptr);
    prNetPostBlocking(host.net, stopSession, session);
    host.sessions.removeFirst(session);
    delete session;
    // A renewal that the session reported just before it stopped is kept, as at quit, before anything reads the secret.
    keepRenewals(host);
}

void hostStopAccounts(Host& host) {
    while (!host.sessions.isEmpty())
        hostStopAccount(host, host.sessions.last()->account);
}

void hostResume(Host& host) {
    for (HostSession* session : host.sessions) {
        prNetPost(host.net, [](void* PR_NULLABLE context) {
            HostSession& resumed = sessionOf(context);
            if (resumed.mail != nullptr)
                prMailSessionResume(resumed.mail);
        }, session);
    }
}

void hostResumeAccount(Host& host, PrMailAccountId account) {
    for (HostSession* session : host.sessions) {
        if (session->account != account)
            continue;
        prNetPost(host.net, [](void* PR_NULLABLE context) {
            HostSession& resumed = sessionOf(context);
            if (resumed.mail != nullptr)
                prMailSessionResume(resumed.mail);
        }, session);
    }
}

void hostBeginSignIn(Host& host, const SignIn& signIn, uint32_t serial) {
    prNetPostBlocking(host.net, endSignIn, &host);
    // The exchange copies the provider as it begins.
    MicrosoftProvider microsoft = microsoftProvider(signIn);
    auto begin = [&host, &microsoft, serial] {
        host.signInSerial = serial;
        PrOauthProvider provider = microsoft.provider();
        if (host.http == nullptr ||
                prOauthExchangeBeginSignIn(host.http, &provider, signInEvent, &host, &host.signIn) != PrStatus_Ok) {
            PrOauthEvent failed{.kind = PrOauthEventKind_Failed, .description = "Microsoft could not be reached"};
            signInEvent(&host, &failed);
        }
    };
    prNetPostBlocking(host.net, PR_SCOPED_CALLBACK(begin));
}

void hostCancelSignIn(Host& host) {
    prNetPostBlocking(host.net, endSignIn, &host);
}

} // namespace courier

PR_ASSUME_NONNULL_END
