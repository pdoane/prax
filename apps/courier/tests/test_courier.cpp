// Tests Courier's accounts, drafts and sending, and its interface over a store that an engine syncs with an IMAP server
// that the test simulates.

#include "pr/app_backend.h"
#include "pr/app_host.h"
#include "pr/app_keymap.h"
#include "pr/array.h"
#include "pr/command.h"
#include "pr/credential_backend.h"
#include "pr/css.h"
#include "pr/dom.h"
#include "pr/fetch_intercept.h"
#include "pr/file.h"
#include "pr/html.h"
#include "pr/image_svg.h"
#include "pr/image_texture_source.h"
#include "pr/imap_response.h"
#include "pr/integer.h"
#include "pr/mail_provider.h"
#include "pr/mail_session.h"
#include "pr/mail_store.h"
#include "pr/net_null.h"
#include "pr/sort.h"
#include "pr/storage_memory.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/task_select.h"
#include "pr/text_edit.h"
#include "pr/text_editor.h"
#include "pr/text_font.h"
#include "pr/thread.h"
#include "pr/time.h"
#include "pr/ui.h"

#include "apps/courier/account.h"
#include "apps/courier/compose.h"
#include "apps/courier/courier.h"
#include "apps/courier/drafts.h"
#include "apps/courier/format.h"
#include "apps/courier/host.h"
#include "apps/courier/message_list.h"
#include "apps/courier/problems.h"
#include "apps/courier/reader.h"
#include "apps/courier/settings.h"
#include "apps/courier/sidebar.h"
#include "apps/courier/tests/courier_fixture.h"
#include "apps/courier/trace.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/harness_textures.h"
#include "tools/harness/kit_fixture.h"
#include "tools/harness/simulated_disk.h"

#include "tools/harness/test.h"

using namespace courier;
using namespace harness;

TEST_CASE("the settings keep an account being added when they open again, with no account shown") {
    Window w("settings-none");
    showAccount(w.c, 0);
    REQUIRE(w.c.account == 0);
    editAccount(w.c, 0);
    w.c.accountForm.address = "new@example.com";
    w.c.settingsRequested = false;
    openSettings(w.c);
    CHECK(w.c.settingsRequested);
    CHECK(w.c.accountForm.address == "new@example.com");
}

TEST_CASE("the reader lists as attachments the parts with a file's name, inline or not, but not the bodies") {
    const char* photos = "From: Ann <ann@example.com>\r\n"
        "Subject: Photos\r\n"
        "Content-Type: multipart/mixed; boundary=b\r\n"
        "\r\n"
        "--b\r\n"
        "Content-Type: text/plain; name=body.txt\r\n"
        "Content-Disposition: inline; filename=body.txt\r\n\r\n"
        "Hello\r\n"
        "--b\r\n"
        "Content-Type: image/png\r\n"
        "Content-Disposition: inline; filename=photo.png\r\n\r\n"
        "PNG\r\n"
        "--b\r\n"
        "Content-Type: application/pdf; name=plan.pdf\r\n\r\n"
        "PDF\r\n"
        "--b\r\n"
        "Content-Type: message/rfc822\r\n"
        "Content-Disposition: attachment\r\n\r\n"
        "Subject: inner\r\n"
        "Content-Type: multipart/mixed; boundary=c\r\n\r\n"
        "--c\r\n"
        "Content-Type: image/gif\r\n"
        "Content-Disposition: attachment; filename=inner.gif\r\n\r\n"
        "GIF\r\n"
        "--c--\r\n"
        "--b--\r\n";
    Window w("inline-named");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 9, "Photos", 1, photos);
    w.connect();
    REQUIRE(w.c.reading.loaded);
    Array<String> names;
    const PrMimePart* parts = prMimeMessageParts(w.c.reading.message);
    for (uint32_t index : w.c.reading.attachments)
        names.push(parts[index].filename.isEmpty() ? String(parts[index].type) : String(parts[index].filename));
    REQUIRE(names.count() == 3);
    CHECK(names[0] == "photo.png");
    CHECK(names[1] == "plan.pdf");
    CHECK(names[2] == "message/rfc822");
    CHECK(w.c.reading.text == "Hello");
}

TEST_CASE("a connection's trace is named within its directory, whatever the account's address holds") {
    CHECK(traceFileName("ann@example.com-account1-imap") == "ann@example.com-account1-imap");
    CHECK(traceFileName("../../a/b@x-account2-smtp") == ".._.._a_b@x-account2-smtp");
    CHECK(traceFileName("C:\\a b") == "C__a_b");
    CHECK(traceFileName("..") == ".._");
    CHECK(traceFileName("") == "_");
}

TEST_CASE("a link that the system cannot open is a problem that the user sees") {
    Window w("open-link");
    struct FakeApp {
        PrApp app{};
        String opened;
    } fake;
    fake.app.openUrlFn = [](PrApp* app, PrStringView url) -> PrStatus {
        reinterpret_cast<FakeApp*>(app)->opened = url;
        return prStringStartsWith(url, "https:") ? PrStatus_Ok : PrStatus_Io;
    };
    w.c.app = &fake.app;
    uint32_t problems = w.c.problems.count();
    openLink(w.c, "https://example.com/");
    CHECK(fake.opened == "https://example.com/");
    CHECK(w.c.problems.count() == problems);
    openLink(w.c, "unknown:thing");
    CHECK(fake.opened == "unknown:thing");
    REQUIRE(w.c.problems.count() == problems + 1);
    CHECK(w.c.problems.last().what == "opening unknown:thing");
    w.c.app = nullptr;
}

TEST_CASE("the settings add an account, keep its password, edit it, and remove it with its mail") {
    Window w("settings");
    PrMailAccountId first = w.c.account;
    w.addFolder("INBOX");
    w.addMessage("INBOX", 1, "kept", 1, kMessage);
    w.connect();
    REQUIRE(w.c.messageCount == 1);
    SecretStore secretStore;
    secretStore.attach(w.c);
    Array<String> events;
    w.c.startAccount = [&](PrMailAccountId account) { events.push(format("start {}", account)); };
    w.c.stopAccount = [&](PrMailAccountId account) { events.push(format("stop {}", account)); };

    // A new account needs an address, a server, valid ports and a password.
    editAccount(w.c, 0);
    CHECK(w.c.settingsRequested);
    CHECK(w.c.accountForm.imapPort.isEmpty());
    CHECK(formDefaults(w.c.accountForm).imapPort == 993);
    w.c.accountForm.address = "ann.example.org";
    CHECK(!saveAccount(w.c));
    CHECK(w.c.accountForm.error == "The address needs an @.");
    w.c.accountForm.address = "ann@example.org";
    CHECK(!saveAccount(w.c));
    CHECK(w.c.accountForm.error == "The IMAP server is missing.");
    w.c.accountForm.imapHost = "imap.example.org";
    w.c.accountForm.imapPort = "99999";
    CHECK(!saveAccount(w.c));
    CHECK(w.c.accountForm.error == "The IMAP port is not a port.");
    w.c.accountForm.imapPort = " 993 ";
    CHECK(!saveAccount(w.c));
    CHECK(w.c.accountForm.error == "The password is missing.");
    CHECK(events.isEmpty());

    // Once saved, it uses the address as its username and the SMTP host derived from its IMAP host, and its engine
    // starts.
    w.c.accountForm.name = "Ann";
    w.c.accountForm.password.assign("secret");
    REQUIRE(saveAccount(w.c));
    PrMailAccountId added = w.c.accountForm.id;
    CHECK(added != first);
    CHECK(w.c.accountForm.password.isEmpty());
    REQUIRE(secretStore.secrets.count() == 1);
    CHECK(secretStore.at(credentialOf(w.c, added)) == "password:secret");
    REQUIRE(events.count() == 1);
    CHECK(events[0] == format("start {}", added));
    const Account* record = findAccount(w.c.profile, added);
    REQUIRE(record != nullptr);
    CHECK(record->username == "ann@example.org");
    CHECK(record->smtpHost == "smtp.example.org");
    CHECK(record->smtpPort == 465);
    CHECK(prStringStartsWith(record->credential.view(), format("test/account-{}.", added).view()));
    // The shown account does not change.
    CHECK(w.c.account == first);

    // An address at a provider that Courier knows takes the provider's servers, which the form shows as its defaults.
    editAccount(w.c, 0);
    w.c.accountForm.address = "bea@gmail.com";
    FormDefaults gmail = formDefaults(w.c.accountForm);
    CHECK(gmail.imapHost == "imap.gmail.com");
    CHECK(gmail.smtpHost == "smtp.gmail.com");
    CHECK(gmail.authServer == "mx.google.com");
    w.c.accountForm.password.assign("app password");
    REQUIRE(saveAccount(w.c));
    PrMailAccountId gmailAccount = w.c.accountForm.id;
    record = findAccount(w.c.profile, gmailAccount);
    REQUIRE(record != nullptr);
    CHECK(record->imapHost == "imap.gmail.com");
    CHECK(record->smtpHost == "smtp.gmail.com");
    CHECK(record->smtpPort == 465);
    CHECK(prMailTrustedAuthServer(record->authServer, record->imapHost) == "mx.google.com");
    w.c.accountForm.imapHost = "imap.example.org";
    CHECK(formDefaults(w.c.accountForm).authServer.isEmpty());
    // Its password belongs to that server, so the SMTP server is that server's, not Gmail's.
    CHECK(formDefaults(w.c.accountForm).smtpHost == "smtp.example.org");
    w.c.accountForm.imapHost = "";
    // Its form shows its servers as defaults again.
    editAccount(w.c, gmailAccount);
    CHECK(w.c.accountForm.smtpHost.isEmpty());
    CHECK(w.c.accountForm.smtpPort.isEmpty());
    removeAccount(w.c, gmailAccount);
    events.erase(1, events.count() - 1);

    // Editing restarts the engine, and keeps the password if the field is left empty.
    editAccount(w.c, added);
    CHECK(w.c.accountForm.username.isEmpty());
    CHECK(w.c.accountForm.smtpHost.isEmpty());
    w.c.accountForm.name = "Ann B";
    REQUIRE(saveAccount(w.c));
    CHECK(secretStore.secrets.count() == 1);
    CHECK(secretStore.at(credentialOf(w.c, added)) == "password:secret");
    REQUIRE(events.count() == 3);
    CHECK(events[1] == format("stop {}", added));
    CHECK(events[2] == format("start {}", added));

    // A password goes only to the servers that it was entered for, so new servers need it again.
    editAccount(w.c, added);
    w.c.accountForm.smtpHost = "out.example.org";
    CHECK(!saveAccount(w.c));
    CHECK(w.c.accountForm.error == "The servers changed: enter the password for them.");
    w.c.accountForm.password.assign("secret");
    String before = credentialOf(w.c, added);
    REQUIRE(saveAccount(w.c));
    CHECK(secretStore.at(credentialOf(w.c, added)) == "password:secret");
    record = findAccount(w.c.profile, added);
    REQUIRE(record != nullptr);
    CHECK(record->smtpHost == "out.example.org");
    // The password is kept under a new name, and the one for the old servers goes.
    CHECK(record->credential != before);
    CHECK(secretStore.secrets.count() == 1);

    // Another account with the same login, as for a second identity on one mailbox, keeps a secret of its own.
    editAccount(w.c, 0);
    w.c.accountForm.address = "ann@example.org";
    w.c.accountForm.imapHost = "imap.example.org";
    w.c.accountForm.password.assign("other");
    REQUIRE(saveAccount(w.c));
    PrMailAccountId twin = w.c.accountForm.id;
    CHECK(secretStore.at(credentialOf(w.c, twin)) == "password:other");
    CHECK(secretStore.at(credentialOf(w.c, added)) == "password:secret");
    removeAccount(w.c, twin);
    CHECK(secretStore.at(credentialOf(w.c, added)) == "password:secret");
    events.clear();

    // A new username keeps the secret where it is, under the account's own name.
    editAccount(w.c, added);
    w.c.accountForm.username = "ann";
    REQUIRE(saveAccount(w.c));
    CHECK(secretStore.secrets.count() == 1);
    CHECK(secretStore.at(credentialOf(w.c, added)) == "password:secret");

    // The servers trusted to check senders are saved as typed, and an empty field means the provider's default.
    editAccount(w.c, added);
    CHECK(w.c.accountForm.authServer.isEmpty());
    record = findAccount(w.c.profile, added);
    REQUIRE(record != nullptr);
    CHECK(prMailTrustedAuthServer(record->authServer, record->imapHost).isEmpty());
    w.c.accountForm.authServer = " example.org ";
    REQUIRE(saveAccount(w.c));
    record = findAccount(w.c.profile, added);
    REQUIRE(record != nullptr);
    CHECK(prMailTrustedAuthServer(record->authServer, record->imapHost) == "example.org");
    editAccount(w.c, added);
    CHECK(w.c.accountForm.authServer == "example.org");

    // An account that changes how it signs in needs the new way's secret: its password is no refresh token.
    editAccount(w.c, added);
    w.c.accountForm.signIn.by = PrMailSignIn_Token;
    w.c.accountForm.signIn.clientId = "client-1";
    w.c.accountForm.signIn.tenant = "example.org";
    // A token goes only to the servers of the provider that issues it.
    CHECK(!saveAccount(w.c));
    CHECK(w.c.accountForm.error == "A Microsoft sign-in connects only to Microsoft's servers.");
    w.c.accountForm.imapHost.clear();
    w.c.accountForm.smtpHost.clear();
    CHECK(!saveAccount(w.c));
    CHECK(w.c.accountForm.error == "Sign in with Microsoft first.");
    CHECK(secretStore.at(credentialOf(w.c, added)) == "password:secret");

    // Removing the shown account stops its engine, drops its mail, and shows the other account.
    putSubmission(w.store, first, "m1@example.com");
    putSubmission(w.store, added, "m2@example.com");
    removeAccount(w.c, first);
    CHECK(events.last() == format("stop {}", first));
    CHECK(w.c.account == added);
    CHECK(w.c.accountForm.id == added);
    CHECK(w.c.profile.accounts.count() == 1);
    CHECK(w.queued(first).isEmpty());
    CHECK(w.queued(added).count() == 1);
    PrMailView* view = prMailStoreView(w.store);
    CHECK(prMailViewFolderCount(view, first) == 0);
    CHECK(prMailViewMessageCount(view, first, "INBOX") == 0);
    prMailViewRelease(view);
    // Removing an account forgets its secret, and says so if the credential store keeps it.
    secretStore.holds = true;
    uint32_t problems = w.c.problems.count();
    String credential = credentialOf(w.c, added);
    removeAccount(w.c, added);
    REQUIRE(w.c.problems.count() == problems + 1);
    CHECK(prStringContains(w.c.problems.last().text.view(), format("\"{}\"", credential)));
    CHECK(secretStore.secrets.count() == 1);
    CHECK(w.queued(added).isEmpty());
    CHECK(w.c.account == 0);
    CHECK(statusLine(w.c) == "no account: add one in Settings");
}

// A credential store that the test reads, in place of the platform's, which fails as `fails` says.
struct FakeCredentials {
    PrCredentialStore base{
        .destroyFn = [](PrCredentialStore*) {},
        .readFn = [](PrCredentialStore* store, PrStringView account, PrTextBuffer* out) -> PrStatus {
            FakeCredentials& fake = *reinterpret_cast<FakeCredentials*>(store);
            if (fake.fails != PrStatus_Ok)
                return fake.fails;
            const String* found = fake.secrets.get(account);
            if (found == nullptr)
                return PrStatus_NotFound;
            prTextBufferAppend(out, found->view());
            return PrStatus_Ok;
        },
        .writeFn = [](PrCredentialStore* store, PrStringView account, PrStringView secret) -> PrStatus {
            FakeCredentials& fake = *reinterpret_cast<FakeCredentials*>(store);
            if (fake.refusesWrites)
                return PrStatus_NotAllowed;
            if (fake.fails != PrStatus_Ok)
                return fake.fails;
            fake.secrets.set(account, String(secret));
            return PrStatus_Ok;
        },
        .removeFn = [](PrCredentialStore* store, PrStringView account) -> PrStatus {
            FakeCredentials& fake = *reinterpret_cast<FakeCredentials*>(store);
            if (fake.fails != PrStatus_Ok)
                return fake.fails;
            if (!fake.secrets.erase(account))
                return PrStatus_NotFound;
            return PrStatus_Ok;
        },
    };
    Map<String, String> secrets;
    PrStatus fails = PrStatus_Ok;   // what every call returns, if not Ok
    bool refusesWrites = false;     // writes alone fail, as when the user denies a change

    // Returns the secret under `credential`, or the empty string if there is none.
    String at(PrStringView credential) const {
        const String* found = secrets.get(credential);
        return found != nullptr ? *found : String();
    }
};

// A host over the window's Courier, store and network, whose sessions connect to nothing.
struct Hosted {
    Window& w;
    FakeCredentials credentials;
    Host host;

    explicit Hosted(Window& window) : w(window) {
        host.courier = &w.c;
        host.net = w.net;
        host.store = w.store;
        host.credentials = &credentials.base;
        hostInit(host);
    }

    ~Hosted() {
        hostStopAccounts(host);
        hostTakeReports(host);
        hostReset(host);
    }

    Hosted(const Hosted&) = delete;
    Hosted& operator=(const Hosted&) = delete;

    // Returns the credential name of the window's account.
    String credential() const { return credentialOf(w.c, w.c.account); }

    // Sets the window's account to sign in `by`.
    void signInBy(PrMailSignIn by) {
        for (Account& account : w.c.profile.accounts) {
            if (account.id == w.c.account)
                account.signIn.by = by;
        }
    }
};

TEST_CASE("the host starts an account only with a secret of its way of signing in, and says why not") {
    Window w("host-secrets");
    Hosted h(w);
    PrMailAccountId account = w.c.account;
    // No secret is kept.
    hostStartAccount(h.host, account);
    CHECK(h.host.sessions.isEmpty());
    CHECK(statusLine(w.c) == "signing in failed: no password is kept; enter it in Settings");
    h.signInBy(PrMailSignIn_Token);
    hostStartAccount(h.host, account);
    CHECK(statusLine(w.c) == "signing in failed: the account is not signed in to Microsoft; sign in in Settings");
    // The kept secret is a password, which a Microsoft sign-in does not use.
    h.credentials.secrets.set(h.credential().view(), storedSecret(PrMailSignIn_Password, "secret"));
    hostStartAccount(h.host, account);
    CHECK(statusLine(w.c) ==
        "signing in failed: the kept secret is for another way of signing in; sign in again in Settings");
    // The credential store does not read.
    h.signInBy(PrMailSignIn_Password);
    h.credentials.fails = PrStatus_NotAllowed;
    hostStartAccount(h.host, account);
    CHECK(statusLine(w.c) == format("signing in failed: the credential store would not read the secret: {}",
        prStatusName(PrStatus_NotAllowed)));
    CHECK(h.host.sessions.isEmpty());
    // With its password, the account starts connecting.
    h.credentials.fails = PrStatus_Ok;
    hostStartAccount(h.host, account);
    CHECK(h.host.sessions.count() == 1);
    CHECK(statusLine(w.c) == "connecting");
}

