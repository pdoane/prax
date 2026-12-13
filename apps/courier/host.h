// Courier's host for its accounts: the session of each account, which runs on the network's loop, the credential store
// that keeps the accounts' secrets, the settings form's sign-in, and the reports that the loop and the task pool send
// to the window's thread, which applies them to its Courier (hostTakeReports).
//
// The owner supplies what reaches outside the process: the network, its HTTP client for sign-ins, the credential store,
// how a session connects to its servers, and how the window's thread is woken for reports. Every function here runs on
// the window's thread, except hostReport, which any thread calls.

#pragma once

#include "pr/array.h"
#include "pr/credential.h"
#include "pr/function.h"
#include "pr/http.h"
#include "pr/mail_session.h"
#include "pr/mail_store.h"
#include "pr/mutex.h"
#include "pr/net.h"
#include "pr/oauth.h"
#include "pr/string.h"
#include "pr/tls.h"

#include "apps/courier/account.h"
#include "apps/courier/courier.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

// The kinds of report to the window, from the network's loop or the task pool.
enum {
    ReportKind_Mail,
    ReportKind_SignIn,
    ReportKind_SenderImages,
    ReportKind_SenderProgress,
    ReportKind_Listing,
    ReportKind_Renewed,
    ReportKind_Repaired,
};
typedef uint8_t ReportKind;

// A report to the window, from the network's loop or the task pool. Which fields are set depends on the kind.
struct Report {
    ReportKind kind = ReportKind_Mail;
    MailNotice notice;
    String error;
    SignInNotice signIn;
    PrMailAccountId account = 0;

    // Mail: the serial of the session that reported. A renewal is kept whichever session reported it.
    uint64_t session = 0;

    // Renewed: the refresh token that the provider gave in place of `replaced`, the one that the session used, to keep
    // for the account.
    String secret;
    String replaced;

    // SenderProgress: senders waiting for the next batch, and lookups running.
    uint32_t waiting = 0;
    uint32_t running = 0;

    // Repaired: what the repair of the store returned, and what it lost.
    PrStatus status = PrStatus_Ok;
    PrMailStoreRepair repair{};
};

// An account's session (pr/mail_session.h), which runs on the network's loop.
struct HostSession;

// The host. The owner sets the fields of its first part, the store before it starts an account, and the rest before any
// session runs.
struct Host {
    Courier* courier = nullptr;
    PrNet* net = nullptr;
    PrHttp* PR_NULLABLE http = nullptr;                // for sign-ins and renewals with Microsoft, on the loop
    PrMailStore* PR_NULLABLE store = nullptr;
    PrCredentialStore* PR_NULLABLE credentials = nullptr;  // none fails every read and write of a secret

    // Returns a stream to `host` at `port` for a session of the account at `address` with `account`, to its `server`,
    // after running `prelude` if there is one, as for STARTTLS, or null on failure. Runs on the loop. The prelude is
    // the stream's, or is released if there is none.
    Function<PrNetStream*(PrMailAccountId account, PrStringView address, PrMailSessionServer server, PrStringView host,
        uint16_t port, PrTlsPrelude prelude)> connect;

    // Wakes the window's thread, which then calls hostTakeReports. Any thread calls it.
    Function<void()> wake;

    // The host's own.
    PrOauthExchange* PR_NULLABLE signIn = nullptr;     // the settings form's sign-in, on the loop
    uint32_t signInSerial = 0;                         // the serial of the running sign-in, on the loop
    Array<HostSession*> sessions;
    uint64_t sessionSerial = 0;                        // the serial of the latest session made

    PrMutex mutex{};                                   // guards `reports`
    Array<Report> reports;                             // those that the window has not yet taken
};

// Readies the host's mutex, and has its Courier keep and forget secrets, sign in, and start and stop accounts through
// it. hostReset undoes it, once no session runs.
void hostInit(Host& host);
void hostReset(Host& host);

// Queues `reported` for the window, and wakes it. Any thread calls it.
void hostReport(Host& host, Report&& reported);

// Applies the reports since the last call to the Courier.
void hostTakeReports(Host& host);

// Stores `secret` under `credential`. Returns false if the credential store did not keep it.
bool hostKeepSecret(Host& host, PrStringView credential, PrStringView secret);

// Reads the secret under `credential` into `*secret`. Returns NotFound if there is none, NotSupported if there is no
// credential store, and what the store returned on any other failure.
PrStatus hostReadSecret(Host& host, PrStringView credential, String* secret);

// Removes the secret under `credential`. Returns false if the credential store holds it still; with no credential
// store, none holds it.
bool hostForgetSecret(Host& host, PrStringView credential);

// Starts `account`'s session from its record in the profile, with its secret from the credential store: its password,
// or a Microsoft account's refresh token. An account without a secret of its way of signing in does not start, and
// shows why. A refresh token that Microsoft issues in place of the account's goes to the credential store, as long as
// it holds the one replaced.
void hostStartAccount(Host& host, PrMailAccountId account);

// Stops `account`'s session, if it has one, keeping a renewal that it reported, and stops each session in turn.
void hostStopAccount(Host& host, PrMailAccountId account);
void hostStopAccounts(Host& host);

// Reconnects every session, as after the computer wakes from sleep, or `account`'s, as the user asks
// (prMailSessionResume).
void hostResume(Host& host);
void hostResumeAccount(Host& host, PrMailAccountId account);

// Starts the settings form's sign-in for `signIn`, ending any running one, and ends it. Its reports carry `serial`.
void hostBeginSignIn(Host& host, const SignIn& signIn, uint32_t serial);
void hostCancelSignIn(Host& host);

} // namespace courier

PR_ASSUME_NONNULL_END