TEST_CASE("the host applies its sessions' reports, and only the failures and changes of one since stopped") {
    Window w("host-reports");
    Hosted h(w);
    PrMailAccountId account = w.c.account;
    h.credentials.secrets.set(h.credential().view(), storedSecret(PrMailSignIn_Password, "secret"));
    hostStartAccount(h.host, account);
    uint64_t first = h.host.sessionSerial;
    prNetNullRun(w.net);
    hostTakeReports(h.host);
    // The account restarts, as with new settings: what the first session reports after says nothing of it.
    hostStopAccount(h.host, account);
    hostStartAccount(h.host, account);
    uint64_t second = h.host.sessionSerial;
    REQUIRE(second != first);
    hostTakeReports(h.host);
    String shown = statusLine(w.c);
    MailNotice refused{.account = account, .state = PrMailState_Refused, .text = "old"};
    hostReport(h.host, Report{.notice = refused, .session = first});
    hostTakeReports(h.host);
    CHECK(statusLine(w.c) == shown);
    refused.text = "new";
    hostReport(h.host, Report{.notice = refused, .session = second});
    hostTakeReports(h.host);
    CHECK(statusLine(w.c) == "signing in failed: new");
    REQUIRE(w.c.sessions.get(account) != nullptr);
    // A draft that the first session's server refused to save is the user's all the same, and is told.
    MailNotice change{
        .account = account,
        .kind = PrMailEventKind_Finished,
        .status = PrStatus_Io,
        .folder = "Drafts",
        .work = PrMailWork_Append,
    };
    change.text = "NO [CANNOT] not allowed";
    uint32_t problems = w.c.problems.count();
    hostReport(h.host, Report{.notice = change, .session = first});
    hostTakeReports(h.host);
    REQUIRE(w.c.problems.count() == problems + 1);
    CHECK(w.c.problems.last().text == change.text);
    // So is its work that failed, though its operation names none of the second session's.
    MailNotice failed{
        .account = account,
        .kind = PrMailEventKind_Finished,
        .status = PrStatus_Io,
        .text = "the connection was lost",
        .folder = "INBOX",
        .operation = w.c.syncing,
        .work = PrMailWork_Sync,
    };
    uint64_t syncing = w.c.syncing;
    hostReport(h.host, Report{.notice = failed, .session = first});
    hostTakeReports(h.host);
    REQUIRE(w.c.problems.count() == problems + 2);
    CHECK(w.c.problems.last().text == failed.text);
    CHECK(w.c.syncing == syncing);
    // What it wrote to the store shows.
    w.c.stale = false;
    hostReport(h.host, Report{.notice = MailNotice{.account = account, .kind = PrMailEventKind_Messages}, .session = first});
    hostTakeReports(h.host);
    CHECK(w.c.stale);
    // A refusal that the second session reported before every session stopped, as for a repair of the store, is told
    // though the account has no session now.
    hostReport(h.host, Report{.notice = change, .session = second});
    hostStopAccounts(h.host);
    hostTakeReports(h.host);
    REQUIRE(w.c.problems.count() == problems + 3);
    CHECK(w.c.problems.last().text == change.text);
}

TEST_CASE("the host keeps a renewed sign-in only in place of the one it renewed, and says when it cannot") {
    Window w("host-renewals");
    Hosted h(w);
    PrMailAccountId account = w.c.account;
    h.signInBy(PrMailSignIn_Token);
    String credential = h.credential();
    h.credentials.secrets.set(credential.view(), storedSecret(PrMailSignIn_Token, "first"));
    auto renew = [&](PrStringView replaced, PrStringView secret) {
        hostReport(h.host, Report{
            .kind = ReportKind_Renewed,
            .account = account,
            .secret = String(secret),
            .replaced = String(replaced),
        });
    };
    renew("first", "second");
    hostTakeReports(h.host);
    CHECK(h.credentials.at(credential.view()) == storedSecret(PrMailSignIn_Token, "second"));
    // A renewal of a token that the user has since replaced, by signing in again, does not undo the new sign-in.
    renew("first", "third");
    hostTakeReports(h.host);
    CHECK(h.credentials.at(credential.view()) == storedSecret(PrMailSignIn_Token, "second"));
    // A credential store that does not keep the renewal leaves the account to sign in again, which the user is told.
    h.credentials.refusesWrites = true;
    uint32_t problems = w.c.problems.count();
    renew("second", "fourth");
    hostTakeReports(h.host);
    REQUIRE(w.c.problems.count() == problems + 1);
    CHECK(w.c.problems.last().what == "keeping the account's sign-in");
    h.credentials.refusesWrites = false;
    // So does one that does not read the token that the renewal replaces.
    h.credentials.fails = PrStatus_NotAllowed;
    renew("second", "fourth");
    hostTakeReports(h.host);
    REQUIRE(w.c.problems.count() == problems + 2);
    CHECK(w.c.problems.last().what == "keeping the account's sign-in");
    h.credentials.fails = PrStatus_Ok;
    CHECK(h.credentials.at(credential.view()) == storedSecret(PrMailSignIn_Token, "second"));
    // A renewal that the session reported as it stopped is kept with it, before the window takes its reports.
    hostStartAccount(h.host, account);
    REQUIRE(h.host.sessions.count() == 1);
    renew("second", "fifth");
    hostStopAccount(h.host, account);
    CHECK(h.credentials.at(credential.view()) == storedSecret(PrMailSignIn_Token, "fifth"));
}

TEST_CASE("the host keeps, reads and forgets secrets through its credential store, and fails without one") {
    Window w("host-store");
    Hosted h(w);
    CHECK(hostKeepSecret(h.host, "a", "one"));
    String secret;
    CHECK(hostReadSecret(h.host, "a", &secret) == PrStatus_Ok);
    CHECK(secret == "one");
    CHECK(hostForgetSecret(h.host, "a"));
    // A secret that is already gone is forgotten; one that the store keeps is not.
    CHECK(hostForgetSecret(h.host, "a"));
    CHECK(hostReadSecret(h.host, "a", &secret) == PrStatus_NotFound);
    CHECK(hostKeepSecret(h.host, "b", "two"));
    h.credentials.fails = PrStatus_Io;
    CHECK(!hostForgetSecret(h.host, "b"));
    CHECK(!hostKeepSecret(h.host, "c", "three"));
    h.credentials.fails = PrStatus_Ok;
    // The Courier keeps and forgets secrets through the host.
    CHECK(w.c.keepSecret("d", "four"));
    CHECK(h.credentials.at("d") == "four");
    CHECK(w.c.forgetSecret("d"));
    CHECK(h.credentials.at("d").isEmpty());
    h.host.credentials = nullptr;
    CHECK(!hostKeepSecret(h.host, "e", "five"));
    CHECK(hostReadSecret(h.host, "e", &secret) == PrStatus_NotSupported);
    CHECK(hostForgetSecret(h.host, "e"));
}

TEST_CASE("Courier shows the first message of a folder as it first fills, and leaves mail that arrives later unread") {
    Window w("arrival");
    w.addFolder("INBOX");
    w.connect();
    CHECK(w.c.folder == "INBOX");
    CHECK(w.c.messageCount == 0);
    CHECK(!w.c.loadingMessages);
    // New mail arrives in the open folder, as the server reports it.
    w.addMessage("INBOX", 12, "new", 3, kMessage);
    w.server.write("* 1 EXISTS\r\n");
    w.run();
    REQUIRE(w.c.messageCount == 1);
    CHECK(w.c.reading.uid == 0);
    CHECK(!w.seenAt(0));
    CHECK(!w.commanded("UID STORE 12 +FLAGS (\\Seen)"));
}

TEST_CASE("Courier opens the inbox, shows its newest message, and reads it once its bytes arrive") {
    Window w("inbox");
    w.addFolder("Archive");
    w.addFolder("Sent", "\\HasNoChildren \\Sent");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 10, "older", 1, kMessage, "\\Seen");
    w.addMessage("INBOX", 11, "Caf\xC3\xA9", 2, kMessage);
    w.connect();
    REQUIRE(w.c.folders.count() == 3);
    CHECK(w.c.folders[0].name == "INBOX");
    CHECK(w.c.folders[1].name == "Sent");
    CHECK(w.c.folders[2].name == "Archive");
    CHECK(w.c.folder == "INBOX");
    REQUIRE(w.c.messageCount == 2);
    CHECK(w.subjectAt(0) == "Caf\xC3\xA9");
    CHECK(w.subjectAt(1) == "older");
    CHECK(!w.c.loadingMessages);

    // The newest message is shown, and is marked read locally and on the server once its body arrives.
    CHECK(w.commanded("UID FETCH 11 BODY.PEEK[]"));
    CHECK(w.c.reading.uid == 11);
    CHECK(w.c.reading.loaded);
    CHECK(w.c.reading.from == "Ann <ann@example.com>");
    CHECK(w.c.reading.subject == "Caf\xC3\xA9");
    CHECK(w.c.reading.text == "Hello there.\r\n");
    CHECK(w.seenAt(0));
    CHECK(w.commanded("UID STORE 11 +FLAGS (\\Seen)"));
    CHECK(w.c.folders[0].unseen == 0);

    // The status line shows the engine's progress until the operation ends. Here the sync has ended.
    CHECK(statusLine(w.c) == "Inbox   2 messages");
    MailNotice progress{.account = w.c.account};
    progress.kind = PrMailEventKind_Progress;
    progress.operation = 77;
    progress.folder = "INBOX";
    progress.phase = PrMailPhase_Fetching;
    progress.done = 12300;
    progress.total = 98214;
    applyMailEvent(w.c, progress);
    CHECK(statusLine(w.c) == "Inbox   2 messages   Fetching Inbox  12,300 of 98,214 new");
    progress.phase = PrMailPhase_Checking;
    progress.done = 999;
    applyMailEvent(w.c, progress);
    CHECK(statusLine(w.c) == "Inbox   2 messages   Checking Inbox  999 of 98,214");
    MailNotice finished{.account = w.c.account};
    finished.kind = PrMailEventKind_Finished;
    finished.operation = 77;
    applyMailEvent(w.c, finished);
    CHECK(statusLine(w.c) == "Inbox   2 messages");

    // Showing the next message requests its body.
    showMessage(w.c, 1);
    w.run();
    CHECK(w.commanded("UID FETCH 10 BODY.PEEK[]"));
    CHECK(w.c.reading.uid == 10);
    CHECK(w.c.reading.loaded);
}

TEST_CASE("removing an account says how many of its messages have not reached the server, which are lost with it") {
    Window w("removal-text");
    PrMailAccountId account = w.c.account;
    readStore(w.c);
    String none = removalText(w.c, account);
    CHECK(prStringContains(none.view(), "deletes its mail on this computer"));
    CHECK(!prStringContains(none.view(), "lost"));
    putSubmission(w.store, account, "one@example.com");
    readStore(w.c);
    CHECK(prStringContains(removalText(w.c, account).view(), "A message of it"));
    putSubmission(w.store, account, "two@example.com");
    readStore(w.c);
    CHECK(prStringContains(removalText(w.c, account).view(), "2 messages of it"));
}

TEST_CASE("choosing the account that the settings edit already keeps what the user entered and signed in with") {
    Window w("settings-same-row");
    editAccount(w.c, w.c.account);
    w.c.accountForm.name = "Typed";
    w.c.accountForm.refreshToken.assign("token");
    chooseSettingsAccount(w.c, w.c.account);
    CHECK(w.c.accountForm.name == "Typed");
    CHECK(!w.c.accountForm.refreshToken.view().isEmpty());
    // So does choosing Add Account while the form holds a new account.
    editAccount(w.c, 0);
    w.c.accountForm.address = "new@example.com";
    chooseSettingsAccount(w.c, 0);
    CHECK(w.c.accountForm.address == "new@example.com");
    // Another account loads its own.
    chooseSettingsAccount(w.c, w.c.account);
    CHECK(w.c.accountForm.address == "user@example.com");
}

TEST_CASE("Courier's question before it closes keeps it open, or closes it, as the user chooses") {
    Window w("close-buttons");
    uint32_t quits = 0;
    w.c.quit = [&] { ++quits; };
    // A draft that cannot be saved, as no account is chosen for it, asks first.
    startDraft(w.c, PrMailCompose_New);
    REQUIRE(w.c.composing);
    w.c.draft.account = 0;
    w.f.frame();
    auto press = [&](PrStringView key) {
        CHECK(!closeRequested(w.c));
        w.f.frame();
        w.f.frame();
        PrLayoutNode button = w.f.find(prHashString(key, 0));
        REQUIRE(button != kPrLayoutNodeNone);
        prUiSetFocus(w.f.ui, button);
        w.f.frame();
        w.f.key(PrAppKey_Enter);
        w.f.frame();
    };
    // Keeping Courier open keeps the draft.
    press("close.keep");
    CHECK(quits == 0);
    CHECK(w.c.composing);
    // Closing anyway closes.
    press("close.lose");
    CHECK(quits == 1);
    CHECK(!w.c.composing);
}

TEST_CASE("Courier asks before it closes while files chosen for the draft are still being read") {
    Window w("close-attaching");
    w.addFolder("INBOX");
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    w.connect();
    startDraft(w.c, PrMailCompose_New);
    REQUIRE(w.c.composing);
    // The draft saves, but without the files, which closing would leave out.
    w.c.attaching = 1;
    CHECK(!closeRequested(w.c));
    CHECK(w.c.closingWhy == "The files chosen to attach to the draft are still being read, and closing Courier leaves "
        "them out of it. Close Courier anyway?");
    // Once they are read, Courier closes.
    w.c.attaching = 0;
    CHECK(closeRequested(w.c));
}

TEST_CASE("Courier asks before it closes with a draft that cannot be saved, and closes when it can be") {
    Window w("close-draft");
    uint32_t quits = 0;
    w.c.quit = [&] { ++quits; };
    // Without a draft, Courier closes at once.
    CHECK(closeRequested(w.c));
    // A draft with no account chosen has nowhere to be saved: closing asks first, without calling it a problem.
    startDraft(w.c, PrMailCompose_New);
    REQUIRE(w.c.composing);
    PrMailAccountId account = w.c.draft.account;
    w.c.draft.account = 0;
    w.f.frame();
    CHECK(!closeRequested(w.c));
    CHECK(w.c.closingWhy == "The draft cannot be saved: no account is chosen for it, and closing Courier loses it. Close "
        "Courier anyway?");
    CHECK(w.c.problems.isEmpty());
    w.f.frame();
    CHECK(quits == 0);
    CHECK(w.c.composing);
    // A failed send's status stays through an autosave that cannot save either.
    w.c.composeStatus = "the server refused the message";
    CHECK(!saveDraft(w.c, ProblemSource_Background));
    CHECK(w.c.composeStatus == "the server refused the message");
    // With its account chosen, its autosave holds it, though the account's folders are not listed yet, and Courier
    // closes.
    w.c.draft.account = account;
    CHECK(closeRequested(w.c));
    CHECK(autosavesOf(w) == 1);
}

TEST_CASE("Quit asks about a draft that cannot be saved, and not about a message being sent") {
    Window w("quit-draft");
    // Without a draft, a request to quit goes ahead.
    CHECK(closeRequested(w.c));
    // A draft that cannot be saved, as no account is chosen for it, keeps Quit from quitting until the user says so.
    startDraft(w.c, PrMailCompose_New);
    REQUIRE(w.c.composing);
    PrMailAccountId account = w.c.draft.account;
    w.c.draft.account = 0;
    w.f.frame();
    CHECK_FALSE(closeRequested(w.c));
    CHECK(w.c.closingRequested);
    // Sent, the message is the store's, which keeps it to send whether Courier is open or not.
    w.c.draft.account = account;
    w.c.draft.to = "ann@example.com";
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    CHECK(!w.c.composing);
    CHECK(closeRequested(w.c));
    // While the sender sends it, Courier closes all the same: the store keeps the message until the server confirms it,
    // and the next session sends it again if it never does.
    w.startSender();
    w.signInSmtp();
    CHECK(closeRequested(w.c));
    CHECK(w.queued(w.c.account).count() == 1);
}

TEST_CASE("the application's host serves Courier's commands beside its own, and Quit is the host's") {
    Window w("app-host");
    PrApp app{};
    PrAppHostDesc desc{.app = &app, .clock = &w.f.clock, .name = "courier", .commands = w.c.commands};
    PrAppHost* host = prAppHostCreate(&desc);
    REQUIRE(host != nullptr);
    CHECK(prCommandRegistryFind(w.c.commands, "app.quit") != kPrCommandMissing);
    CHECK(prCommandRegistryFind(w.c.commands, "message.new") != kPrCommandMissing);
    PrAppChord chord;
    CHECK(prAppKeymapChord(w.c.keymap, "app.quit", &chord));
    prAppHostDestroy(host);
    CHECK(prCommandRegistryFind(w.c.commands, "app.quit") == kPrCommandMissing);
}

TEST_CASE("Courier tells the user once of each failure that keeps the store from saving their changes") {
    Window w("store-status");
    w.f.frame();
    CHECK(w.c.storeStatus == PrStatus_Ok);
    CHECK(w.c.problems.isEmpty());
    // A failure is a problem, and opens the dialog at the next build.
    noteStoreStatus(w.c, PrStatus_Io);
    CHECK(w.c.storeStatusRequested);
    REQUIRE(w.c.problems.count() == 1);
    CHECK(w.c.problems[0].text == storeStatusText(PrStatus_Io));
    w.c.storeStatusRequested = false;
    // The same failure again tells nothing more; another one does.
    noteStoreStatus(w.c, PrStatus_Io);
    CHECK(!w.c.storeStatusRequested);
    CHECK(w.c.problems.count() == 1);
    noteStoreStatus(w.c, PrStatus_InvalidData);
    CHECK(w.c.storeStatusRequested);
    CHECK(w.c.problems.count() == 2);
    CHECK(storeStatusText(PrStatus_Io) != storeStatusText(PrStatus_InvalidData));
    // A store that is fine again, as one opened again is, has nothing to tell.
    w.f.frame();
    CHECK(w.c.storeStatus == PrStatus_Ok);
    CHECK(!w.c.storeStatusRequested);
}

TEST_CASE("Courier asks about an account that it keeps failing to reach once a few tries failed, once a run, and "
        "tries again at once when asked") {
    Window w("retry-connect");
    w.f.frame();
    Array<PrMailAccountId> tried;
    w.c.tryNow = [&](PrMailAccountId account) { tried.push(account); };
    // Each failure comes with the tries in a row so far (PrMailEvent::tries).
    uint32_t tries = 0;
    auto fail = [&] {
        MailNotice offline{.account = w.c.account, .kind = PrMailEventKind_State, .state = PrMailState_Offline};
        offline.text = "no route to host";
        offline.tries = ++tries;
        applyMailEvent(w.c, offline);
    };
    // A failure or two may pass by itself, so asks nothing.
    for (uint32_t i = 1; i < kAskAfterTries; ++i) {
        fail();
        CHECK(!w.c.retryRequested);
    }
    // The next asks, once for the run, however long it lasts.
    fail();
    CHECK(w.c.retryRequested);
    w.c.retryRequested = false;
    fail();
    CHECK(!w.c.retryRequested);
    // A loss that is no failure, as of a connection that had done its work, ends the run, and the next run asks again.
    MailNotice quiet{.account = w.c.account, .kind = PrMailEventKind_State, .state = PrMailState_Offline};
    quiet.text = "the server stopped answering";
    applyMailEvent(w.c, quiet);
    CHECK(w.c.retrying[0].connectTries == 0);
    tries = 0;
    for (uint32_t i = 1; i < kAskAfterTries; ++i)
        fail();
    CHECK(!w.c.retryRequested);
    fail();
    CHECK(w.c.retryRequested);
    // So does a count that starts again without a settled connection between, as after the owner reconnected.
    w.c.retryRequested = false;
    tries = 0;
    for (uint32_t i = 0; i < kAskAfterTries; ++i)
        fail();
    CHECK(w.c.retryRequested);
    // The dialog opens, and its Try Now has the account try at once, which starts the run afresh, and closes it.
    w.f.frame();
    w.f.frame();
    PrLayoutNode now = w.f.find(prHashString("retry.now", w.c.account));
    REQUIRE(now != kPrLayoutNodeNone);
    prUiSetFocus(w.f.ui, now);
    w.f.frame();
    w.f.key(PrAppKey_Enter);
    w.f.frame();
    w.f.frame();
    REQUIRE(tried.count() == 1);
    CHECK(tried[0] == w.c.account);
    CHECK(w.c.retrying[0].connectTries == 0);
    CHECK(w.f.find(prHashString("retry.now", w.c.account)) == kPrLayoutNodeNone);
}

TEST_CASE("Courier asks about messages that it keeps failing to send once a few tries failed, and lets the user edit "
        "or discard them") {
    Window w("retry-send");
    w.addFolder("INBOX");
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    w.connect();
    putSubmission(w.c.store, w.c.account, "m@example.com");
    uint64_t number = prHashString("m@example.com", 0);
    Array<PrMailAccountId> tried;
    w.c.tryNow = [&](PrMailAccountId account) { tried.push(account); };
    MailNotice deferred{
        .account = w.c.account,
        .kind = PrMailEventKind_Sent,
        .text = "451 try later",
        .messageId = "m@example.com",
        .outcome = PrMailSendOutcome_Deferred,
    };
    for (uint32_t i = 1; i <= kAskAfterTries; ++i) {
        deferred.tries = i;
        applySent(w.c, deferred);
        CHECK(w.c.retryRequested == (i == kAskAfterTries));
    }
    CHECK(w.c.retrying[0].sendTries == kAskAfterTries);
    // The dialog lists the message that waits, which the user discards.
    readStore(w.c);
    w.f.frame();
    w.f.frame();
    REQUIRE(w.f.find(messageKey("retry.edit", w.c.account, number)) != kPrLayoutNodeNone);
    PrLayoutNode discard = w.f.find(messageKey("retry.discard", w.c.account, number));
    REQUIRE(discard != kPrLayoutNodeNone);
    prUiSetFocus(w.f.ui, discard);
    w.f.frame();
    w.f.key(PrAppKey_Enter);
    w.f.frame();
    CHECK(w.queued(w.c.account).isEmpty());
    CHECK(tried.isEmpty());
}

TEST_CASE("Courier asks about sending once a run of failed tries, and again once a run ends and another begins") {
    Window w("retry-send-runs");
    MailNotice deferred{
        .account = w.c.account,
        .kind = PrMailEventKind_Sent,
        .text = "451 try later",
        .messageId = "1@example.com",
        .outcome = PrMailSendOutcome_Deferred,
    };
    // Asks once a run is long enough, and once a run: the tries after do not ask again.
    auto run = [&](uint32_t tries) {
        for (uint32_t i = 1; i <= tries; ++i) {
            CAPTURE(i);
            deferred.tries = i;
            applySent(w.c, deferred);
            CHECK(w.c.retryRequested == (i == kAskAfterTries));
            w.c.retryRequested = false;
        }
    };
    run(kAskAfterTries + 1);
    // A message that the server decides ends the run, whether it goes or is held, and the next asks again.
    MailNotice decided{.account = w.c.account, .kind = PrMailEventKind_Sent, .messageId = "2@example.com"};
    applySent(w.c, decided);
    CHECK(w.c.retrying[0].sendTries == 0);
    run(kAskAfterTries);
    decided.outcome = PrMailSendOutcome_Held;
    decided.text = "550 no";
    applySent(w.c, decided);
    CHECK(w.c.retrying[0].sendTries == 0);
    run(kAskAfterTries + 1);
    // So does a sender that counts from the first again, as once the computer wakes.
    run(kAskAfterTries);
}

TEST_CASE("Courier asks which profile to open, and opens the one that the user picks") {
    Window w("profile-choice");
    PrMailStore* store = w.c.store;
    w.c.store = nullptr;
    Array<String> started;
    w.c.startProfile = [&](PrStringView name) -> String {
        started.push(String(name));
        w.c.store = store;
        readStore(w.c);
        return String();
    };
    Array<String> names;
    names.push(String("Personal"));
    names.push(String("test"));
    askProfile(w.c, static_cast<Array<String>&&>(names), String());
    w.f.frame();
    CHECK(started.isEmpty());
    // The profiles' buttons come first, in their order.
    for (uint32_t i = 0; i < 2; ++i) {
        w.f.key(PrAppKey_Tab);
        w.f.frame();
    }
    w.f.key(PrAppKey_Enter);
    w.f.frame();
    REQUIRE(started.count() == 1);
    CHECK(started[0] == "test");
    CHECK(!w.c.choosingProfile);
    CHECK(w.c.profileChoices.isEmpty());
    CHECK(w.c.store == store);
    // A name that cannot name a profile opens none.
    chooseProfile(w.c, "a/b");
    CHECK(started.count() == 1);
}

TEST_CASE("Courier reopens the dialog of the store's failure from the status line, as long as the failure lasts") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    Window w("store-status-again", false, &disk);
    w.addFolder("INBOX");
    w.connect();
    uint32_t quits = 0;
    w.c.quit = [&] { ++quits; };
    // A write fails, and the dialog that says so opens, which the user puts off.
    disk.failAfter = 1;
    PrMailHandoffDesc draft{
        .account = w.c.account,
        .kind = PrMailHandoffKind_Draft,
        .bytes = prStringBytes("Message-ID: <m@example.com>\r\n\r\nbody"),
    };
    prMailStoreHandoff(w.c.store, &draft);
    REQUIRE(prMailStoreStatus(w.c.store) != PrStatus_Ok);
    w.f.frame();
    w.f.frame();
    w.f.key(PrAppKey_Escape);
    w.f.frame();
    CHECK(quits == 0);
    // The status line's button opens it again, with its Quit button first after the dialog's close button.
    PrLayoutNode reopen = w.f.find(prHashString("store.status.anchor", 0));
    REQUIRE(reopen != kPrLayoutNodeNone);
    prUiSetFocus(w.f.ui, reopen);
    w.f.frame();
    w.f.key(PrAppKey_Enter);
    w.f.frame();
    w.f.frame();
    w.f.key(PrAppKey_Tab);
    w.f.frame();
    w.f.key(PrAppKey_Enter);
    w.f.frame();
    CHECK(quits == 1);
}

TEST_CASE("Courier whose store does not open says why, and tries again when asked") {
    Window w("store-retry");
    PrMailStore* store = w.c.store;
    w.c.store = nullptr;
    w.c.storeFailure = "The mail could not be opened: Io.";
    uint32_t tries = 0;
    w.c.profileOpen = true;
    w.c.openStore = [&]() -> String {
        if (++tries == 1)
            return String("The mail could not be opened: NotAllowed.");
        w.c.store = store;
        readStore(w.c);
        return String();
    };
    // The window shows the failure, with nothing that reads the store.
    w.f.frame();
    retryStore(w.c);
    CHECK(tries == 1);
    CHECK(w.c.store == nullptr);
    CHECK(w.c.storeFailure == "The mail could not be opened: NotAllowed.");
    w.f.frame();
    // Once it opens, the window shows the mail.
    retryStore(w.c);
    CHECK(tries == 2);
    CHECK(w.c.store == store);
    CHECK(w.c.storeFailure.isEmpty());
    w.f.frame();
    CHECK(w.c.view != nullptr);
    // A store that is open is not opened again.
    retryStore(w.c);
    CHECK(tries == 2);
}

TEST_CASE("Courier whose store is too damaged to open offers to repair it, and shows why a repair failed") {
    Window w("store-damaged");
    PrMailStore* store = w.c.store;
    w.c.store = nullptr;
    w.c.storeFailure = "The mail could not be opened: InvalidData.";
    w.c.storeDamaged = true;
    w.c.profileOpen = true;
    uint32_t repairs = 0;
    w.c.repairStore = [&] { ++repairs; };
    uint32_t tries = 0;
    w.c.openStore = [&]() -> String {
        w.c.storeDamaged = false;
        if (++tries == 1)
            return String("The mail could not be opened: InvalidState.");
        w.c.store = store;
        readStore(w.c);
        return String();
    };
    // The screen that says why offers Try Again, and then Repair.
    w.f.frame();
    for (uint32_t i = 0; i < 2; ++i) {
        w.f.key(PrAppKey_Tab);
        w.f.frame();
    }
    w.f.key(PrAppKey_Enter);
    w.f.frame();
    REQUIRE(repairs == 1);
    CHECK(w.c.repairing);
    CHECK(tries == 0);
    // A repair that fails says why, on the screen that says the store did not open, beside Try Again.
    applyRepair(w.c, PrStatus_InvalidState, PrMailStoreRepair{});
    CHECK(tries == 1);
    REQUIRE(w.c.problems.count() == 1);
    CHECK(w.c.problems[0].text == repairText(PrStatus_InvalidState, PrMailStoreRepair{}));
    CHECK(w.c.problemsRequested);
    w.f.frame();
    CHECK(!w.c.problemsRequested);
    // A store that is not damaged is not repaired.
    repairs = 0;
    w.f.key(PrAppKey_Escape);
    for (uint32_t i = 0; i < 2; ++i) {
        w.f.key(PrAppKey_Tab);
        w.f.frame();
    }
    w.f.key(PrAppKey_Enter);
    w.f.frame();
    CHECK(repairs == 0);
    retryStore(w.c);
    CHECK(w.c.store == store);
}

TEST_CASE("Courier repairs a damaged store with the store closed, and says what the repair lost") {
    Window w("store-repair");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 3, "kept", 1, kMessage);
    w.connect();
    PrMailStore* store = w.c.store;
    uint32_t repairs = 0;
    w.c.profileOpen = true;
    // The owner closes the store, as it must be for its repair, once Courier has let go of what reads it.
    w.c.repairStore = [&] {
        ++repairs;
        CHECK(w.c.view == nullptr);
        CHECK(w.c.listing == nullptr);
        w.c.store = nullptr;
    };
    w.c.openStore = [&]() -> String {
        w.c.store = store;
        readStore(w.c);
        return String();
    };
    // A store that is fine has nothing to repair.
    noteStoreStatus(w.c, PrStatus_Io);
    w.f.frame();
    noteStoreStatus(w.c, PrStatus_InvalidData);
    w.f.frame();
    repairStore(w.c);
    REQUIRE(repairs == 1);
    CHECK(w.c.repairing);
    CHECK(w.c.store == nullptr);
    // While the repair runs, the window says so, and neither a second repair nor a retry opens the store meanwhile.
    w.f.frame();
    repairStore(w.c);
    retryStore(w.c);
    CHECK(repairs == 1);
    CHECK(w.c.store == nullptr);
    // Once it ends, the store opens again, and the user learns what the repair lost.
    uint32_t problems = w.c.problems.count();
    applyRepair(w.c, PrStatus_Ok, PrMailStoreRepair{.handoffsLost = false});
    CHECK(!w.c.repairing);
    CHECK(w.c.store == store);
    REQUIRE(w.c.problems.count() == problems + 1);
    CHECK(w.c.problems.last().text == repairText(PrStatus_Ok, PrMailStoreRepair{.handoffsLost = false}));
    w.f.frame();
    CHECK(w.c.view != nullptr);
}

TEST_CASE("Courier asks about an open draft while its store is repaired, and saves the draft to the repaired store") {
    Window w("repair-draft");
    w.addFolder("INBOX");
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    w.connect();
    PrMailStore* store = w.c.store;
    w.c.profileOpen = true;
    w.c.repairStore = [&] { w.c.store = nullptr; };
    w.c.openStore = [&]() -> String {
        w.c.store = store;
        readStore(w.c);
        return String();
    };
    uint32_t quits = 0;
    w.c.quit = [&] { ++quits; };
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    w.c.draft.subject = "Notes";
    REQUIRE(saveDraft(w.c, ProblemSource_Background));
    repairStore(w.c);
    REQUIRE(w.c.repairing);
    // The store being repaired cannot take the draft, so quitting asks first, in the window that says so.
    CHECK_FALSE(closeRequested(w.c));
    CHECK(quits == 0);
    CHECK(w.c.closingRequested);
    w.f.frame();
    CHECK(!w.c.closingRequested);
    // The repaired store need not hold the draft's save, so the draft is saved to it again.
    applyRepair(w.c, PrStatus_Ok, PrMailStoreRepair{});
    REQUIRE(w.c.store == store);
    CHECK(w.c.draftSaved.isEmpty());
    CHECK(saveDraft(w.c, ProblemSource_Background));
    CHECK(!w.c.draftSaved.isEmpty());
}

TEST_CASE("Courier says what a repair of its store lost: the mail, which it downloads again, and any handoffs") {
    String mail = repairText(PrStatus_Ok, PrMailStoreRepair{});
    CHECK(prStringFind(mail.view(), "downloads your mail") != mail.view().size);
    CHECK(prStringFind(mail.view(), "may be lost") == mail.view().size);
    String both = repairText(PrStatus_Ok, PrMailStoreRepair{.handoffsLost = true});
    CHECK(prStringFind(both.view(), "downloads your mail") != both.view().size);
    CHECK(prStringFind(both.view(), "may be lost") != both.view().size);
    String open = repairText(PrStatus_InvalidState, {});
    CHECK(prStringFind(open.view(), "has the mail open") != open.view().size);
    String failed = repairText(PrStatus_Io, {});
    CHECK(prStringFind(failed.view(), "(Io)") != failed.view().size);
}

TEST_CASE("Courier shows the mail kept from before at once, while it cannot reach the server") {
    {
        Window w("kept");
        w.addFolder("INBOX");
        w.addMessage("INBOX", 3, "kept", 1, kMessage);
        w.connect();
        REQUIRE(w.c.messageCount == 1);
        CHECK(w.c.reading.loaded);
    }
    Window w("kept", true);
    readStore(w.c);
    REQUIRE(w.c.folders.count() == 1);
    openFolder(w.c, 0);
    REQUIRE(w.c.messageCount == 1);
    CHECK(w.subjectAt(0) == "kept");
    // The body was stored too, so the message can be read without the server.
    CHECK(w.c.reading.loaded);
    CHECK(w.c.reading.text == "Hello there.\r\n");
    w.server.greets = false;
    w.connect();
    CHECK(w.c.state == PrMailState_Connecting);
    CHECK(w.c.messageCount == 1);
}

// A test web fetcher: an intercepting fetcher on its own null network, whose loop the test runs. It answers style sheet
// requests with a style sheet and any other request with a one-pixel image, and records the requested URLs.
struct RemoteWeb {
    PrNet* net = prNetNullCreate(manualClock());
    PrFetchNetwork* fetcher = nullptr;
    Array<String> urls;

    // Its fetches are timed on `clock`, the page's.
    explicit RemoteWeb(const PrClock* clock) {
        PrFetchInterceptDesc desc{.net = net, .clock = clock, .request = answer, .context = this};
        fetcher = prFetchInterceptCreate(&desc);
    }

    ~RemoteWeb() {
        prNetPostBlocking(net, [](void* PR_NULLABLE fetcher) {
            prFetchNetworkDestroy(static_cast<PrFetchNetwork*>(fetcher));
        }, fetcher);
        prNetDestroy(net);
    }

    static void answer(void* PR_NULLABLE context, PrFetchInterceptRequest* request) {
        static const uint8_t kPixel[] = {
            0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
            0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4, 0x89, 0x00, 0x00, 0x00,
            0x0d, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0x64, 0xf8, 0xcf, 0x50, 0x0f, 0x00, 0x03, 0x86, 0x01, 0x80,
            0x5a, 0x34, 0x7d, 0x6b, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
        };
        RemoteWeb& web = *static_cast<RemoteWeb*>(context);
        web.urls.push(String(request->desc.url));
        CHECK(request->desc.credentials == PrFetchCredentials_Omit);
        CHECK(request->desc.referrer.isNull());
        bool sheet = request->desc.destination == PrFetchDestination_Style;
        PrFetchHeader header = {.name = "Content-Type", .value = sheet ? "text/css" : "image/png"};
        PrFetchInterceptResponse response = {
            .status = 200,
            .type = PrFetchResponseType_Basic,
            .headers = &header,
            .headerCount = 1,
            .body = sheet ? prStringBytes("#greeting { margin-left: 7px }") : PrByteView{kPixel, sizeof(kPixel)},
            .url = {},
        };
        prFetchInterceptRequestRespond(request, &response);
    }
};

TEST_CASE("Courier shows a message's HTML in a page, with images from its parts, and from the web on request") {
    Window w("html");
    RemoteWeb web(&w.f.clock);
    PrFontFamily sans{.generic = PrFontGeneric_SansSerif};
    PrFontStyle style = prFontStyleDefault();
    PrTextFontDesc fontDesc{.set = w.f.fonts, .families = &sans, .familyCount = 1, .style = style};
    PrTextFont* font = prTextFontCreate(&fontDesc);
    HtmlReaderDesc desc;
    desc.clock = &w.f.clock;
    desc.font = font;
    desc.shaper = w.f.shaper;
    desc.compositor = w.f.compositor;
    desc.images = w.f.images;
    desc.textures = w.f.textures;
    desc.compress = w.f.compress;
    desc.remote = web.fetcher;
    w.c.htmlReader = htmlReaderCreate(desc);
    PrAppUserPreferences dark = prAppUserPreferencesDefault();
    dark.colorScheme = PrAppColorScheme_Dark;
    htmlReaderSetDisplay(w.c.htmlReader, prAppDisplayDefault(), dark, prAppPointersDefault());

    w.addFolder("INBOX");
    w.addMessage("INBOX", 5, "logo", 1, "From: Ann <ann@example.com>\r\n"
        "Content-Type: multipart/related; boundary=b\r\n\r\n"
        "--b\r\n"
        "Content-Type: text/plain; charset=utf-8\r\n\r\n"
        "Hello in plain text\r\n"
        "--b\r\n"
        "Content-Type: text/html; charset=utf-8\r\n\r\n"
        "<link rel=\"stylesheet\" href=\"https://example.com/style.css\">"
        "<p id=\"greeting\">Hello</p><img id=\"logo\" src=\"cid:logo@example.com\">"
        "<img id=\"remote\" src=\"https://example.com/track.png\">\r\n"
        "--b\r\n"
        "Content-Type: image/png\r\n"
        "Content-ID: <logo@example.com>\r\n"
        "Content-Transfer-Encoding: base64\r\n\r\n"
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==\r\n"
        "--b--\r\n");
    w.connect();
    // The page fetches on the remote fetcher's network, which the test runs.
    auto runWeb = [&] {
        for (uint32_t i = 0; i < 8; ++i) {
            htmlReaderRun(w.c.htmlReader);
            prNetNullRun(web.net);
            w.settle();
        }
    };
    runWeb();

    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlReaderPage(w.c.htmlReader)));
    PrDomNode* root = prDomDocumentAsNode(document);
    CHECK(prDomNodeGetElementById(root, "greeting") != nullptr);
    // The page sees the window's dark color scheme.
    PrCssMediaQueryList* scheme =
        prHtmlWindowMatchMedia(prHtmlPageWindow(htmlReaderPage(w.c.htmlReader)), "(prefers-color-scheme: dark)");
    CHECK(prCssMediaQueryListMatches(scheme));
    prCssMediaQueryListRelease(scheme);
    auto image = [&](PrStringView id) {
        PrDomElement* element = prDomNodeGetElementById(root, id);
        return element != nullptr ? prHtmlImageElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(element))) : nullptr;
    };
    PrHtmlImageElement* logo = image("logo");
    REQUIRE(logo != nullptr);
    CHECK(prHtmlImageElementComplete(logo));
    CHECK(prHtmlImageElementNaturalWidth(logo) == 1);
    // Remote content is blocked, and the reader counts the blocked requests.
    PrHtmlImageElement* remote = image("remote");
    REQUIRE(remote != nullptr);
    CHECK(prHtmlImageElementNaturalWidth(remote) == 0);
    CHECK(htmlReaderBlockedRequests(w.c.htmlReader) == 2);
    CHECK(web.urls.isEmpty());
    CHECK(remoteContentOf(w.c) == PrHtmlMailRemote_Block);

    // When the user asks, both the style sheet and the image load from the web, for this message only.
    loadRemoteContent(w.c, RemoteScope_Message);
    runWeb();
    REQUIRE(web.urls.count() == 2);
    CHECK(web.urls.contains(String("https://example.com/style.css")));
    CHECK(web.urls.contains(String("https://example.com/track.png")));
    CHECK(htmlReaderBlockedRequests(w.c.htmlReader) == 0);
    document = prHtmlWindowDocument(prHtmlPageWindow(htmlReaderPage(w.c.htmlReader)));
    root = prDomDocumentAsNode(document);
    remote = image("remote");
    REQUIRE(remote != nullptr);
    CHECK(prHtmlImageElementNaturalWidth(remote) == 1);
    CHECK(w.c.profile.trusted.isEmpty());

    // "Always" trusts the sender from then on, until the user removes the trust, for mail that the user's server
    // verified came from them: anyone can write a trusted address in From.
    w.c.reading.loadRemote = false;
    CHECK(remoteContentOf(w.c) == PrHtmlMailRemote_Block);
    loadRemoteContent(w.c, RemoteScope_Sender);
    readStore(w.c);
    w.c.reading.loadRemote = false;
    CHECK(remoteContentOf(w.c) == PrHtmlMailRemote_Block);
    findAccount(w.c.profile, w.c.account)->authServer = "mx.example.com";
    w.c.reading.authentication.push(String("mx.example.com; dmarc=pass header.from=example.com"));
    CHECK(remoteContentOf(w.c) == PrHtmlMailRemote_Load);
    REQUIRE(w.c.profile.trusted.count() == 1);
    CHECK(w.c.profile.trusted[0] == "ann@example.com");
    // Trusting a sender again changes nothing, and others are kept in order.
    REQUIRE(trustSender(w.c, "ann@example.com", SenderTrust_Trusted));
    REQUIRE(trustSender(w.c, "zed@example.com", SenderTrust_Trusted));
    REQUIRE(trustSender(w.c, "Bob@Example.com", SenderTrust_Trusted));
    REQUIRE(w.c.profile.trusted.count() == 3);
    CHECK(w.c.profile.trusted[0] == "ann@example.com");
    CHECK(w.c.profile.trusted[1] == "bob@example.com");
    CHECK(w.c.profile.trusted[2] == "zed@example.com");
    REQUIRE(trustSender(w.c, "Ann@Example.com", SenderTrust_Untrusted));
    CHECK(w.c.profile.trusted.count() == 2);
    CHECK(remoteContentOf(w.c) == PrHtmlMailRemote_Block);
    // Or allow remote content in all mail.
    REQUIRE(setPrivacy(w.c, Privacy{.remoteContent = true}));
    CHECK(remoteContentOf(w.c) == PrHtmlMailRemote_Load);
    REQUIRE(setPrivacy(w.c, Privacy{}));

    // When the user asks, the plain text shows instead, and the page is cleared.
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "view.plainText") == PrStatus_Ok);
    w.settle();
    document = prHtmlWindowDocument(prHtmlPageWindow(htmlReaderPage(w.c.htmlReader)));
    CHECK(prDomNodeGetElementById(prDomDocumentAsNode(document), "greeting") == nullptr);

    htmlReaderDestroy(w.c.htmlReader);
    w.c.htmlReader = nullptr;
    prTextFontRelease(font);
}

TEST_CASE("a saved attachment is marked as mail's download before its bytes are written, and not written unmarked") {
    Window w("save-marked");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 9, "Plans", 1, kOriginal);
    w.connect();
    REQUIRE(w.c.reading.loaded);
    REQUIRE(w.c.reading.attachments.count() == 1);
    // An app whose Save dialog chooses a file at once, and which records what is done to the file, in order.
    struct FakeApp {
        PrApp app{};
        String done;
        PrStatus marks = PrStatus_Ok;
    } fake;
    fake.app.dataRetainFn = [](PrApp*, PrAppDataSource) {};
    fake.app.dataReleaseFn = [](PrApp*, PrAppDataSource) {};
    fake.app.fileDialogFn = [](PrApp*, const PrAppFileDialogDesc*, PrAppFileDialogFn done, void* PR_NULLABLE context) {
        done(context, PrStatus_Ok, PrAppDataSource(1));
    };
    fake.app.dataWriteFileFn = [](PrApp* app, PrAppDataSource, uint32_t, uint64_t offset, PrByteView bytes,
            PrAppDataStatusFn done, void* PR_NULLABLE context) {
        reinterpret_cast<FakeApp*>(app)->done.append(format("write {} {} ", offset, bytes.size));
        done(context, PrStatus_Ok);
    };
    fake.app.dataMarkDownloadedFn = [](PrApp* app, PrAppDataSource, uint32_t, const PrAppDownload* download) {
        FakeApp* f = reinterpret_cast<FakeApp*>(app);
        f->done.append(download->kind == PrAppDownloadKind_Mail ? "mark mail " : "mark web ");
        return f->marks;
    };
    w.c.app = &fake.app;
    saveAttachment(w.c, 0);
    CHECK(fake.done == "write 0 0 mark mail write 0 4 ");
    CHECK(w.c.notice == "saved plan.pdf");
    // A file that cannot be marked is left empty.
    fake.done.clear();
    fake.marks = PrStatus_Io;
    uint32_t problems = w.c.problems.count();
    saveAttachment(w.c, 0);
    CHECK(fake.done == "write 0 0 mark mail ");
    CHECK(w.c.problems.count() == problems + 1);
    w.c.app = nullptr;
}

TEST_CASE("Courier writes a reply in the reader's place, sends it, and closes it once it is sent") {
    Window w("reply");
    w.addFolder("INBOX");
    w.addFolder("Sent", "\\HasNoChildren \\Sent");
    w.addMessage("INBOX", 9, "Plans", 1, kOriginal);
    w.connect();
    REQUIRE(w.c.reading.loaded);

    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.reply") == PrStatus_Ok);
    w.settle();
    REQUIRE(w.c.composing);
    CHECK(w.c.draft.to == "Ann Lists <ann.lists@example.com>");
    PrStringView text = prTextEditBufferText(prTextEditorDocumentBuffer(w.c.draftText));
    CHECK(prStringStartsWith(text, "\n\nOn Tue, 1 Dec 2026"));

    // The reader's attachment reads as its decoded bytes, for saving.
    REQUIRE(w.c.reading.attachments.count() == 1);
    PrTextBuffer saved = {};
    attachmentBytes(w.c, 0, &saved);
    CHECK(prTextBufferView(&saved) == "%PDF");
    prTextBufferReset(&saved);
    // A saved attachment records the message that it came from.
    CHECK(messageUrl(w.c) == "mid:plans@example.com");

    // Files attach to the draft with their detected media types, and can be removed.
    attachFile(w.c, "notes.txt", "hello");
    attachFile(w.c, "logo.png", "\x89PNG\r\n\x1a\n");
    attachFile(w.c, "spare.bin", "x");
    REQUIRE(w.c.draft.attachments.count() == 3);
    CHECK(w.c.draft.attachments[0].type == "text/plain");
    CHECK(w.c.draft.attachments[1].type == "image/png");
    removeAttachment(w.c, 2);
    CHECK(w.c.draft.attachments.count() == 2);
    w.settle();
    // A second draft cannot start while the first is open.
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    CHECK(w.c.draft.subject == "Re: Plans");

    w.c.draft.bcc = "hidden@example.com";
    // A file that is still being read keeps the message from going out without it.
    w.c.attaching = 1;
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    w.settle();
    CHECK(w.queued(w.c.account).isEmpty());
    CHECK(w.c.composeStatus == "Waiting for the attachments to be read.");
    w.c.attaching = 0;
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    w.settle();
    // The message is the store's to send, and the draft is done with.
    CHECK(!w.c.composing);
    CHECK(w.c.draftText == nullptr);
    Array<Queued> queued = w.queued(w.c.account);
    REQUIRE(queued.count() == 1);
    CHECK(!queued[0].held);
    CHECK(w.c.toSend == 1);
    PrMimeMessage* outgoing = prMimeMessageCreate(queued[0].bytes.view());
    REQUIRE(prMimeMessagePartCount(outgoing) == 4);
    CHECK(prMimeMessageParts(outgoing)[2].filename == "notes.txt");
    CHECK(prMimeMessageParts(outgoing)[3].type == "image/png");
    // The store keeps the blind copy, for the copy in Sent.
    CHECK(prMimePartField(&prMimeMessageParts(outgoing)[0], "bcc") == "hidden@example.com");
    prMimeMessageDestroy(outgoing);

    // The sender sends it to each recipient, with the blind copy hidden, and its copy goes to Sent through the engine.
    w.startSender();
    w.signInSmtp();
    CHECK(w.serveSmtp("250 ok\r\n") == "RCPT TO:<ann.lists@example.com>\r\n");
    CHECK(w.serveSmtp("250 ok\r\n") == "RCPT TO:<hidden@example.com>\r\n");
    CHECK(w.serveSmtp("250 ok\r\n") == "DATA\r\n");
    String data = w.serveSmtp("354 go\r\n");
    CHECK(prStringContains(data.view(), "notes.txt"));
    CHECK(!prStringContains(data.view(), "Bcc:"));
    CHECK(w.serveSmtp("250 queued\r\n") == "QUIT\r\n");
    w.run();
    CHECK(w.queued(w.c.account).isEmpty());
    CHECK(w.c.toSend == 0);
    CHECK(w.commanded(format("APPEND \"Sent\" (\\Seen) {{{}+}}", queued[0].bytes.count())));
    uint32_t inSent = 0;
    for (const Served& message : w.server.messages)
        inSent += message.folder == "Sent" ? 1 : 0;
    CHECK(inSent == 1);
}

TEST_CASE("a message whose body could not be fetched says why, and is fetched again when it is chosen again") {
    Window w("fetch-fails");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 11, "Plans", 1, kMessage);
    w.server.refuses = "UID FETCH 11 BODY";
    w.connect();
    REQUIRE(w.c.reading.uid == 11);
    CHECK_FALSE(w.c.reading.loaded);
    CHECK(w.c.fetching == 0);
    CHECK(!w.c.reading.unloaded.isEmpty());
    w.server.refuses.clear();
    showMessage(w.c, 0);
    w.run();
    CHECK(w.c.reading.loaded);
    CHECK(w.c.reading.unloaded.isEmpty());
}

TEST_CASE("an account heading that the user shows stays shown through later listings, and opens no inbox") {
    Window w("heading");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 9, "Plans", 1, kOriginal);
    w.connect();
    PrMailAccountId account = w.c.account;
    REQUIRE(!w.c.folder.isEmpty());
    showAccount(w.c, account, "", DefaultFolder_None);
    CHECK(w.c.folder.isEmpty());
    // A sync ends, or the account connects again, and its engine reports the folders.
    applyMailEvent(w.c, MailNotice{.account = account, .kind = PrMailEventKind_Folders});
    CHECK(w.c.folder.isEmpty());
    CHECK_FALSE(w.c.reading.loaded);
}

TEST_CASE("a sent message's copy that has no Sent folder to go to is a problem, and waits among them") {
    Window w("copy-nowhere");
    w.addFolder("INBOX");
    w.connect();
    w.startSender();
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    w.c.draft.to = "ann@example.com";
    w.c.draft.subject = "Copied";
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    w.signInSmtp();
    w.serveSmtp("250 ok\r\n");
    w.serveSmtp("250 ok\r\n");
    w.serveSmtp("354 go\r\n");
    w.serveSmtp("250 queued\r\n");
    w.serveSmtp("221 bye\r\n");
    w.run();
    REQUIRE(!w.c.problems.isEmpty());
    CHECK(w.c.problems.last().what == "saving a message to the server");
    CHECK(w.c.problems.last().text == "the account has no Sent folder");
    Array<HeldMessage> held = heldMessages(w.c);
    REQUIRE(held.count() == 1);
    CHECK(held[0].kind == PrMailHandoffKind_Sent);
    CHECK(held[0].subject == "Copied");
}

TEST_CASE("a message that the server refuses waits among the problems, for the user to send again or to edit") {
    Window w("send-held");
    w.addFolder("INBOX");
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    w.addFolder("Sent", "\\HasNoChildren \\Sent");
    w.connect();
    PrMailAccountId account = w.c.account;
    w.startSender();
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    REQUIRE(w.c.composing);
    w.c.draft.to = "ann@example.com";
    w.c.draft.subject = "Plans";
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    w.settle();
    // Refused for now, it waits, and Courier says that it goes again.
    w.serveSmtp("421 4.3.2 busy\r\n");
    w.settle();
    Array<Queued> queued = w.queued(account);
    REQUIRE(queued.count() == 1);
    CHECK(!queued[0].held);
    REQUIRE(!w.c.problems.isEmpty());
    CHECK(w.c.problems.last().text == "the server refused the connection: 4.3.2 busy; it is tried again shortly");
    CHECK(heldMessages(w.c).isEmpty());
    CHECK(w.c.toSend == 1);
    // An account that does not run, as one without its sign-in, sends nothing, so its message is not counted as going.
    PrMailSession* engine = *w.c.sessions.get(account);
    w.c.sessions.erase(account);
    readStore(w.c);
    CHECK(w.c.toSend == 0);
    w.c.sessions.set(account, engine);
    readStore(w.c);
    CHECK(w.c.toSend == 1);
    // Refused for good, it is held for the user.
    prNetNullAdvance(w.net, kPrMailSendRetryFirstMilliseconds);
    w.signInSmtp();
    CHECK(w.serveSmtp("250 ok\r\n") == "RCPT TO:<ann@example.com>\r\n");
    w.serveSmtp("550 5.1.1 no such user\r\n");
    w.serveSmtp("250 ok\r\n");
    w.serveSmtp("221 bye\r\n");
    w.settle();
    Array<HeldMessage> held = heldMessages(w.c);
    REQUIRE(held.count() == 1);
    CHECK(held[0].subject == "Plans");
    CHECK(held[0].reason == "ann@example.com was refused: 5.1.1 no such user");
    CHECK(w.c.problems.last().text == held[0].reason);
    CHECK(w.c.toSend == 0);
    // Sent again, it goes.
    retryHeld(w.c, held[0].messageId);
    w.settle();
    CHECK(heldMessages(w.c).isEmpty());
    w.signInSmtp();
    w.serveSmtp("250 ok\r\n");
    w.serveSmtp("250 ok\r\n");
    w.serveSmtp("354 go\r\n");
    CHECK(w.serveSmtp("250 queued\r\n") == "QUIT\r\n");
    w.serveSmtp("221 bye\r\n");
    CHECK(w.queued(account).isEmpty());

    // Another, held, goes back to the draft that it was written from, to edit.
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    w.c.draft.to = "bo@example.com";
    w.c.draft.subject = "Later";
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    w.signInSmtp();
    w.serveSmtp("250 ok\r\n");
    w.serveSmtp("550 5.1.1 no such user\r\n");
    w.serveSmtp("250 ok\r\n");
    w.serveSmtp("221 bye\r\n");
    w.settle();
    held = heldMessages(w.c);
    REQUIRE(held.count() == 1);
    // No held message opens over a draft being written.
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    REQUIRE(w.c.composing);
    editHeld(w.c, account, held[0].messageId);
    CHECK(w.queued(account).count() == 1);
    closeDraft(w.c);
    editHeld(w.c, account, held[0].messageId);
    w.settle();
    REQUIRE(w.c.composing);
    CHECK(w.c.draft.subject == "Later");
    CHECK(w.c.draft.to == "bo@example.com");
    CHECK(w.queued(account).isEmpty());
    CHECK(heldMessages(w.c).isEmpty());
    w.run();
    bool drafted = false;
    for (const Served& message : w.server.messages)
        drafted = drafted || (message.folder == "Drafts" && prStringContains(message.bytes.view(), "Subject: Later"));
    CHECK(drafted);

    // Another, held, is discarded unsent.
    closeDraft(w.c);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    w.c.draft.to = "cy@example.com";
    w.c.draft.subject = "Never";
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    w.signInSmtp();
    w.serveSmtp("550 5.7.1 sender rejected\r\n");
    w.serveSmtp("221 bye\r\n");
    w.settle();
    held = heldMessages(w.c);
    REQUIRE(held.count() == 1);
    size_t problems = w.c.problems.count();
    discardHeld(w.c, held[0].messageId);
    w.settle();
    CHECK(w.queued(account).isEmpty());
    CHECK(heldMessages(w.c).isEmpty());
    CHECK(w.c.problems.count() == problems);
    // Discarded again, nothing changes.
    discardHeld(w.c, held[0].messageId);
    CHECK(w.c.problems.count() == problems);
}

TEST_CASE("a message whose connection closed before the server confirmed it waits, and goes again by itself") {
    Window w("send-unconfirmed");
    w.addFolder("INBOX");
    w.connect();
    w.startSender();
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    w.c.draft.to = "ann@example.com";
    w.c.draft.subject = "Maybe";
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    w.signInSmtp();
    w.serveSmtp("250 ok\r\n");
    w.serveSmtp("250 ok\r\n");
    w.serveSmtp("354 go\r\n");
    // The connection closes before the server confirms the message.
    prNetStreamDestroy(w.smtp);
    w.smtp = nullptr;
    prNetNullRun(w.net);
    w.settle();
    Array<Queued> queued = w.queued(w.c.account);
    REQUIRE(queued.count() == 1);
    CHECK(!queued[0].held);
    CHECK(w.c.toSend == 1);
    CHECK(heldMessages(w.c).isEmpty());
    CHECK(w.c.problems.last().text == "the connection closed before the server confirmed the message; it is tried again shortly");
    // It goes again once the delay ends, which may make a duplicate, and loses nothing.
    prNetNullAdvance(w.net, kPrMailSendRetryFirstMilliseconds);
    w.signInSmtp();
    w.serveSmtp("250 ok\r\n");
    w.serveSmtp("250 ok\r\n");
    w.serveSmtp("354 go\r\n");
    CHECK(w.serveSmtp("250 queued\r\n") == "QUIT\r\n");
    w.settle();
    CHECK(w.queued(w.c.account).isEmpty());
}

TEST_CASE("Courier closes a draft only once its last text is in Drafts, whichever write of the disk fails") {
    uint64_t operations = playDraftFaulted(0);
    REQUIRE(operations != 0);
    for (uint64_t at = 1; at <= operations; ++at) {
        CAPTURE(at);
        playDraftFaulted(at);
    }
}

TEST_CASE("a draft waits to be sent for the files that the user chose, from the moment they are chosen") {
    Window w("attach-chosen");
    w.addFolder("INBOX");
    w.connect();
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    REQUIRE(w.c.composing);
    w.c.draft.to = "ann@example.com";
    // An app whose dialog and data reads answer only when the test says.
    struct FakeApp {
        PrApp app{};
        PrAppFileDialogFn chosen = nullptr;
        void* PR_NULLABLE chosenContext = nullptr;
        PrAppDataRead listing{};
    } fake;
    fake.app.dataRetainFn = [](PrApp*, PrAppDataSource) {};
    fake.app.dataReleaseFn = [](PrApp*, PrAppDataSource) {};
    fake.app.dataReadFn = [](PrApp* app, const PrAppDataRead* read) { reinterpret_cast<FakeApp*>(app)->listing = *read; };
    fake.app.fileDialogFn = [](PrApp* app, const PrAppFileDialogDesc*, PrAppFileDialogFn done, void* PR_NULLABLE context) {
        FakeApp* f = reinterpret_cast<FakeApp*>(app);
        f->chosen = done;
        f->chosenContext = context;
    };
    w.c.app = &fake.app;
    chooseAttachments(w.c);
    REQUIRE(fake.chosen != nullptr);
    // The user chooses a file; its listing has not come yet, and a send waits for it.
    fake.chosen(fake.chosenContext, PrStatus_Ok, PrAppDataSource(1));
    REQUIRE(fake.listing.kind == PrAppDataReadKind_Files);
    CHECK(w.c.attaching != 0);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    CHECK(w.queued(w.c.account).isEmpty());
    CHECK(w.c.composeStatus == "Waiting for the attachments to be read.");
    // The listing holds no file to read, only a folder, and the draft no longer waits.
    PrAppDataFile folder{.name = "folder", .directory = true};
    reinterpret_cast<PrAppDataFilesFn>(fake.listing.done)(fake.listing.context, PrStatus_Ok, &folder, 1);
    CHECK(w.c.attaching == 0);
    // A listing that fails says so, and the draft no longer waits for it.
    chooseAttachments(w.c);
    fake.chosen(fake.chosenContext, PrStatus_Ok, PrAppDataSource(1));
    CHECK(w.c.attaching != 0);
    reinterpret_cast<PrAppDataFilesFn>(fake.listing.done)(fake.listing.context, PrStatus_Io, nullptr, 0);
    CHECK(w.c.attaching == 0);
    CHECK(w.c.composeStatus == "The chosen files could not be read.");
    // So does a dialog that fails, and a cancel says nothing.
    w.c.composeStatus.clear();
    chooseAttachments(w.c);
    fake.chosen(fake.chosenContext, PrStatus_Ok, PrAppDataSource(0));
    CHECK(w.c.composeStatus.isEmpty());
    chooseAttachments(w.c);
    fake.chosen(fake.chosenContext, PrStatus_NotSupported, PrAppDataSource(0));
    CHECK(w.c.composeStatus == "Files cannot be chosen here.");
    CHECK(w.c.attaching == 0);
    w.c.app = nullptr;
}

TEST_CASE("a draft is from the account it was started in, whichever account is shown, until another is chosen") {
    Window w("draft-account");
    w.addFolder("INBOX");
    w.addFolder("Sent", "\\HasNoChildren \\Sent");
    w.addMessage("INBOX", 9, "Plans", 1, kOriginal);
    w.connect();
    REQUIRE(w.c.reading.loaded);
    PrMailAccountId first = w.c.account;
    PrMailAccountId second = w.addAccount(Account{
        .name = "Work",
        .address = "me@work.example",
        .username = "me",
        .imapHost = "imap.work.example",
        .imapPort = 993,
        .smtpHost = "smtp.work.example",
        .smtpPort = 465,
    });

    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.reply") == PrStatus_Ok);
    w.settle();
    REQUIRE(w.c.composing);
    CHECK(w.c.draft.account == first);

    // Showing another account leaves the draft from the one it was started in. Nothing of the first engine's operations
    // stays, since the other engine numbers its own apart.
    w.c.fetching = 7;
    showAccount(w.c, second);
    CHECK(w.c.syncing == 0);
    CHECK(w.c.fetching == 0);
    w.settle();
    REQUIRE(w.c.composing);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    w.settle();
    CHECK(!w.c.composing);
    Array<Queued> fromFirst = w.queued(first);
    REQUIRE(fromFirst.count() == 1);
    CHECK(prStringContains(fromFirst[0].bytes.view(), "@example.com>\r\n"));
    CHECK(w.queued(second).isEmpty());

    // Choosing another account in the From select, whose menu lists every account, sends from it.
    showAccount(w.c, first);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    REQUIRE(w.c.composing);
    w.c.draft.to = "ann@example.com";
    w.f.click({583, 56});
    w.settle();
    w.f.click({588, 112});
    w.settle();
    CHECK(w.c.draft.account == second);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    Array<Queued> fromSecond = w.queued(second);
    REQUIRE(fromSecond.count() == 1);
    PrStringView bytes = fromSecond[0].bytes.view();
    CHECK(prStringContains(bytes, "From: Work <me@work.example>\r\n"));
    // Its Message-ID is of the account that it is from, and names nothing of the first.
    PrStringView messageId = prStringFrom(bytes, prStringFind(bytes, "Message-ID:"));
    messageId = prStringHead(messageId, prStringFind(messageId, "\r\n"));
    CHECK(prStringEndsWith(messageId, "@work.example>"));

    // An account whose open draft no other account can hold, as none has a Drafts folder that Courier knows of, is not
    // removed: its mail, the draft's saves among it, would go before the draft is saved anywhere else. The user is told
    // why, and sends the draft.
    showAccount(w.c, second);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    REQUIRE(w.c.composing);
    CHECK(w.c.draft.account == second);
    w.c.draft.to = "ann@example.com";
    showAccount(w.c, first);
    removeAccount(w.c, second);
    w.settle();
    REQUIRE(w.c.composing);
    CHECK(w.c.draft.account == second);
    CHECK(findAccount(w.c.profile, second) != nullptr);
    REQUIRE(!w.c.problems.isEmpty());
    CHECK(w.c.problems.last().what == "removing the account");
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    CHECK(w.queued(second).count() == 2);
}

TEST_CASE("a draft whose From changes to another account leaves the first one's Drafts once it is saved in the other") {
    Window w("draft-moves");
    w.addFolder("INBOX");
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    w.connect();
    PrMailAccountId first = w.c.account;
    PrMailAccountId second = w.addAccount(Account{
        .name = "Work",
        .address = "me@work.example",
        .username = "me",
        .imapHost = "imap.work.example",
        .imapPort = 993,
        .smtpHost = "smtp.work.example",
        .smtpPort = 465,
    });
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    w.c.draft.subject = "Notes";
    saveDraft(w.c, ProblemSource_Background);
    w.run();
    REQUIRE(inDrafts(w) == 1);
    CHECK(autosavesOf(w) == 0);
    // The second account has no engine and no Drafts that Courier knows of: its handoff holds the draft until its
    // session saves it there, and the save in the first account goes.
    String left = w.c.draft.messageId;
    setDraftAccount(w.c, second);
    CHECK(w.c.draft.account == second);
    CHECK(w.c.draft.messageId != left);
    CHECK(w.c.composeStatus.isEmpty());
    w.run();
    CHECK(w.commanded("UID EXPUNGE 100"));
    CHECK(inDrafts(w) == 0);
    CHECK(autosavesOf(w) == 1);
    CHECK(w.queued(second, PrMailHandoffKind_Draft).count() == 1);
    // Back in the first account, it is saved there once more, and its handoff in the second goes.
    setDraftAccount(w.c, first);
    w.run();
    CHECK(inDrafts(w) == 1);
    CHECK(autosavesOf(w) == 0);
}

TEST_CASE("an account that the open draft is from stays until the draft is sent, discarded or from another account") {
    Window w("draft-removal");
    w.addFolder("INBOX");
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    w.connect();
    PrMailAccountId first = w.c.account;
    PrMailAccountId second = w.addAccount(Account{
        .name = "Work",
        .address = "me@work.example",
        .username = "me",
        .imapHost = "imap.work.example",
        .imapPort = 993,
        .smtpHost = "smtp.work.example",
        .smtpPort = 465,
    });
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    w.c.draft.subject = "Notes";
    setDraftAccount(w.c, second);
    REQUIRE(w.c.draft.account == second);
    // Removing the second account would take the draft's autosave with it, so the account stays, and the user is told.
    removeAccount(w.c, second);
    w.settle();
    CHECK(findAccount(w.c.profile, second) != nullptr);
    REQUIRE(!w.c.problems.isEmpty());
    CHECK(w.c.problems.last().what == "removing the account");
    REQUIRE(w.c.composing);
    CHECK(autosavesOf(w) == 1);
    // The account that the draft left goes.
    showAccount(w.c, second);
    removeAccount(w.c, first);
    w.settle();
    CHECK(findAccount(w.c.profile, first) == nullptr);
    REQUIRE(w.c.composing);
    CHECK(w.c.draft.account == second);
    CHECK(autosavesOf(w) == 1);
}

TEST_CASE("Courier saves an open draft that changed once kAutosaveMilliseconds pass since its last save") {
    Window w("autosave");
    w.addFolder("INBOX");
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    w.connect();
    auto appends = [&] {
        uint32_t count = 0;
        for (const String& command : w.server.commands)
            count += prStringStartsWith(command.view(), "APPEND \"Drafts\"") ? 1 : 0;
        return count;
    };
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    REQUIRE(w.c.composing);
    uint32_t before = appends();
    // A change is not saved while the time has not passed.
    w.c.draft.subject = "Notes";
    w.c.draftSavedAt = prClockNow(w.c.clock);
    w.f.frame();
    w.run();
    CHECK(appends() == before);
    // Once it has, the next frame saves it, without the user asking.
    w.f.time += kAutosaveMilliseconds;
    w.f.frame();
    w.run();
    CHECK(appends() == before + 1);
}

TEST_CASE("Courier saves a draft to Drafts, once for each change, and continues it from there as it was") {
    Window w("drafts");
    w.addFolder("INBOX");
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    w.addMessage("INBOX", 9, "Plans", 1, kMessage);
    w.connect();
    auto appends = [&] {
        uint32_t count = 0;
        for (const String& command : w.server.commands)
            count += prStringStartsWith(command.view(), "APPEND \"Drafts\" (\\Seen \\Draft)") ? 1 : 0;
        return count;
    };
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    REQUIRE(w.c.composing);
    // While a draft is open, Courier asks for a frame by the time of its next autosave, so that it is saved even if
    // nothing else redraws.
    PrClockTime frameTime = prUiOutput(w.f.ui).frameTime;
    CHECK(frameTime > w.f.now());
    CHECK(frameTime <= w.f.now() + kAutosaveMilliseconds);
    String id = w.c.draft.messageId;
    CHECK(!id.isEmpty());
    // The draft is dated when it starts, and its saves carry that date.
    PrDateTime started = w.c.draft.date;
    CHECK(started.year >= 2026);
    w.c.draft.to = "ann@example.com";
    w.c.draft.subject = "Notes";
    saveDraft(w.c, ProblemSource_Background);
    CHECK(autosavesOf(w) == 1);
    w.run();
    CHECK(appends() == 1);
    // The server holds the draft as it is, so its autosave goes.
    CHECK(autosavesOf(w) == 0);
    // An unchanged draft is not saved again, also once it has an attachment.
    saveDraft(w.c, ProblemSource_Background);
    w.run();
    CHECK(appends() == 1);
    attachFile(w.c, "notes.txt", "hello");
    saveDraft(w.c, ProblemSource_Background);
    w.run();
    CHECK(appends() == 2);
    saveDraft(w.c, ProblemSource_Background);
    w.run();
    CHECK(appends() == 2);
    removeAttachment(w.c, 0);
    saveDraft(w.c, ProblemSource_Background);
    w.run();
    CHECK(appends() == 3);

    // Closed, and continued from Drafts, the draft is what was saved, with the same Message-ID.
    closeDraft(w.c);
    uint32_t drafts = 0;
    while (drafts < w.c.folders.count() && w.c.folders[drafts].role != PrMailRole_Drafts)
        ++drafts;
    REQUIRE(drafts < w.c.folders.count());
    // Opening a folder ends the downloads of the folder left, so the engine moves to it at once.
    w.c.fetching = 9;
    openFolder(w.c, drafts);
    CHECK(w.c.fetching == 0);
    w.run();
    showMessage(w.c, 0);
    w.run();
    REQUIRE(w.c.reading.loaded);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.editDraft") == PrStatus_Ok);
    w.settle();
    REQUIRE(w.c.composing);
    CHECK(w.c.draft.subject == "Notes");
    CHECK(w.c.draft.to == "ann@example.com");
    CHECK(w.c.draft.messageId == id);
    CHECK(w.c.draft.date.year == started.year);
    CHECK(w.c.draft.date.day == started.day);
    CHECK(w.c.draft.date.minute == started.minute);

    // Sent, the message is the store's to send, with the draft's Message-ID, in place of the draft's handoff, and the
    // draft leaves Drafts. The revised draft, sent before its save reached the server, never goes to Drafts.
    w.c.draft.subject = "Notes, revised";
    saveDraft(w.c, ProblemSource_Background);
    REQUIRE(autosavesOf(w) == 1);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.send") == PrStatus_Ok);
    CHECK(autosavesOf(w) == 0);
    Array<Queued> queued = w.queued(w.c.account);
    REQUIRE(queued.count() == 1);
    CHECK(prStringContains(queued[0].bytes.view(), format("Message-ID: <{}>\r\n", id)));
    CHECK(prStringContains(queued[0].bytes.view(), "Subject: Notes, revised\r\n"));
    w.run();
    CHECK(appends() == 3);
    CHECK(inDrafts(w) == 0);
    CHECK(autosavesOf(w) == 0);
}

TEST_CASE("a draft that the server refuses to save stays in the store, held, and goes to Drafts once retried") {
    Window w("draft-autosave");
    w.addFolder("INBOX");
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    w.server.refuses = "APPEND";
    w.connect();
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    w.c.draft.subject = "Notes";
    REQUIRE(saveDraft(w.c, ProblemSource_Background));
    w.run();
    // The server refused the save: the user is told, and the store holds the draft for them.
    CHECK(inDrafts(w) == 0);
    CHECK(autosavesOf(w) == 1);
    REQUIRE(!w.c.problems.isEmpty());
    CHECK(w.c.problems.last().what == "saving a message to Drafts");
    Array<HeldMessage> held = heldMessages(w.c);
    REQUIRE(held.count() == 1);
    CHECK(held[0].kind == PrMailHandoffKind_Draft);
    // Closed, the draft stays in the store, and goes to Drafts once the user tries again.
    closeDraft(w.c);
    w.server.refuses.clear();
    retryHeld(w.c, held[0].messageId);
    w.run();
    CHECK(inDrafts(w) == 1);
    CHECK(draftHolds(w, "Notes"));
    CHECK(autosavesOf(w) == 0);
}

TEST_CASE("a draft written while its account has no Drafts folder is held, and goes to the one that a later listing "
        "names once retried") {
    Window w("draft-waits-folder");
    w.addFolder("INBOX");
    w.connect();
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    w.c.draft.subject = "Notes";
    REQUIRE(saveDraft(w.c, ProblemSource_Background));
    w.run();
    CHECK(inDrafts(w) == 0);
    CHECK(autosavesOf(w) == 1);
    Array<HeldMessage> held = heldMessages(w.c);
    REQUIRE(held.count() == 1);
    CHECK(held[0].reason == "the account has no Drafts folder");
    // The folder appears on the server, the next listing names it, and the user tries again.
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    prMailSessionListFolders(w.session, PrMailPriority_Interactive);
    w.run();
    retryHeld(w.c, held[0].messageId);
    w.run();
    CHECK(inDrafts(w) == 1);
    CHECK(draftHolds(w, "Notes"));
    CHECK(autosavesOf(w) == 0);
}

TEST_CASE("a draft discarded leaves the server's Drafts, and the user is told if the store cannot drop its handoff") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    Window w("draft-discard", false, &disk);
    w.addFolder("INBOX");
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    w.connect();
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    w.c.draft.subject = "Notes";
    REQUIRE(saveDraft(w.c, ProblemSource_Background));
    REQUIRE(autosavesOf(w) == 1);
    // The disk fails the drop of the handoff: the draft closes, as the user asked, and they are told.
    disk.failAfter = 1;
    w.c.problemsRequested = false;
    discardDraft(w.c);
    CHECK(!w.c.composing);
    REQUIRE(!w.c.problems.isEmpty());
    CHECK(w.c.problems.last().what == "discarding a draft");
    // The discard is the user's own action, so its failure opens the problems.
    CHECK(w.c.problemsRequested);
    // The save goes and then the discard, which leaves Drafts as it was, and the handoff goes once the disk takes
    // writes again, as the server took it.
    disk.failAfter = 0;
    disk.failed = false;
    w.run();
    CHECK(inDrafts(w) == 0);
    CHECK(autosavesOf(w) == 0);
}

TEST_CASE("a draft continued from Drafts and discarded leaves the list once the server removes it") {
    Window w("draft-discard-shown");
    w.addFolder("INBOX");
    w.addFolder("Drafts", "\\HasNoChildren \\Drafts");
    w.connect();
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.new") == PrStatus_Ok);
    w.settle();
    w.c.draft.subject = "Notes";
    saveDraft(w.c, ProblemSource_Background);
    w.run();
    closeDraft(w.c);
    uint32_t drafts = 0;
    while (drafts < w.c.folders.count() && w.c.folders[drafts].role != PrMailRole_Drafts)
        ++drafts;
    REQUIRE(drafts < w.c.folders.count());
    openFolder(w.c, drafts);
    w.run();
    w.f.frame();
    REQUIRE(w.c.messageCount == 1);
    showMessage(w.c, 0);
    w.run();
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.editDraft") == PrStatus_Ok);
    w.settle();
    REQUIRE(w.c.composing);
    // The discard removes its copies from the server, and the list shows what the server reports.
    discardDraft(w.c);
    w.run();
    w.f.frame();
    CHECK(w.c.messageCount == 0);
}

TEST_CASE("Courier marks a message unread and read again, and deletes it to the trash, showing the next") {
    Window w("delete");
    w.addFolder("INBOX");
    w.addFolder("Trash", "\\HasNoChildren \\Trash");
    w.addMessage("INBOX", 8, "Older", 1, kMessage, "\\Seen");
    w.addMessage("INBOX", 9, "Plans", 2, kMessage);
    w.connect();
    REQUIRE(w.c.reading.uid == 9);
    CHECK(w.c.folders[0].unseen == 0);

    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.toggleRead") == PrStatus_Ok);
    CHECK(!w.seenAt(0));
    CHECK(w.c.folders[0].unseen == 1);
    w.run();
    CHECK(w.commanded("UID STORE 9 -FLAGS (\\Seen)"));
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.toggleRead") == PrStatus_Ok);
    CHECK(w.seenAt(0));
    CHECK(w.c.folders[0].unseen == 0);

    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.delete") == PrStatus_Ok);
    REQUIRE(w.c.messageCount == 1);
    CHECK(w.c.reading.uid == 8);
    CHECK(w.c.folders[0].messages == 1);
    w.run();
    CHECK(w.commanded("UID MOVE 9 \"Trash\""));
    // The server's report of the move leaves the folder as the interface left it.
    CHECK(w.c.messageCount == 1);
    CHECK(w.subjectAt(0) == "Older");
}

TEST_CASE("Courier views an image attachment in the reader, from the message's part, and goes back to the message") {
    Window w("attachment");
    PrFontFamily sans{.generic = PrFontGeneric_SansSerif};
    PrTextFontDesc fontDesc{.set = w.f.fonts, .families = &sans, .familyCount = 1, .style = prFontStyleDefault()};
    PrTextFont* font = prTextFontCreate(&fontDesc);
    HtmlReaderDesc desc;
    desc.clock = &w.f.clock;
    desc.font = font;
    desc.shaper = w.f.shaper;
    desc.compositor = w.f.compositor;
    desc.images = w.f.images;
    desc.textures = w.f.textures;
    desc.compress = w.f.compress;
    w.c.htmlReader = htmlReaderCreate(desc);
    w.addFolder("INBOX");
    w.addMessage("INBOX", 4, "photo", 1, "Content-Type: multipart/mixed; boundary=b\r\n\r\n"
        "--b\r\nContent-Type: text/plain\r\n\r\nSee the photo.\r\n"
        "--b\r\nContent-Type: image/png\r\nContent-Disposition: attachment; filename=dot.png\r\n"
        "Content-Transfer-Encoding: base64\r\n\r\n"
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==\r\n"
        "--b\r\nContent-Type: application/zip\r\nContent-Disposition: attachment; filename=a.zip\r\n\r\nPK\r\n"
        "--b--\r\n");
    w.connect();
    REQUIRE(w.c.reading.attachments.count() == 2);

    viewAttachment(w.c, 0);
    for (uint32_t i = 0; i < 8; ++i) {
        htmlReaderRun(w.c.htmlReader);
        w.settle();
    }
    CHECK(w.c.reading.viewing == 0);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlReaderPage(w.c.htmlReader)));
    PrDomElement* img = nullptr;
    REQUIRE(prCssNodeQuerySelector(prDomDocumentAsNode(document), "img", &img) == PrStatus_Ok);
    REQUIRE(img != nullptr);
    PrHtmlImageElement* image = prHtmlImageElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(img)));
    CHECK(prHtmlImageElementNaturalWidth(image) == 1);

    // A zip can only be saved: the page cannot display it.
    viewAttachment(w.c, 1);
    CHECK(w.c.reading.viewing == 0);
    viewAttachment(w.c, kPrMimePartNone);
    CHECK(w.c.reading.viewing == kPrMimePartNone);
    w.settle();

    htmlReaderDestroy(w.c.htmlReader);
    w.c.htmlReader = nullptr;
    prTextFontRelease(font);
}

TEST_CASE("Courier shows an edit at once, and what the server holds once the server refuses it") {
    Window w("edit-refused");
    w.addFolder("INBOX");
    w.addFolder("Trash", "\\HasNoChildren \\Trash");
    w.addMessage("INBOX", 8, "Older", 1, kMessage, "\\Seen");
    w.addMessage("INBOX", 9, "Plans", 2, kMessage, "\\Seen");
    w.connect();
    REQUIRE(w.c.reading.uid == 9);
    w.server.refuses = "UID STORE";
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.toggleRead") == PrStatus_Ok);
    CHECK(!w.seenAt(0));
    CHECK(w.c.folders[0].unseen == 1);
    size_t problems = w.c.problems.count();
    w.run();
    // The message is read, as the server holds it, and the user hears why.
    CHECK(w.seenAt(0));
    CHECK(w.c.folders[0].unseen == 0);
    REQUIRE(w.c.problems.count() == problems + 1);
    CHECK(w.c.problems.last().what == "marking messages of INBOX");
    // So too a move that the server refuses: the message comes back to the list.
    w.server.refuses = "UID MOVE";
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.delete") == PrStatus_Ok);
    CHECK(w.c.messageCount == 1);
    w.run();
    CHECK(w.c.messageCount == 2);
    CHECK(w.c.problems.last().what == "moving messages of INBOX");
}

TEST_CASE("Courier stops showing an account's edits once its engine goes, and shows what the store holds") {
    Window w("edit-engine-gone");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 9, "Plans", 2, kMessage, "\\Seen");
    w.connect();
    REQUIRE(w.c.reading.uid == 9);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.toggleRead") == PrStatus_Ok);
    CHECK(!w.seenAt(0));
    // The engine that would have made the edit ends before the server answers, and the edit with it.
    setAccountSession(w.c, w.c.account, nullptr);
    CHECK(w.seenAt(0));
    CHECK(w.c.stale);
    setAccountSession(w.c, w.c.account, w.session);
    CHECK(w.seenAt(0));
}

TEST_CASE("Courier tells the user of an edit for an account that is not signed in, and changes nothing") {
    Window w("edit-unsigned");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 9, "Plans", 2, kMessage, "\\Seen");
    w.connect();
    REQUIRE(w.c.reading.uid == 9);
    w.c.sessions.erase(w.c.account);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.toggleRead") == PrStatus_Ok);
    CHECK(w.seenAt(0));
    REQUIRE(!w.c.problems.isEmpty());
    CHECK(w.c.problems.last().what == "marking messages unread");
    CHECK(w.c.problems.last().text == "the account is not signed in");
}

TEST_CASE("Courier selects several messages, and marks, downloads, removes the local copies of and deletes them together") {
    Window w("select");
    w.addFolder("INBOX");
    w.addFolder("Trash", "\\HasNoChildren \\Trash");
    w.addMessage("INBOX", 11, "first", 1, kMessage);
    w.addMessage("INBOX", 12, "second", 2, kMessage);
    w.addMessage("INBOX", 13, "third", 3, kMessage);
    w.connect();
    // The newest message is shown and is the only one selected, and its body is stored.
    REQUIRE(w.c.reading.uid == 13);
    CHECK(w.c.selected.count() == 1);
    PrMailSummary message;
    REQUIRE(messageAt(w.c, 0, &message));
    CHECK(message.bodyKept);
    REQUIRE(messageAt(w.c, 1, &message));
    CHECK(!message.bodyKept);

    // Selecting every row shows a count in the reader.
    editSelection(w.c, PrKitSelectionEdit{.op = PrKitSelectionOp_Replace, .first = 0, .count = 3});
    CHECK(w.c.selected.count() == 3);
    CHECK(w.c.reading.uid == 0);
    w.settle();
    Array<uint32_t> targets = targetMessages(w.c);
    REQUIRE(targets.count() == 3);
    CHECK(targets[0] == 13);
    CHECK(targets[2] == 11);

    // Some are unread, so all are marked read in one command.
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.toggleRead") == PrStatus_Ok);
    CHECK(w.seenAt(1));
    CHECK(w.seenAt(2));
    w.run();
    CHECK(w.commanded("UID STORE 11:13 +FLAGS (\\Seen)"));

    // Toggling deselects the second. The other messages' stored bodies are removed, then restored by a download.
    editSelection(w.c, PrKitSelectionEdit{.op = PrKitSelectionOp_Toggle, .first = 1, .count = 1});
    CHECK(w.c.selected.count() == 2);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.purge") == PrStatus_Ok);
    CHECK(w.c.notice == "local copies removed: 1");
    REQUIRE(messageAt(w.c, 0, &message));
    CHECK(!message.bodyKept);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.download") == PrStatus_Ok);
    w.run();
    CHECK(w.commanded("UID FETCH 13,11 BODY.PEEK[]"));
    REQUIRE(messageAt(w.c, 0, &message));
    CHECK(message.bodyKept);
    REQUIRE(messageAt(w.c, 2, &message));
    CHECK(message.bodyKept);
    REQUIRE(messageAt(w.c, 1, &message));
    CHECK(!message.bodyKept);

    // Both move to the trash immediately, and the remaining message is shown.
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.delete") == PrStatus_Ok);
    CHECK(w.c.messageCount == 1);
    CHECK(w.subjectAt(0) == "second");
    CHECK(w.c.reading.uid == 12);
    CHECK(w.c.selected.count() == 1);
    w.run();
    CHECK(w.commanded("UID MOVE 11,13 \"Trash\""));
    CHECK(w.c.messageCount == 1);
}

TEST_CASE("Courier keeps a selection of several messages while the engine reports changes to their folder") {
    Window w("selection");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 1, "one", 1, kMessage);
    w.addMessage("INBOX", 2, "two", 2, kMessage);
    w.addMessage("INBOX", 3, "three", 3, kMessage);
    w.connect();
    editSelection(w.c, PrKitSelectionEdit{.op = PrKitSelectionOp_Replace, .first = 1, .count = 2});
    REQUIRE(w.c.selected.count() == 2);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.toggleRead") == PrStatus_Ok);
    w.run();
    // The folder update that follows the server applying the change does not affect the selection.
    MailNotice changed{.account = w.c.account};
    changed.kind = PrMailEventKind_Messages;
    changed.folder = "INBOX";
    applyMailEvent(w.c, changed);
    w.settle();
    CHECK(w.c.selected.count() == 2);
    CHECK(w.c.selected.contains(2));
    CHECK(w.c.selected.contains(1));
    CHECK(w.c.reading.uid == 0);
}

TEST_CASE("Courier clears the selection and the reader when the server numbers their folder afresh") {
    Window w("renumbered");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 1, "one", 1, kMessage);
    w.addMessage("INBOX", 2, "two", 2, kMessage);
    w.connect();
    showMessage(w.c, 0);
    w.run();
    REQUIRE(w.c.reading.uid == 2);
    editSelection(w.c, PrKitSelectionEdit{.op = PrKitSelectionOp_Replace, .first = 0, .count = 2});
    REQUIRE(w.c.selected.count() == 2);
    // The server numbers INBOX afresh, keeping the UIDs, which may now name other messages: nothing that the user chose
    // under the old numbering stays chosen, so no command acts on a message that the user did not choose.
    w.server.uidValidity = 2;
    prMailSessionResume(w.session);
    w.run();
    CHECK(w.c.uidValidity == 2);
    CHECK(w.c.selected.count() == 0);
    CHECK(w.c.reading.uid == 0);
    // What the user chooses now is changed, under the new numbering.
    uint32_t problems = w.c.problems.count();
    w.server.commands.clear();
    editSelection(w.c, PrKitSelectionEdit{.op = PrKitSelectionOp_Replace, .first = 0, .count = 1});
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.toggleRead") == PrStatus_Ok);
    w.run();
    CHECK(w.c.problems.count() == problems);
    bool stored = false;
    for (const String& command : w.server.commands)
        stored = stored || prStringStartsWith(command.view(), "UID STORE 2 ");
    CHECK(stored);
}

TEST_CASE("Courier sorts its messages by any column, the earlier sort ordering what the later leaves equal") {
    Window w("sort");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 1, "beta", 1, kMessage, "\\Seen");
    w.addMessage("INBOX", 2, "alpha", 2, kMessage);
    w.addMessage("INBOX", 3, "beta", 3, kMessage);
    w.addMessage("INBOX", 4, "alpha", 4, kMessage, "\\Seen");
    w.connect();
    auto subjects = [&] {
        String order;
        for (uint32_t i = 0; i < w.c.messageCount; ++i)
            formatTo(order, "{}{} ", w.subjectAt(i), messageUidAt(w.c, i));
        return order;
    };
    // Newest first, in the store's order, then reversed.
    CHECK(subjects() == "alpha4 beta3 alpha2 beta1 ");
    w.c.sort = PrKitTableSort{.keys = {{.column = MessageColumn_Date}}, .count = 1};
    w.c.orderStale = true;
    CHECK(subjects() == "beta1 alpha2 beta3 alpha4 ");
    CHECK(messageRowOf(w.c, 4) == 3);

    // By subject, newest first among messages with the same subject. Then by read state, with subject breaking ties.
    w.c.sort = PrKitTableSort{
        .keys = {{.column = MessageColumn_Subject}, {.column = MessageColumn_Date, .descending = true}},
        .count = 2,
    };
    w.c.orderStale = true;
    CHECK(subjects() == "alpha4 alpha2 beta3 beta1 ");
    w.c.sort = PrKitTableSort{.keys = {{.column = MessageColumn_Read}, {.column = MessageColumn_Subject}}, .count = 2};
    w.c.orderStale = true;
    // The shown message, 4, was marked read when shown.
    CHECK(subjects() == "alpha2 beta3 alpha4 beta1 ");
    CHECK(messageRowOf(w.c, 3) == 1);

    // A row selection selects the messages in those rows, in list order.
    editSelection(w.c, PrKitSelectionEdit{.op = PrKitSelectionOp_Replace, .first = 0, .count = 2});
    Array<uint32_t> targets = targetMessages(w.c);
    REQUIRE(targets.count() == 2);
    CHECK(targets[0] == 2);
    CHECK(targets[1] == 3);
    w.settle();
}

TEST_CASE("Courier filters its list by words that a message's senders, recipients or subject hold") {
    Window w("filter");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 1, "Quarterly report", 1, kMessage);
    w.addMessage("INBOX", 2, "Lunch", 2, kMessage);
    w.addMessage("INBOX", 3, "Report draft", 3, kMessage);
    w.server.messages[1].fromName = "\xC3\x89mile Zola";
    w.server.messages[1].fromAddress = "ez@books.example";
    w.connect();
    REQUIRE(w.c.messageCount == 3);
    // The recipient columns are hidden initially.
    CHECK(w.c.hiddenColumns[MessageColumn_To]);
    CHECK(w.c.hiddenColumns[MessageColumn_Cc]);
    CHECK_FALSE(w.c.hiddenColumns[MessageColumn_From]);

    // A word in the subject, ignoring case, newest first.
    setFilter(w.c, "REPORT");
    REQUIRE(w.c.messageCount == 2);
    CHECK(messageUidAt(w.c, 0) == 3);
    CHECK(messageUidAt(w.c, 1) == 1);
    CHECK(messageRowOf(w.c, 2) == kPrMailNone);
    CHECK(statusLine(w.c) == "Inbox   2 of 3 messages");
    // Every word must match, in any field.
    setFilter(w.c, "report  quarterly ");
    CHECK(w.c.messageCount == 1);
    setFilter(w.c, "report lunch");
    CHECK(w.c.messageCount == 0);
    // A non-ASCII sender name, matched by case folding, and the sender and recipient addresses.
    setFilter(w.c, "\xC3\xA9mile");
    REQUIRE(w.c.messageCount == 1);
    CHECK(messageUidAt(w.c, 0) == 2);
    setFilter(w.c, "books.example");
    CHECK(w.c.messageCount == 1);
    setFilter(w.c, "user@example");
    CHECK(w.c.messageCount == 3);

    // A filter combined with a sort by subject.
    w.c.sort = PrKitTableSort{.keys = {{.column = MessageColumn_Subject}}, .count = 1};
    setFilter(w.c, "report");
    REQUIRE(w.c.messageCount == 2);
    CHECK(messageUidAt(w.c, 0) == 1);
    CHECK(messageUidAt(w.c, 1) == 3);
    w.c.sort = PrKitTableSort{.keys = {{.column = MessageColumn_Date, .descending = true}}, .count = 1};

    // The selection keeps only the messages that the list still shows.
    setFilter(w.c, {});
    CHECK(w.c.messageCount == 3);
    CHECK(statusLine(w.c) == "Inbox   3 messages");
    editSelection(w.c, PrKitSelectionEdit{.op = PrKitSelectionOp_Replace, .first = 0, .count = 3});
    REQUIRE(w.c.selected.count() == 3);
    setFilter(w.c, "lunch");
    REQUIRE(w.c.selected.count() == 1);
    CHECK(w.c.selected.contains(2));

    // The filter stays applied as the store changes.
    readStore(w.c);
    CHECK(w.c.messageCount == 1);
    w.settle();
}

TEST_CASE("Courier lists a filter on its pool, and shows the listing of what it asks for as its owner takes it") {
    // The pool outlives the window, whose close waits for the running listing.
    PrTaskPool* pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    REQUIRE(pool != nullptr);
    struct Finished {
        PrMutex mutex{};
        PrCondition done{};
        uint32_t count = 0;
    } finished;
    prMutexInit(&finished.mutex);
    prConditionInit(&finished.done);
    {
        Window w("listing");
        w.addFolder("INBOX");
        w.addMessage("INBOX", 1, "Quarterly report", 1, kMessage);
        w.addMessage("INBOX", 2, "Lunch", 2, kMessage);
        w.addMessage("INBOX", 3, "Report draft", 3, kMessage);
        w.c.pool = pool;
        w.c.listingDone = [&finished] {
            prMutexLock(&finished.mutex);
            ++finished.count;
            prConditionBroadcast(&finished.done);
            prMutexUnlock(&finished.mutex);
        };
        w.connect();
        REQUIRE(w.c.messageCount == 3);
        // Takes listings as they finish, until the list shows the latest requested one.
        uint32_t taken = 0;
        auto settleListing = [&] {
            while (w.c.listShown != w.c.listRequest) {
                prMutexLock(&finished.mutex);
                while (finished.count == taken)
                    prConditionWait(&finished.done, &finished.mutex);
                taken = finished.count;
                prMutexUnlock(&finished.mutex);
                takeListing(w.c);
            }
        };
        // Until its listing is taken, the list shows the previous one and indicates that it is filtering.
        setFilter(w.c, "report");
        CHECK(w.c.messageCount == 3);
        CHECK(prStringFind(statusLine(w.c), "Filtering") != statusLine(w.c).count());
        settleListing();
        REQUIRE(w.c.messageCount == 2);
        CHECK(messageUidAt(w.c, 0) == 3);
        CHECK(statusLine(w.c) == "Inbox   2 of 3 messages");
        // A message moved from the filtered list leaves it at once, before the next listing, and the one before it, the
        // last left, is shown.
        showMessage(w.c, 1);
        REQUIRE(w.c.selected.contains(1));
        moveTargets(w.c, "Archive");
        CHECK(w.c.messageCount == 1);
        CHECK(messageUidAt(w.c, 0) == 3);
        CHECK(w.c.selected.contains(3));
        settleListing();
        CHECK(w.c.messageCount == 1);
        // A filter replaced by the next one before it is shown never appears.
        setFilter(w.c, "lunch");
        setFilter(w.c, "draft");
        settleListing();
        REQUIRE(w.c.messageCount == 1);
        CHECK(messageUidAt(w.c, 0) == 3);
        // Without a filter, the list uses the store's order immediately: the two messages left.
        setFilter(w.c, {});
        CHECK(w.c.messageCount == 2);
        CHECK(w.c.listShown == w.c.listRequest);
        // A listing that runs as a message moves away lists the store from before the move, and does not bring it back.
        setFilter(w.c, "report");
        settleListing();
        setFilter(w.c, "draft");
        REQUIRE(messageUidAt(w.c, 0) == 3);
        uint32_t before = finished.count;
        showMessage(w.c, 0);
        moveTargets(w.c, "Archive");
        CHECK(messageRowOf(w.c, 3) == kPrMailNone);
        prMutexLock(&finished.mutex);
        while (finished.count == before)
            prConditionWait(&finished.done, &finished.mutex);
        prMutexUnlock(&finished.mutex);
        takeListing(w.c);
        CHECK(messageRowOf(w.c, 3) == kPrMailNone);
        settleListing();
        CHECK(messageRowOf(w.c, 3) == kPrMailNone);
        // A listing still running when Courier closes stops, and the close waits for it.
        setFilter(w.c, "lunch");
        w.settle();
    }
    prTaskPoolDestroy(pool);
    prConditionReset(&finished.done);
    prMutexReset(&finished.mutex);
}

TEST_CASE("Courier moves a message back from the trash to the inbox, or to another folder") {
    Window w("restore");
    w.addFolder("INBOX");
    w.addFolder("Trash", "\\HasNoChildren \\Trash");
    w.addFolder("Archive");
    w.addMessage("INBOX", 4, "keep", 1, kMessage);
    w.addMessage("INBOX", 5, "oops", 2, kMessage);
    w.connect();
    REQUIRE(w.c.reading.uid == 5);
    // A message in the inbox has no Move to Inbox.
    PrCommandIndex toInbox = prCommandRegistryFind(w.c.commands, "message.moveToInbox");
    CHECK((prCommandRegistryState(w.c.commands, toInbox) & PrCommandStateFlag_Disabled) != 0);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.delete") == PrStatus_Ok);
    w.run();
    CHECK(w.commanded("UID MOVE 5 \"Trash\""));
    // The trash holds it under the UID that the server assigned there.
    uint32_t trash = 0;
    for (uint32_t i = 0; i < w.c.folders.count(); ++i) {
        if (w.c.folders[i].role == PrMailRole_Trash)
            trash = i;
    }
    openFolder(w.c, trash);
    w.run();
    REQUIRE(w.c.messageCount == 1);
    CHECK(w.subjectAt(0) == "oops");
    uint32_t uid = messageUidAt(w.c, 0);
    CHECK(prCommandRegistryState(w.c.commands, toInbox) == 0);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.moveToInbox") == PrStatus_Ok);
    CHECK(w.c.messageCount == 0);
    w.run();
    CHECK(w.commanded(format("UID MOVE {} \"INBOX\"", uid)));

    // A move to a folder listed in the menu.
    openFolder(w.c, 0);
    w.run();
    REQUIRE(w.c.messageCount == 2);
    // A move to no folder is no deletion, which asks first where it is permanent.
    moveTargets(w.c, "");
    CHECK(w.c.messageCount == 2);
    moveTargets(w.c, "Archive");
    w.run();
    CHECK(w.c.messageCount == 1);
    uint32_t inArchive = 0;
    for (const Served& message : w.server.messages)
        inArchive += message.folder == "Archive" ? 1 : 0;
    CHECK(inArchive == 1);
}

TEST_CASE("Courier asks before it deletes messages permanently, as from an account without a trash") {
    Window w("delete-confirm");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 4, "keep", 1, kMessage);
    w.addMessage("INBOX", 5, "gone", 2, kMessage);
    w.connect();
    REQUIRE(w.c.reading.uid == 5);
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.delete") == PrStatus_Ok);
    w.run();
    // Nothing is deleted yet; the confirmation opens and keeps what it would delete.
    CHECK(w.c.messageCount == 2);
    CHECK(!w.commanded("UID EXPUNGE"));
    w.settle();
    CHECK(!w.c.deleting.requested);
    REQUIRE(w.c.deleting.uids.count() == 1);
    CHECK(w.c.deleting.uids[0] == 5);
    deleteConfirmed(w.c);
    w.run();
    CHECK(w.c.messageCount == 1);
    CHECK(w.subjectAt(0) == "keep");
    CHECK(w.c.deleting.uids.isEmpty());
}

TEST_CASE("Courier moves messages to a folder that its picker finds, and offers the recent ones first") {
    Window w("picker");
    w.addFolder("INBOX");
    w.addFolder("Archive");
    w.addFolder("Receipts");
    w.addMessage("INBOX", 4, "first", 1, kMessage);
    w.addMessage("INBOX", 5, "second", 2, kMessage);
    w.connect();
    REQUIRE(w.c.messageCount == 2);
    // The picker filters folders by what is typed, and moves the messages to the chosen folder.
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.moveTo") == PrStatus_Ok);
    // Focus moves to the picker's search row in the frame after it opens.
    w.settle();
    w.settle();
    w.f.type("rec");
    w.settle();
    w.f.key(PrAppKey_Enter);
    w.run();
    CHECK(w.c.messageCount == 1);
    CHECK(w.commanded("UID MOVE 5 \"Receipts\""));
    REQUIRE(w.c.recentMoves.count() == 1);
    CHECK(w.c.recentMoves[0] == "Receipts");
    // Next time, the last chosen folder comes first, and the picker starts with an empty query.
    CHECK(w.c.moveQuery.isEmpty());
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "message.moveTo") == PrStatus_Ok);
    w.settle();
    w.settle();
    w.f.key(PrAppKey_Enter);
    w.run();
    CHECK(w.c.messageCount == 0);
    CHECK(w.commanded("UID MOVE 4 \"Receipts\""));
}

TEST_CASE("Tab moves between the fields of the settings, as it does where no draft is written") {
    Window w("tab");
    w.addFolder("INBOX");
    w.connect();
    editAccount(w.c, w.c.account);
    w.settle();
    w.settle();
    PrLayoutNode first = prUiFocus(w.f.ui);
    REQUIRE(first != kPrLayoutNodeNone);
    w.f.key(PrAppKey_Tab);
    w.settle();
    PrLayoutNode second = prUiFocus(w.f.ui);
    CHECK(second != kPrLayoutNodeNone);
    CHECK(second != first);
    w.f.key(PrAppKey_Tab, PrAppModifierFlag_Shift);
    w.settle();
    CHECK(prUiFocus(w.f.ui) == first);
}

TEST_CASE("the folder pane shows each account under a heading, which collapses it, and opens a folder of either") {
    Window w("sidebar");
    w.addFolder("INBOX");
    w.addFolder("Archive");
    w.connect();
    PrMailAccountId first = w.c.account;
    // A single account has no heading.
    REQUIRE(w.c.sidebar.count() == 2);
    CHECK(!w.c.sidebar[0].heading);

    PrMailAccountId second =
        w.addAccount(Account{.address = "ann@example.org", .username = "ann", .imapHost = "imap.example.org", .imapPort = 993});
    REQUIRE(w.c.sidebar.count() == 4);
    CHECK(w.c.sidebar[0].heading);
    CHECK(w.c.sidebar[0].text == "user@example.com");
    CHECK(w.c.sidebar[1].folder.name == "INBOX");
    CHECK(w.c.sidebar[3].heading);
    CHECK(w.c.sidebar[3].account == second);
    // The cursor is on the open folder's row.
    CHECK(w.c.folderCursor.lead == 1);

    // An account heading collapses, hiding its folders, and expands again.
    foldSidebarRow(w.c, 0, SidebarFold_Collapse);
    REQUIRE(w.c.sidebar.count() == 2);
    CHECK(w.c.sidebar[1].account == second);
    foldSidebarRow(w.c, 0, SidebarFold_Expand);
    CHECK(w.c.sidebar.count() == 4);

    // Each heading shows its account's connection state until the account is ready. A heading without an engine shows
    // "not running", and a refused one says so, while the status line still describes the shown account.
    CHECK(accountProgress(w.c, first).isEmpty());
    CHECK(accountProgress(w.c, second) == "not running");
    // A session that cannot reach the server that renews its sign-in is offline before it has an engine.
    applyMailEvent(w.c, MailNotice{.account = second, .state = PrMailState_Offline});
    CHECK(accountProgress(w.c, second) == "offline");
    // An account whose engine waits for another to let it go says that it is in use, and the problem log says why.
    MailNotice held{.account = second, .state = PrMailState_Held};
    held.text = "the account is in use elsewhere";
    applyMailEvent(w.c, held);
    CHECK(accountProgress(w.c, second) == "in use");
    bool logged = false;
    for (const Problem& problem : w.c.problems)
        logged = logged || (problem.account == second && problem.text == held.text);
    CHECK(logged);
    MailNotice refused{.account = second, .state = PrMailState_Refused};
    refused.text = "no password is kept";
    applyMailEvent(w.c, refused);
    CHECK(accountProgress(w.c, second) == "refused");
    CHECK(prStringFind(statusLine(w.c), "refused") == statusLine(w.c).view().size);

    // Opening the other account's folder shows that account. Opening the first account's folder shows it again.
    openSidebarRow(w.c, 2);
    CHECK(w.c.folder == "Archive");
    w.run();
    REQUIRE(w.c.folders.count() == 2);
    CHECK(w.c.account == first);
    // Activating the heading of an account without folders shows that account and puts the cursor on the heading.
    openSidebarRow(w.c, 3);
    CHECK(w.c.account == second);
    CHECK(w.c.folderCursor.lead == 3);
    CHECK(w.c.folders.isEmpty());
    CHECK(w.c.folder.isEmpty());
    CHECK(statusLine(w.c) == "signing in failed: no password is kept");
    openSidebarRow(w.c, 1);
    CHECK(w.c.account == first);
    CHECK(w.c.folder == "INBOX");
}

TEST_CASE("a failure of the engine is a problem, which the status line counts, and a refused change opens") {
    Window w("problems");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 4, "first", 1, kMessage);
    // As iCloud rejected a LIST form that it did not support.
    w.server.refuses = "LIST";
    w.connect();
    REQUIRE(w.c.problems.count() == 1);
    CHECK(w.c.problems[0].account == w.c.account);
    CHECK(w.c.problems[0].what == "listing the folders");
    CHECK(w.c.problems[0].text == "Parse Error");
    // A background failure is added to the problems list, and the account's heading shows it.
    CHECK(!w.c.problemsRequested);
    CHECK(accountProgress(w.c, w.c.account) == "error");

    // A repeat of the same failure increments the same problem.
    MailNotice failed{.account = w.c.account, .kind = PrMailEventKind_Finished, .status = PrStatus_Io};
    failed.text = "Parse Error";
    failed.work = PrMailWork_ListFolders;
    applyMailEvent(w.c, failed);
    REQUIRE(w.c.problems.count() == 1);
    CHECK(w.c.problems[0].count == 2);

    // A draft's save that the server rejects is the user's own, so it opens the problems dialog.
    MailNotice refused{.account = w.c.account, .kind = PrMailEventKind_Finished, .status = PrStatus_Io};
    refused.work = PrMailWork_Append;
    refused.folder = "Drafts";
    refused.text = "NO [CANNOT] not allowed";
    applyMailEvent(w.c, refused);
    REQUIRE(w.c.problems.count() == 2);
    CHECK(w.c.problems[1].what == "saving a message to Drafts");
    CHECK(w.c.problemsRequested);
    w.settle();
    w.settle();
    CHECK(!w.c.problemsRequested);
    String report = problemsReport(w.c);
    CHECK(prStringFind(report.view(), "user@example.com  listing the folders: Parse Error (2 times)") !=
        report.view().size);
    CHECK(prStringFind(report.view(), "saving a message to Drafts: NO [CANNOT] not allowed") != report.view().size);
}

TEST_CASE("the folder pane is a tree: roles at the top, the rest under their parents, which fold, as the keys walk it") {
    Window w("tree");
    w.f.build = [&w](PrLayoutNode root) { buildCourier(w.c, root, PrVec2{800, 600}); };
    w.addFolder("INBOX");
    w.addFolder("[Gmail]", "\\HasChildren \\Noselect");
    w.addFolder("[Gmail]/Drafts", "\\HasNoChildren \\Drafts");
    w.addFolder("[Gmail]/Important", "\\HasNoChildren");
    w.addFolder("Projects", "\\HasChildren");
    w.addFolder("Projects/Atlas", "\\HasChildren");
    w.addFolder("Projects/Atlas/Notes", "\\HasNoChildren");
    w.connect();
    w.addAccount(Account{.address = "ann@example.org", .username = "ann", .imapHost = "imap.example.org", .imapPort = 993});
    auto rows = [&w] {
        String shown;
        for (const SidebarRow& row : w.c.sidebar) {
            PrStringView name = row.heading ? row.text.view() : row.folder.name.view();
            formatTo(shown, "{}{}{} ", row.place.depth, row.place.hasChildren ? "+" : "", name);
        }
        return shown;
    };
    // Drafts has a role, so it moves out of [Gmail] to the top level, beside Inbox.
    CHECK(rows() == "0+user@example.com 1INBOX 1[Gmail]/Drafts 1+[Gmail] 2[Gmail]/Important 1+Projects "
        "2+Projects/Atlas 3Projects/Atlas/Notes 0ann@example.org ");
    // A folder collapses, and stays collapsed when the store is reread.
    foldSidebarRow(w.c, 5, SidebarFold_Collapse);
    readSidebar(w.c);
    CHECK(rows() == "0+user@example.com 1INBOX 1[Gmail]/Drafts 1+[Gmail] 2[Gmail]/Important 1+Projects 0ann@example.org ");
    foldSidebarRow(w.c, 5, SidebarFold_Expand);

    // Keys navigate the tree from Inbox: Left moves up to the account and collapses it; Right expands it again.
    w.settle();
    w.f.click({100, 67});
    w.settle();
    REQUIRE(w.c.folderCursor.lead == 1);
    w.f.key(PrAppKey_Left);
    w.settle();
    CHECK(w.c.folderCursor.lead == 0);
    w.f.key(PrAppKey_Left);
    w.settle();
    CHECK(w.c.sidebar.count() == 2);
    w.f.key(PrAppKey_Right);
    w.settle();
    CHECK(w.c.sidebar.count() == 9);
    // The cursor can move to a folder without messages, while the shown folder stays the same.
    w.f.key(PrAppKey_Down);
    w.f.key(PrAppKey_Down);
    w.settle();
    CHECK(w.c.folder == "[Gmail]/Drafts");
    w.f.key(PrAppKey_Down);
    w.settle();
    CHECK(w.c.folderCursor.lead == 3);
    CHECK(w.c.folder == "[Gmail]/Drafts");
}

TEST_CASE("dates and counts are written in the user's locale and time zone, and again as either changes") {
    Window w("locale");
    w.addFolder("INBOX");
    w.addMessage("INBOX", 3, "remote", 1, kMessage);
    w.connect();
    REQUIRE(w.c.reading.uid == 3);
    // Without an app, the locale is en-US and the zone UTC.
    CHECK(summaryHeader(w.c).date == "Tuesday, December 1, 2026 at 9:00 AM");
    struct FakeApp {
        PrApp app{};
        PrStringView languages;
        PrStringView zone;
    } fake;
    fake.app.languagesFn = [](const PrApp* app, PrTextBuffer* out) {
        prTextBufferAppend(out, reinterpret_cast<const FakeApp*>(app)->languages);
    };
    fake.app.timeZoneFn = [](const PrApp* app, PrTextBuffer* out) {
        prTextBufferAppend(out, reinterpret_cast<const FakeApp*>(app)->zone);
    };
    fake.languages = "de_DE";
    fake.zone = "Europe/Berlin";
    w.c.app = &fake.app;
    readLocale(w.c);
    CHECK(summaryHeader(w.c).date == "Dienstag, 1. Dezember 2026 um 10:00");
    // A zone that the database does not name is UTC, and the first language with a locale is the one used.
    fake.languages = "x-private,fr-CA";
    fake.zone = "Nowhere/Special";
    readLocale(w.c);
    CHECK(summaryHeader(w.c).date == "mardi 1 décembre 2026 à 09 h 00");
    w.c.app = nullptr;
}

TEST_CASE("a message shown before its engine runs, whose bytes are not kept, has them fetched once the engine starts") {
    {
        Window w("late");
        w.addFolder("INBOX");
        w.addMessage("INBOX", 3, "remote", 1, kMessage);
        w.connect();
        REQUIRE(w.c.reading.uid == 3);
        uint32_t uid = 3;
        REQUIRE(prMailStorePurge(w.store, w.c.account, "INBOX", &uid, 1) == 1);
    }
    Window w("late", true);
    w.addFolder("INBOX");
    w.addMessage("INBOX", 3, "remote", 1, kMessage);
    // The store has the message without its body, and there is no engine yet to fetch it. Its header comes from the
    // stored envelope.
    REQUIRE(w.c.reading.uid == 3);
    CHECK(!w.c.reading.loaded);
    ShownHeader header = summaryHeader(w.c);
    CHECK(header.subject == "remote");
    CHECK(header.from == "Ann <ann@example.com>");
    CHECK(header.to == "User <user@example.com>");
    CHECK(header.date == "Tuesday, December 1, 2026 at 9:00 AM");
    w.connect();
    CHECK(w.commanded("UID FETCH 3 BODY.PEEK[]"));
    CHECK(w.c.reading.loaded);
    CHECK(w.c.reading.text == "Hello there.\r\n");
}

TEST_CASE("a kept secret says which way of signing in it is for, and serves no other") {
    String password = storedSecret(PrMailSignIn_Password, "hunter2");
    String token = storedSecret(PrMailSignIn_Token, "refresh-1");
    PrStringView secret{};
    CHECK(secretFor(password.view(), PrMailSignIn_Password, &secret));
    CHECK(secret == "hunter2");
    CHECK_FALSE(secretFor(password.view(), PrMailSignIn_Token, &secret));
    CHECK(secretFor(token.view(), PrMailSignIn_Token, &secret));
    CHECK(secret == "refresh-1");
    CHECK_FALSE(secretFor(token.view(), PrMailSignIn_Password, &secret));
    CHECK_FALSE(secretFor("hunter2", PrMailSignIn_Password, &secret));
}

TEST_CASE("closing the settings ends the sign-in that they show") {
    Window w("sign-in-closed");
    uint32_t cancelled = 0;
    w.c.beginSignIn = [](const SignIn&, uint32_t) {};
    w.c.cancelSignIn = [&cancelled] { ++cancelled; };
    editAccount(w.c, 0);
    AccountForm& form = w.c.accountForm;
    form.signIn.by = PrMailSignIn_Token;
    form.signIn.clientId = "client-1";
    form.signIn.tenant = "example.org";
    signInAccount(w.c);
    REQUIRE(form.signingIn);
    w.settle();
    REQUIRE(w.c.settingsShown);
    w.f.key(PrAppKey_Escape);
    w.settle();
    CHECK(!w.c.settingsShown);
    CHECK(!w.c.accountForm.signingIn);
    CHECK(cancelled == 1);
}

TEST_CASE("the settings sign an account in to Microsoft, and keep its refresh token and how it signs in") {
    Window w("microsoft");
    SecretStore secretStore;
    secretStore.attach(w.c);
    Array<String> begun;
    w.c.beginSignIn = [&](const SignIn& signIn, uint32_t) {
        begun.push(format("{} {}", signIn.tenant, signIn.clientId));
    };
    w.c.startAccount = [](PrMailAccountId) {};
    w.c.stopAccount = [](PrMailAccountId) {};

    editAccount(w.c, 0);
    AccountForm& form = w.c.accountForm;
    form.signIn.by = PrMailSignIn_Token;
    form.address = "pat@example.org";
    // Signing in requires the client ID and the tenant.
    signInAccount(w.c);
    CHECK(begun.isEmpty());
    CHECK(form.signInStatus == "Enter the client ID and the tenant first.");
    form.signIn.clientId = "client-1";
    form.signIn.tenant = "example.org";
    // Saving requires signing in first.
    CHECK(!saveAccount(w.c));
    CHECK(form.error == "Sign in with Microsoft first.");
    signInAccount(w.c);
    REQUIRE(begun.count() == 1);
    CHECK(begun[0] == "example.org client-1");
    CHECK(form.signingIn);
    // A report of an earlier sign-in, still queued when this one began, changes nothing.
    uint32_t serial = form.signInSerial;
    applySignIn(w.c, SignInNotice{.serial = serial - 1, .kind = PrOauthEventKind_Tokens, .refreshToken = String("old")});
    CHECK(form.signingIn);
    CHECK(form.refreshToken.isEmpty());
    applySignIn(w.c,
        SignInNotice{.serial = serial, .kind = PrOauthEventKind_Code, .userCode = "ABCD", .verificationUri = "https://x"});
    CHECK(form.signInCode == "ABCD");
    applySignIn(w.c, SignInNotice{.serial = serial, .kind = PrOauthEventKind_Tokens, .refreshToken = String("refresh-1")});
    CHECK(!form.signingIn);
    CHECK(form.refreshToken.view() == "refresh-1");
    // Closing the settings and opening them again keeps the account that the user began, and its sign-in.
    REQUIRE(prCommandRegistryRunDirect(w.c.commands, "app.settings") == PrStatus_Ok);
    CHECK(w.c.accountForm.refreshToken.view() == "refresh-1");
    CHECK(w.c.accountForm.address == "pat@example.org");
    // The token belongs to the client ID and tenant that the sign-in was for, so it is not saved for others.
    form.signIn.tenant = "other.example";
    CHECK(!saveAccount(w.c));
    CHECK(form.error == "The sign-in was for another client ID or tenant. Sign in again.");
    form.signIn.tenant = "example.org";

    // Once saved, it signs in to Microsoft 365's servers, and the credential store keeps its refresh token. The form no
    // longer asks for the account to be saved.
    CHECK(form.signInStatus == "Signed in. Save the account to keep it.");
    REQUIRE(saveAccount(w.c));
    CHECK(form.signInStatus.isEmpty());
    PrMailAccountId id = form.id;
    CHECK(secretStore.at(credentialOf(w.c, id)) == "token:refresh-1");
    const Account* record = findAccount(w.c.profile, id);
    REQUIRE(record != nullptr);
    CHECK(record->imapHost == "outlook.office365.com");
    CHECK(record->smtpHost == "smtp.office365.com");
    CHECK(record->smtpPort == 587);
    SignIn signIn = record->signIn;
    CHECK(signIn.by == PrMailSignIn_Token);
    CHECK(signIn.clientId == "client-1");
    CHECK(signIn.tenant == "example.org");
    // The account's form shows its sign-in method.
    editAccount(w.c, id);
    CHECK(w.c.accountForm.signIn.by == PrMailSignIn_Token);
    CHECK(w.c.accountForm.signIn.tenant == "example.org");
    // The token belongs to the application and organization that it was issued for, so another needs a new sign-in.
    w.c.accountForm.signIn.clientId = "client-2";
    CHECK(!saveAccount(w.c));
    CHECK(w.c.accountForm.error == "Sign in with Microsoft first.");
    w.c.accountForm.signIn.clientId = "client-1";

    // Signing in with a password instead needs the password, and then keeps it in the token's place.
    w.c.accountForm.signIn.by = PrMailSignIn_Password;
    CHECK(!saveAccount(w.c));
    CHECK(w.c.accountForm.error == "The password is missing.");
    CHECK(secretStore.at(credentialOf(w.c, id)) == "token:refresh-1");
    w.c.accountForm.password.assign("hunter2");
    // A credential store that refuses the password changes nothing, so the account never signs in with the token as a
    // password.
    secretStore.refuses = true;
    CHECK(!saveAccount(w.c));
    CHECK(w.c.accountForm.error == "The account's secret could not be kept in the credential store.");
    CHECK(secretStore.at(credentialOf(w.c, id)) == "token:refresh-1");
    CHECK(findAccount(w.c.profile, id)->signIn.by == PrMailSignIn_Token);
    secretStore.refuses = false;
    REQUIRE(saveAccount(w.c));
    CHECK(secretStore.at(credentialOf(w.c, id)) == "password:hunter2");
    CHECK(findAccount(w.c.profile, id)->signIn.by != PrMailSignIn_Token);
}

TEST_CASE("an account whose changes cannot be saved keeps its settings and its secret, and forgets the new one") {
    Window w("unsaved");
    SecretStore secretStore;
    secretStore.attach(w.c);
    Array<String> events;
    w.c.startAccount = [&](PrMailAccountId id) { events.push(format("start {}", id)); };
    w.c.stopAccount = [&](PrMailAccountId id) { events.push(format("stop {}", id)); };
    editAccount(w.c, 0);
    w.c.accountForm.address = "ann@example.org";
    w.c.accountForm.imapHost = "imap.example.org";
    w.c.accountForm.password.assign("old");
    REQUIRE(saveAccount(w.c));
    PrMailAccountId id = w.c.accountForm.id;
    String credential = credentialOf(w.c, id);
    events.clear();

    // New servers, with the password for them, and a profile that cannot be written.
    editAccount(w.c, id);
    w.c.accountForm.imapHost = "imap.elsewhere.example";
    w.c.accountForm.password.assign("new");
    String missing = format("{}/courier-missing/profile", PR_COURIER_TEST_DIR);
    w.c.profile.fs = systemFiles();
    w.c.profile.directory = missing;
    CHECK(!saveAccount(w.c));
    CHECK(w.c.accountForm.error == "The account could not be saved.");
    // The account signs in as before: its old servers, with the old password, which is all that the credential store
    // holds.
    const Account* record = findAccount(w.c.profile, id);
    REQUIRE(record != nullptr);
    CHECK(record->imapHost == "imap.example.org");
    CHECK(record->credential == credential);
    CHECK(secretStore.at(credential) == "password:old");
    CHECK(secretStore.secrets.count() == 1);
    REQUIRE(events.count() == 2);
    CHECK(events[0] == format("stop {}", id));
    CHECK(events[1] == format("start {}", id));

    // Once the profile can be written, the change is saved, and the old password goes.
    w.c.profile.directory.clear();
    REQUIRE(saveAccount(w.c));
    record = findAccount(w.c.profile, id);
    REQUIRE(record != nullptr);
    CHECK(record->imapHost == "imap.elsewhere.example");
    CHECK(secretStore.at(record->credential) == "password:new");
    CHECK(secretStore.secrets.count() == 1);
}

TEST_CASE("a sender's avatar names them by their name, or by their address, with one color for each address") {
    CHECK(senderName("Ann Example <ann@example.com>") == "Ann Example");
    CHECK(senderName("bob@example.com") == "bob@example.com");
    CHECK(senderName("\"carol@example.com\" <carol@example.com>") == "carol@example.com");
    CHECK(senderName("=?utf-8?Q?=C3=89mile_Zola?= <ez@example.com>") == "\xC3\x89mile Zola");
    CHECK(senderName("").isEmpty());
    CHECK(senderSeed("Ann <ann@example.com>") == senderSeed("ANN@Example.com"));
    CHECK(senderSeed("Ann <ann@example.com>") != senderSeed("bob@example.com"));
}

TEST_CASE("the reader shows a sender's photo, a logo only where DMARC passed, and queues what the cache lacks") {
    Window w("avatars");
    PrStorage* cache = prStorageMemoryCreate(1 << 20, PrStorageEviction_LeastRecentlyUsed, systemClock());
    PrDrawRenderer* rasterizer = harnessMemoryRenderer();
    PrImageSvgDesc svgDesc{.rasterizer = rasterizer};
    PrImageCodec* svg = prImageSvgCreate(&svgDesc);
    PrImageCodecSet* images = prImageCodecSetCreate(&svg, 1);
    PrTextureFormat* format = prImageTextureFormatCreate(images, PrImageTextureColor_Srgb);
    PrTextureFormatSet* formats = prTextureFormatSetCreate(&format, 1);
    // Without a pool, the catalog opens a source during the request that creates it.
    PrTextureCatalogDesc catalogDesc = prTextureCatalogDescDefault(formats);
    PrTextureCatalog* catalog = prTextureCatalogCreate(&catalogDesc);
    Array<String> wanted;
    w.c.senderCache = cache;
    w.c.senderTextures = catalog;
    w.c.wantSender = [&wanted](PrStringView address, Privacy) { wanted.push(String(address)); };
    // The cache holds a logo for example.com.
    PrStringView logo = "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 1 1'><rect width='1' height='1'/></svg>";
    prMailSenderImageWrite(cache, senderImageKey(PrMailSenderImageKind_Logo, "ann@example.com"), prStringBytes(logo));

    ShownHeader shown{.fromField = "Ann <ann@example.com>"};
    // With all privacy settings off, a sender shows as initials and nothing is looked up.
    CHECK(senderAvatar(w.c, shown) == nullptr);
    CHECK(wanted.isEmpty());
    PrMailSenderImageKindFlags both = PrMailSenderImageKindFlag_Photo | PrMailSenderImageKindFlag_Logo;
    REQUIRE(setPrivacy(w.c, Privacy{.images = both}));
    CHECK(w.c.profile.privacy.allows(PrMailSenderImageKind_Photo));
    CHECK(w.c.profile.privacy.allows(PrMailSenderImageKind_Logo));
    // An image claims that its person or domain sent the message, so from the header alone, before the message shows
    // whether it passed DMARC, nothing shows, and nothing is looked up, which would tell the sender's domain of it.
    CHECK(senderAvatar(w.c, shown) == nullptr);
    CHECK(wanted.isEmpty());
    // Once the message is read, the logo shows only if it passed DMARC for the domain.
    shown.loaded = true;
    shown.authentication.push(String("mx.example.net; dmarc=pass header.from=other.example"));
    applySenderImages(w.c);
    CHECK(senderAvatar(w.c, shown) == nullptr);
    shown.authentication.clear();
    shown.authentication.push(String("mx.example.net; dmarc=pass (p=REJECT) header.from=example.com"));
    applySenderImages(w.c);
    // The account's provider is not one that Courier knows, so it trusts no server until one is set.
    CHECK(senderAvatar(w.c, shown) == nullptr);
    CHECK(wanted.isEmpty());
    findAccount(w.c.profile, w.c.account)->authServer = "mx.example.net";
    applySenderImages(w.c);
    CHECK(senderAvatar(w.c, shown) != nullptr);
    // The verified sender's photo, which the cache lacks, is looked up then, once.
    REQUIRE(wanted.count() == 1);
    CHECK(wanted[0] == "ann@example.com");
    CHECK(senderAvatar(w.c, shown) != nullptr);
    CHECK(wanted.count() == 1);
    // Without that verification, no image shows: anyone can write the sender's address in From.
    ShownHeader forged = shown;
    forged.authentication.clear();
    CHECK(senderAvatar(w.c, forged) == nullptr);
    // A sender whose loaded message failed DMARC is not looked up at all.
    REQUIRE(setPrivacy(w.c, Privacy{.images = PrMailSenderImageKindFlag_Logo}));
    applySenderImages(w.c);
    wanted.clear();
    ShownHeader failed{.loaded = true, .fromField = "Bob <bob@mail.other.example>"};
    CHECK(senderAvatar(w.c, failed) == nullptr);
    CHECK(wanted.isEmpty());

    REQUIRE(setPrivacy(w.c, Privacy{}));
    CHECK_FALSE(w.c.profile.privacy.allows(PrMailSenderImageKind_Photo));
    applySenderImages(w.c);
    CHECK(senderAvatar(w.c, shown) == nullptr);
    w.c.senderCache = nullptr;
    applySenderImages(w.c);
    w.c.senderTextures = nullptr;
    prTextureCatalogDestroy(catalog);
    prTextureFormatSetDestroy(formats);
    prImageCodecSetDestroy(images);
    prDrawRendererDestroy(rasterizer);
    prStorageDestroy(cache);
}
