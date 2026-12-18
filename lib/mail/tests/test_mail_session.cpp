// Tests mail sessions over the null network, whose clock the test moves.

#include "pr/alloc.h"
#include "pr/array.h"
#include "pr/file.h"
#include "pr/http_backend.h"
#include "pr/mail_session.h"
#include "pr/mail_store.h"
#include "pr/net_null.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/simulated_disk.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

void removeEntry(void* PR_NULLABLE context, const PrFileDirectoryEntry* entry) {
    prFileRemove(systemFiles(), format("{}/{}", *static_cast<const String*>(context), entry->name));
}

// Returns the kinds of `account`'s handoffs, in the order written, each "submit", "draft" or "sent", with "held" after
// one that is held.
String handoffsOf(PrMailStore* store, PrMailAccountId account) {
    static const char* const kKinds[] = {"submit", "draft", "sent"};
    PrMailView* view = prMailStoreView(store);
    Array<PrMailHandoff> handoffs(prMailViewHandoffs(view, account, nullptr, 0));
    prMailViewHandoffs(view, account, handoffs.data(), handoffs.count());
    String kinds;
    for (const PrMailHandoff& handoff : handoffs) {
        if (!kinds.isEmpty())
            kinds.append(' ');
        kinds.append(kKinds[handoff.kind]);
        if (handoff.held)
            kinds.append(" held");
    }
    prMailViewRelease(view);
    return kinds;
}

// Writes a submission of a message with a Bcc field, whose Message-ID is m@example.com, from `account`.
void putMessage(PrMailStore* store, PrMailAccountId account) {
    PrStringView recipient = "ann@example.com";
    PrMailHandoffDesc desc{
        .account = account,
        .kind = PrMailHandoffKind_Submit,
        .bytes = prStringBytes("Message-ID: <m@example.com>\r\nBcc: bo@example.com\r\nSubject: hi\r\n\r\nhi\r\n"),
        .from = "user@example.com",
        .recipients = &recipient,
        .recipientCount = 1,
    };
    REQUIRE(prMailStoreHandoff(store, &desc));
}

// A request to the provider of the fake HTTP source (Sessioned::provides), which waits for the test to answer it.
struct TokenRequest {
    PrHttpExchange base;
    PrHttpExchangeFn event;
    void* PR_NULLABLE context;
    String body;
    size_t read;
    bool destroyed;
};

// A session of an account whose servers the test plays, recording what the session reports.
struct Sessioned {
    PrNet* net = prNetNullCreate(manualClock());
    PrMailStore* store = nullptr;
    PrMailAccountId account = 0;
    PrMailSessionDesc desc{};
    PrMailSession* session = nullptr;
    PrNetStream* imap = nullptr;            // the server end of the latest IMAP connection
    PrNetStream* smtp = nullptr;            // the server end of the latest SMTP connection, if the test plays SMTP
    bool playsSmtp = false;
    String imapSent;                        // what the session sent to the IMAP server, and to the SMTP server
    String smtpSent;
    Array<String> connects;                 // "imap host:port" or "smtp host:port prelude", one per connection
    Array<PrMailState> states;
    Array<String> reasons;
    Array<String> sent;                     // "message outcome reason", one per report of the sender
    Array<uint32_t> sendTries;              // each report's PrMailEvent::tries
    size_t imapAnswered = 0;                // how much of imapSent the test has answered
    Array<String> failures;                 // "work: text", one per operation of the session's that failed

    bool destroysWhenRefused = false;      // the owner destroys the session when it reports Refused

    // For a session that signs in with a token: the HTTP source that reaches its provider, whose requests wait for the
    // test to answer them (answerToken).
    PrHttp http{};
    PrOauthProvider oauth{
        .deviceEndpoint = "https://provider.example/devicecode",
        .tokenEndpoint = "https://provider.example/token",
        .clientId = "courier",
        .scope = "mail",
    };
    Array<TokenRequest*> requests;
    uint32_t tokensAnswered = 0;

    // A session for an account at example.com, except that one that signs in with a token is at its provider, unless
    // `foreign`. Its store is on the computer's files, or at /store on `disk` if it is not null.
    Sessioned(const char* name, PrMailSignIn signIn, uint16_t smtpPort = 465, bool destroys = false, bool foreign = false,
            SimulatedDisk* PR_NULLABLE disk = nullptr, bool provides = false) {
        bool provider = signIn == PrMailSignIn_Token && !foreign;
        destroysWhenRefused = destroys;
        if (disk != nullptr) {
            REQUIRE(prMailStoreOpen(disk, "/store", nullptr, &store) == PrStatus_Ok);
        } else {
            String directory = format("{}/session-{}", PR_MAIL_TEST_DIR, name);
            prFileDirectoryEachEntry(systemFiles(), directory, removeEntry, &directory);
            REQUIRE(prMailStoreOpen(systemFiles(), directory, nullptr, &store) == PrStatus_Ok);
        }
        account = 1;
        desc = PrMailSessionDesc{
            .net = net,
            .store = store,
            .account = {
                .id = account,
                .address = "user@example.com",
                .username = "user",
                .imap = {.host = provider ? "outlook.office365.com" : "imap.example.com", .port = 993},
                .smtp = {.host = provider ? "smtp.office365.com" : "smtp.example.com", .port = smtpPort},
            },
            .connect = [](void* PR_NULLABLE context, PrMailSessionServer which, PrStringView host, uint16_t port,
                PrTlsPrelude prelude) -> PrNetStream* {
                    Sessioned& s = *static_cast<Sessioned*>(context);
                    bool imap = which == PrMailSessionServer_Imap;
                    s.connects.push(format("{} {}:{}{}", imap ? "imap" : "smtp", host, port,
                        prelude.step != nullptr ? " starttls" : ""));
                    if (prelude.release != nullptr)
                        prelude.release(prelude.context);
                    if (!imap && !s.playsSmtp)
                        return nullptr;
                    PrNetStream*& server = imap ? s.imap : s.smtp;
                    prNetStreamDestroy(server);
                    PrNetStream* client = nullptr;
                    prNetNullCreatePair(s.net, onServer, imap ? &s.imapSent : &s.smtpSent, nullptr, &server, &client);
                    return client;
                },
            .connectContext = this,
            .signIn = signIn,
            .secret = "secret",
            .http = provides ? &http : nullptr,
            .provider = provides ? &oauth : nullptr,
            .event = [](void* PR_NULLABLE context, const PrMailEvent* event) {
                Sessioned& s = *static_cast<Sessioned*>(context);
                if (event->kind == PrMailEventKind_Finished && event->status != PrStatus_Ok)
                    s.failures.push(format("{}: {}", uint32_t(event->work), event->text));
                if (event->kind == PrMailEventKind_Sent) {
                    const char* const labels[] = {"", "held ", "deferred "};
                    PrStringView id = event->messageId.isEmpty() ? PrStringView("-") : event->messageId;
                    s.sent.push(format("{} {}{}", id, labels[event->outcome], event->text));
                    s.sendTries.push(event->tries);
                    return;
                }
                if (event->kind != PrMailEventKind_State)
                    return;
                if (s.destroysWhenRefused && event->state == PrMailState_Refused) {
                    prMailSessionDestroy(s.session);
                    s.session = nullptr;
                    return;
                }
                s.states.push(event->state);
                s.reasons.push(String(event->text));
            },
            .eventContext = this,
        };
        http.net = net;
        http.destroyFn = [](PrHttp*) {};
        http.exchangeCreateFn = [](PrHttp* base, const PrHttpRequestDesc* request, PrHttpExchange** out) -> PrStatus {
            Sessioned* s = reinterpret_cast<Sessioned*>(reinterpret_cast<char*>(base) - offsetof(Sessioned, http));
            TokenRequest* token = allocZeroed<TokenRequest>();
            *token = TokenRequest{
                .base = {
                    .destroyFn = [](PrHttpExchange* e) { reinterpret_cast<TokenRequest*>(e)->destroyed = true; },
                    .statusFn = [](const PrHttpExchange*) -> uint16_t { return 200; },
                    .headerCountFn = [](const PrHttpExchange*) -> uint32_t { return 0; },
                    .headerFn = [](const PrHttpExchange*, uint32_t) { return PrHttpHeader{}; },
                    .readFn = [](PrHttpExchange* e, uint8_t* output, size_t capacity) -> size_t {
                        TokenRequest* t = reinterpret_cast<TokenRequest*>(e);
                        PrStringView rest = prStringFrom(t->body.view(), t->read);
                        size_t count = rest.size < capacity ? rest.size : capacity;
                        prMemCopy(output, rest.data, count);
                        t->read += count;
                        return count;
                    },
                    .errorFn = [](const PrHttpExchange*) -> PrNetError { return PrNetError_None; },
                    .protocolFn = [](const PrHttpExchange*) -> PrStringView { return "HTTP/1.1"; },
                },
                .event = request->event,
                .context = request->context,
            };
            s->requests.push(token);
            *out = &token->base;
            return PrStatus_Ok;
        };
        session = prMailSessionCreate(&desc);
        REQUIRE(session != nullptr);
        prNetNullRun(net);
    }

    ~Sessioned() {
        prMailSessionDestroy(session);
        prNetStreamDestroy(imap);
        prNetStreamDestroy(smtp);
        prNetNullRun(net);
        prNetDestroy(net);
        prMailStoreClose(store);
        for (TokenRequest* request : requests)
            prMemoryFree(request);
    }

    // Answers the provider's next request with an access token that lasts `seconds`, as the provider does.
    void answerToken(PrStringView access, uint32_t seconds) {
        REQUIRE(tokensAnswered < requests.count());
        TokenRequest* request = requests[tokensAnswered++];
        REQUIRE(!request->destroyed);
        request->body = format("{{\"access_token\":\"{}\",\"expires_in\":{}}}", access, seconds);
        request->event(request->context, &request->base, PrHttpEvent_Response);
        if (!request->destroyed)
            request->event(request->context, &request->base, PrHttpEvent_End);
        prNetNullRun(net);
    }

    uint32_t smtpConnects() const {
        uint32_t count = 0;
        for (const String& connect : connects)
            count += prStringStartsWith(connect.view(), "smtp") ? 1 : 0;
        return count;
    }

    // Destroys the session, as the application does when it quits, and creates it again on the same store.
    void restart() {
        prMailSessionDestroy(session);
        prNetStreamDestroy(imap);
        imap = nullptr;
        prNetNullRun(net);
        session = prMailSessionCreate(&desc);
        REQUIRE(session != nullptr);
        prNetNullRun(net);
    }

    Sessioned(const Sessioned&) = delete;
    Sessioned& operator=(const Sessioned&) = delete;

    // Appends what the session sends on a connection to the string at `context`.
    static void onServer(void* PR_NULLABLE context, PrNetStream* stream, PrNetStreamEvent event) {
        if (event != PrNetStreamEvent_Readable)
            return;
        uint8_t buffer[512];
        for (size_t size; (size = prNetStreamRead(stream, buffer, sizeof(buffer))) != 0;)
            static_cast<String*>(context)->append(PrStringView(reinterpret_cast<const char*>(buffer), size));
    }

    // Writes `text` to the session from the server end `server`, and runs the loop.
    void serve(PrNetStream* server, PrStringView text) {
        prNetStreamWrite(server, prStringBytes(text));
        prNetNullRun(net);
    }

    // Plays the SMTP server that takes one message.
    void takeMessage() {
        const PrStringView replies[] = {
            "220 ready\r\n", "250-smtp.example.com\r\n250 AUTH PLAIN\r\n", "235 ok\r\n",
            "250 ok\r\n", "250 ok\r\n", "354 go\r\n", "250 queued\r\n", "221 bye\r\n",
        };
        for (PrStringView reply : replies)
            serve(smtp, reply);
    }

    // Returns how many times the engine opened the sent folder.
    uint32_t syncsOfSent() const {
        uint32_t count = 0;
        for (PrStringView rest = imapSent.view(); !rest.isEmpty();) {
            size_t end = prStringFind(rest, "\r\n");
            PrStringView line = prStringHead(rest, end);
            rest = prStringFrom(rest, end == rest.size ? end : end + 2);
            bool opens = prStringContains(line, " SELECT ") || prStringContains(line, " EXAMINE ");
            count += opens && prStringContains(line, "Sent") ? 1 : 0;
        }
        return count;
    }

    // Returns how many copies the session sent to the sent folder.
    uint32_t appendsToSent() const {
        uint32_t count = 0;
        for (PrStringView rest = imapSent.view(); prStringContains(rest, "APPEND \"Sent\" (\\Seen) {");) {
            rest = prStringFrom(rest, prStringFind(rest, "APPEND \"Sent\"") + 1);
            ++count;
        }
        return count;
    }

    // Plays the IMAP server answering what the engine sent since the test last answered, as the copy of a sent message
    // goes: its folder opens, the search for earlier copies finds none, and its APPEND succeeds.
    void takeCopy() {
        answerAll(imapAnswered);
        imapAnswered = imapSent.count();
    }

    // Plays the IMAP server signing the engine in with `capabilities` and listing INBOX and a sent folder.
    void listFolders(PrStringView capabilities) {
        serve(imap, "* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
        serve(imap, format("A1 OK [CAPABILITY {}] signed in\r\n", capabilities));
        size_t listed = imapSent.count();
        serve(imap, "A2 OK\r\n* LIST () \"/\" INBOX\r\n* LIST (\\Sent) \"/\" Sent\r\nA3 OK listed\r\n");
        imapAnswered = listed;
    }

    // Plays an IMAP server that answers every command the session sends, from `from` in imapSent, with OK, and a LIST
    // with INBOX, until the session sends nothing more.
    void answerAll(size_t from) {
        for (size_t answered = from; answered < imapSent.count();) {
            PrStringView rest = prStringFrom(imapSent.view(), answered);
            answered = imapSent.count();
            String answers;
            while (!rest.isEmpty()) {
                size_t end = prStringFind(rest, "\r\n");
                PrStringView line = prStringHead(rest, end);
                rest = prStringFrom(rest, end + 2);
                PrStringView tag = prStringHead(line, prStringFindByte(line, ' '));
                if (prStringContains(line, " LIST "))
                    answers.append("* LIST () \"/\" INBOX\r\n");
                if (prStringContains(line, " IDLE"))
                    answers.append("+ idling\r\n");
                else if (line != "DONE")
                    answers.append(format("{} OK\r\n", tag));
            }
            serve(imap, answers);
        }
    }

    // Ends the server's side of the IMAP connection, as a server that went away does.
    void drop() {
        prNetStreamDestroy(imap);
        imap = nullptr;
        prNetNullRun(net);
    }

    uint32_t imapConnects() const {
        uint32_t count = 0;
        for (const String& connect : connects)
            count += prStringStartsWith(connect.view(), "imap") ? 1 : 0;
        return count;
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("mail session");

TEST_CASE("a session with a password connects at once, and reconnects after delays that double") {
    Sessioned s("password", PrMailSignIn_Password);
    REQUIRE(s.imapConnects() == 1);
    CHECK(s.connects[0] == "imap imap.example.com:993");
    // The server goes away, and the engine is offline. It reconnects after the first delay.
    s.drop();
    REQUIRE(!s.states.isEmpty());
    CHECK(s.states.last() == PrMailState_Offline);
    prNetNullAdvance(s.net, kPrMailSessionRetryFirstMilliseconds - 1000);
    CHECK(s.imapConnects() == 1);
    prNetNullAdvance(s.net, 1000);
    CHECK(s.imapConnects() == 2);
    // Each later delay is twice the one before.
    s.drop();
    prNetNullAdvance(s.net, kPrMailSessionRetryFirstMilliseconds * 2 - 1000);
    CHECK(s.imapConnects() == 2);
    prNetNullAdvance(s.net, 1000);
    CHECK(s.imapConnects() == 3);
}

TEST_CASE("a session's delays double up to the last, and stay there for as long as the failures last") {
    Sessioned s("backoff-cap", PrMailSignIn_Password);
    // Each connection is lost as it starts. The waits before each next one, in milliseconds, are measured to the
    // second.
    Array<uint32_t> waits;
    for (uint32_t attempt = 0; attempt < 10; ++attempt) {
        s.drop();
        uint32_t connects = s.imapConnects();
        uint32_t waited = 0;
        while (s.imapConnects() == connects && waited <= kPrMailSessionRetryLastMilliseconds) {
            prNetNullAdvance(s.net, 1000);
            waited += 1000;
        }
        waits.push(waited);
    }
    uint32_t expected[] = {5000, 10000, 20000, 40000, 80000, 160000, 300000, 300000, 300000, 300000};
    REQUIRE(waits.count() == 10);
    for (uint32_t i = 0; i < 10; ++i)
        CHECK(waits[i] == expected[i]);
}

TEST_CASE("a session keeps backing off from an engine that signs in and loses the connection, until one settles") {
    Sessioned s("backoff", PrMailSignIn_Password);
    s.drop();
    prNetNullAdvance(s.net, kPrMailSessionRetryFirstMilliseconds);
    REQUIRE(s.imapConnects() == 2);
    // The engine signs in, and the server drops it before any work is done, as a server that turns it away after
    // signing in does, and as a store that fails makes the engine do. Each time it goes offline the session's delay
    // doubles, signing in or not: from 5 seconds to 10, and then 20.
    s.serve(s.imap, "* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    s.serve(s.imap, "A1 OK [CAPABILITY IMAP4rev2] signed in\r\n");
    REQUIRE(s.states.last() == PrMailState_Ready);
    s.drop();
    REQUIRE(s.states.last() == PrMailState_Offline);
    prNetNullAdvance(s.net, kPrMailSessionRetryFirstMilliseconds * 2 - 1000);
    CHECK(s.imapConnects() == 2);
    prNetNullAdvance(s.net, 1000);
    REQUIRE(s.imapConnects() == 3);
    s.drop();
    REQUIRE(s.states.last() == PrMailState_Offline);
    prNetNullAdvance(s.net, kPrMailSessionRetryFirstMilliseconds * 4 - 1000);
    CHECK(s.imapConnects() == 3);
    prNetNullAdvance(s.net, 1000);
    REQUIRE(s.imapConnects() == 4);
    // Once a connection does all its work, the delay starts again from the first.
    size_t before = s.imapSent.count();
    s.serve(s.imap, "* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
    s.serve(s.imap, "A1 OK [CAPABILITY IMAP4rev2] signed in\r\n");
    prMailSessionListFolders(s.session, PrMailPriority_Interactive);
    prNetNullRun(s.net);
    s.answerAll(before);
    s.drop();
    prNetNullAdvance(s.net, kPrMailSessionRetryFirstMilliseconds - 1000);
    CHECK(s.imapConnects() == 4);
    prNetNullAdvance(s.net, 1000);
    CHECK(s.imapConnects() == 5);
}

TEST_CASE("a second session of an account says that the account is in use, and takes it at a check once the first is gone") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    Sessioned first("held", PrMailSignIn_Password, 465, false, false, &disk);
    REQUIRE(first.imapConnects() == 1);
    // A second session of the same account, as another process's would be, on the store on the same disk.
    Sessioned second("held", PrMailSignIn_Password, 465, false, false, &disk);
    second.playsSmtp = true;
    REQUIRE(!second.states.isEmpty());
    CHECK(second.states.last() == PrMailState_Held);
    CHECK(second.reasons.last() == "the account is in use elsewhere");
    CHECK(second.connects.isEmpty());
    // It sends nothing either, though the store holds a message to send.
    putMessage(second.store, second.account);
    prNetNullRun(second.net);
    CHECK(second.connects.isEmpty());
    // A check tries again, while the first still has the account, which says nothing more.
    uint32_t states = second.states.count();
    prNetNullAdvance(second.net, kPrMailSessionCheckMilliseconds);
    CHECK(second.connects.isEmpty());
    CHECK(second.states.count() == states);
    // Once the first is gone, the next check takes the account, connects, and sends.
    prMailSessionDestroy(first.session);
    first.session = nullptr;
    prNetNullAdvance(second.net, kPrMailSessionCheckMilliseconds);
    CHECK(second.imapConnects() == 1);
    CHECK(second.smtpConnects() == 1);
}

TEST_CASE("a session whose store cannot take the account says so, and tries again on its delay") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    // A directory where the account's lock goes keeps any session from making the lock's file.
    disk.directories.push(String("/store/sessions/1"));
    Sessioned s("lock-fails", PrMailSignIn_Password, 465, false, false, &disk);
    REQUIRE(!s.states.isEmpty());
    CHECK(s.states.last() == PrMailState_Offline);
    CHECK(s.reasons.last() == "the store could not take the account");
    CHECK(prMailStoreStatus(s.store) == PrStatus_Io);
    CHECK(s.connects.isEmpty());
    // Once the disk takes the lock, the session connects after its delay.
    disk.directories.clear();
    prNetNullAdvance(s.net, kPrMailSessionRetryFirstMilliseconds - 1000);
    CHECK(s.connects.isEmpty());
    prNetNullAdvance(s.net, 1000);
    CHECK(s.imapConnects() == 1);
}

TEST_CASE("a session that renews its token while its engine waits out its delay leaves the delay as it was") {
    Sessioned s("token-backoff", PrMailSignIn_Token, 465, false, false, nullptr, true);
    // A token whose renewal comes in a minute.
    REQUIRE(s.requests.count() == 1);
    s.answerToken("access-1", kPrMailSessionRefreshEarlyMilliseconds / 1000 + 60);
    REQUIRE(s.imapConnects() == 1);
    // The server drops each connection: the delays are 5, 10, 20 and then 40 seconds, the last from 35 to 75.
    s.drop();
    uint32_t delay = kPrMailSessionRetryFirstMilliseconds;
    for (uint32_t i = 0; i < 3; ++i) {
        prNetNullAdvance(s.net, delay);
        s.drop();
        delay *= 2;
    }
    REQUIRE(s.imapConnects() == 4);
    // The token is renewed at 60, which says nothing of the server: the engine waits until 75.
    prNetNullAdvance(s.net, 25000);
    REQUIRE(s.requests.count() == 2);
    s.answerToken("access-2", 3600);
    CHECK(s.imapConnects() == 4);
    prNetNullAdvance(s.net, 14000);
    CHECK(s.imapConnects() == 4);
    prNetNullAdvance(s.net, 1000);
    CHECK(s.imapConnects() == 5);
}

TEST_CASE("a session sends over STARTTLS on the submission port, and leaves what it cannot send waiting") {
    Sessioned s("starttls", PrMailSignIn_Password, 587);
    putMessage(s.store, s.account);
    prNetNullRun(s.net);
    CHECK(s.connects.contains(String("smtp smtp.example.com:587 starttls")));
    REQUIRE(s.sent.count() == 1);
    CHECK(s.sent[0] == "m@example.com deferred cannot connect to the server");
    CHECK(handoffsOf(s.store, s.account) == "submit");
}

TEST_CASE("a session sends again after delays that double up to the last, never gives up, counts its tries, and counts "
        "afresh once resumed or once the server decides a message") {
    Sessioned s("send-backoff", PrMailSignIn_Password);
    // The SMTP server cannot be reached: each try fails at once.
    putMessage(s.store, s.account);
    prNetNullRun(s.net);
    REQUIRE(s.smtpConnects() == 1);
    Array<uint32_t> waits;
    for (uint32_t attempt = 0; attempt < 7; ++attempt) {
        uint32_t connects = s.smtpConnects();
        uint32_t waited = 0;
        while (s.smtpConnects() == connects && waited <= kPrMailSendRetryLastMilliseconds) {
            prNetNullAdvance(s.net, 1000);
            waited += 1000;
        }
        waits.push(waited);
    }
    uint32_t expected[] = {60000, 120000, 240000, 480000, 960000, 960000, 960000};
    for (uint32_t i = 0; i < 7; ++i)
        CHECK(waits[i] == expected[i]);
    REQUIRE(s.sendTries.count() == 8);
    CHECK(s.sendTries.last() == 8);
    CHECK(s.sent.last() == "m@example.com deferred cannot connect to the server");
    // Resumed, as once the user asks to send now, it tries at once, and counts from the first.
    prMailSessionResume(s.session);
    prNetNullRun(s.net);
    CHECK(s.smtpConnects() == 9);
    CHECK(s.sendTries.last() == 1);
    // Once the server takes the message, a later failure counts from the first, and waits the first delay.
    s.playsSmtp = true;
    prNetNullAdvance(s.net, kPrMailSendRetryFirstMilliseconds);
    s.takeMessage();
    CHECK(s.sent.last() == "m@example.com ");
    s.playsSmtp = false;
    putMessage(s.store, s.account);
    prNetNullRun(s.net);
    CHECK(s.sendTries.last() == 1);
    uint32_t connects = s.smtpConnects();
    prNetNullAdvance(s.net, kPrMailSendRetryFirstMilliseconds - 1000);
    CHECK(s.smtpConnects() == connects);
    prNetNullAdvance(s.net, 1000);
    CHECK(s.smtpConnects() == connects + 1);
}

TEST_CASE("a session copies a sent message to the Sent folder once it knows the folder, and holds the copy if there is none") {
    {
        Sessioned s("sent-copy", PrMailSignIn_Password);
        s.playsSmtp = true;
        // The message is sent before the engine has signed in, so its copy waits for the listing to name Sent.
        putMessage(s.store, s.account);
        prNetNullRun(s.net);
        s.takeMessage();
        REQUIRE(s.sent.count() == 1);
        CHECK(s.sent[0] == "m@example.com ");
        // The store keeps the copy until the Sent folder holds it.
        CHECK(handoffsOf(s.store, s.account) == "sent");
        s.listFolders("IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
        s.takeCopy();
        CHECK(s.appendsToSent() == 1);
        CHECK(handoffsOf(s.store, s.account).isEmpty());
        // What went to the SMTP server has no Bcc field.
        CHECK(!prStringContains(s.smtpSent.view(), "Bcc:"));
    }
    {
        // Gmail's IMAP server keeps no copy of what another SMTP server sends: only a provider whose SMTP server the
        // account sends through does (PrMailProvider::keepsSent).
        Sessioned s("sent-relayed", PrMailSignIn_Password);
        s.playsSmtp = true;
        putMessage(s.store, s.account);
        prNetNullRun(s.net);
        s.takeMessage();
        s.listFolders("IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS X-GM-EXT-1");
        s.takeCopy();
        CHECK(s.appendsToSent() == 1);
    }
    {
        // An account whose listing shows no Sent folder has nowhere to put the copy, which the store holds, and the
        // owner hears why.
        Sessioned s("sent-nowhere", PrMailSignIn_Password);
        s.playsSmtp = true;
        putMessage(s.store, s.account);
        prNetNullRun(s.net);
        s.takeMessage();
        REQUIRE(s.sent.count() == 1);
        s.serve(s.imap, "* OK [CAPABILITY IMAP4rev2 SASL-IR AUTH=PLAIN] ready\r\n");
        s.serve(s.imap, "A1 OK [CAPABILITY IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS] signed in\r\n");
        s.serve(s.imap, "A2 OK\r\n* LIST () \"/\" INBOX\r\nA3 OK listed\r\n");
        CHECK(s.appendsToSent() == 0);
        CHECK(s.failures.contains(format("{}: the account has no Sent folder", uint32_t(PrMailWork_Append))));
        CHECK(handoffsOf(s.store, s.account) == "sent held");
    }
}

TEST_CASE("a sent message whose copy the process ended before stays in the store, and the next session copies it") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    {
        Sessioned s("sent-restart", PrMailSignIn_Password, 465, false, false, &disk);
        s.playsSmtp = true;
        putMessage(s.store, s.account);
        prNetNullRun(s.net);
        s.takeMessage();
        REQUIRE(s.sent.count() == 1);
        // The process ends before the engine signs in to copy it.
    }
    Sessioned s("sent-restart", PrMailSignIn_Password, 465, false, false, &disk);
    CHECK(handoffsOf(s.store, s.account) == "sent");
    // The next session copies it, once, and the sender does not send it again.
    s.listFolders("IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
    s.takeCopy();
    CHECK(s.appendsToSent() == 1);
    CHECK(handoffsOf(s.store, s.account).isEmpty());
    CHECK(s.sent.isEmpty());
}

TEST_CASE("a session copies a message that waited once it is sent, and none of one discarded") {
    {
        // Refused for now, it goes again, and its copy is kept once.
        Sessioned s("sent-deferred", PrMailSignIn_Password);
        s.playsSmtp = true;
        putMessage(s.store, s.account);
        prNetNullRun(s.net);
        s.serve(s.smtp, "421 4.3.2 busy\r\n");
        REQUIRE(s.sent.count() == 1);
        CHECK(s.sent[0] == "m@example.com deferred the server refused the connection: 4.3.2 busy");
        prNetNullAdvance(s.net, kPrMailSendRetryFirstMilliseconds);
        s.takeMessage();
        REQUIRE(s.sent.count() == 2);
        CHECK(s.sent[1] == "m@example.com ");
        // The IMAP connection, which the test never greeted, timed out meanwhile: the session connects again after its
        // first delay.
        prNetNullAdvance(s.net, kPrMailSessionRetryFirstMilliseconds);
        s.listFolders("IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
        s.takeCopy();
        CHECK(s.appendsToSent() == 1);
    }
    {
        // Discarded while it waits, it is not sent, and leaves no copy.
        Sessioned s("sent-discarded", PrMailSignIn_Password);
        s.playsSmtp = true;
        putMessage(s.store, s.account);
        prNetNullRun(s.net);
        s.serve(s.smtp, "421 4.3.2 busy\r\n");
        REQUIRE(prMailStoreDiscard(s.store, "m@example.com"));
        prNetNullAdvance(s.net, kPrMailSendRetryLastMilliseconds);
        CHECK(s.smtpConnects() == 1);
        CHECK(s.sent.count() == 1);
        s.listFolders("IMAP4rev1 IMAP4rev2 LIST-STATUS SPECIAL-USE MOVE UIDPLUS");
        s.takeCopy();
        CHECK(s.appendsToSent() == 0);
    }
}

TEST_CASE("a session says when a message was sent but the store could not record so, and sends nothing more, nor it "
        "again, until the store records it") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    Sessioned s("sent-unrecorded", PrMailSignIn_Password, 465, false, false, &disk);
    s.playsSmtp = true;
    putMessage(s.store, s.account);
    prNetNullRun(s.net);
    const PrStringView replies[] = {
        "220 ready\r\n", "250-smtp.example.com\r\n250 AUTH PLAIN\r\n", "235 ok\r\n", "250 ok\r\n", "250 ok\r\n",
        "354 go\r\n",
    };
    for (PrStringView reply : replies)
        s.serve(s.smtp, reply);
    // The disk fails as the store records it: the message went, and the owner learns that the store does not say so.
    disk.failAfter = 1;
    s.serve(s.smtp, "250 queued\r\n");
    REQUIRE(s.sent.count() == 1);
    CHECK(s.sent[0] == "m@example.com the message was sent, but the store could not record so yet");
    // The sender records it before it sends anything more, which fails while the disk does: nothing goes, and the owner
    // learns that it waits.
    s.serve(s.smtp, "221 bye\r\n");
    REQUIRE(s.sent.count() == 2);
    CHECK(s.sent[1] == "- deferred the store could not record that a message was sent");
    disk.failed = false;
    disk.failAfter = 0;
    // Once the store can, the sender records it: it is not sent again, and its copy waits for Sent.
    prNetNullAdvance(s.net, kPrMailSendRetryFirstMilliseconds);
    CHECK(handoffsOf(s.store, s.account) == "sent");
    CHECK(s.sent.count() == 2);
    CHECK(s.smtpConnects() == 1);
}

TEST_CASE("a session sends, at its check, a message that another process put in the store") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    Sessioned s("sent-elsewhere", PrMailSignIn_Password, 465, false, false, &disk);
    s.playsSmtp = true;
    prNetNullRun(s.net);
    CHECK(s.smtpConnects() == 0);
    PrMailStore* other = nullptr;
    REQUIRE(prMailStoreOpen(&disk, "/store", nullptr, &other) == PrStatus_Ok);
    putMessage(other, s.account);
    prMailStoreClose(other);
    prNetNullRun(s.net);
    CHECK(s.smtpConnects() == 0);
    prNetNullAdvance(s.net, kPrMailSessionCheckMilliseconds);
    CHECK(s.smtpConnects() == 1);
}

TEST_CASE("a session sends again a message whose connection closed before the server confirmed it") {
    Sessioned s("sent-unconfirmed", PrMailSignIn_Password);
    s.playsSmtp = true;
    putMessage(s.store, s.account);
    prNetNullRun(s.net);
    const PrStringView replies[] = {
        "220 ready\r\n", "250-smtp.example.com\r\n250 AUTH PLAIN\r\n", "235 ok\r\n", "250 ok\r\n", "250 ok\r\n",
        "354 go\r\n",
    };
    for (PrStringView reply : replies)
        s.serve(s.smtp, reply);
    // The connection closes before the server confirms the message, which it may have taken.
    prNetStreamDestroy(s.smtp);
    s.smtp = nullptr;
    prNetNullRun(s.net);
    REQUIRE(s.sent.count() == 1);
    CHECK(s.sent[0] == "m@example.com deferred the connection closed before the server confirmed the message");
    CHECK(handoffsOf(s.store, s.account) == "submit");
    // It goes again after the delay, which may make a duplicate, and loses nothing.
    prNetNullAdvance(s.net, kPrMailSendRetryFirstMilliseconds);
    CHECK(s.smtpConnects() == 2);
    s.takeMessage();
    CHECK(s.sent.last() == "m@example.com ");
    CHECK(handoffsOf(s.store, s.account) == "sent");
}

TEST_CASE("a session that signs in with a token, with no HTTP source to renew it with, reports the account refused") {
    Sessioned s("token", PrMailSignIn_Token);
    CHECK(s.imapConnects() == 0);
    REQUIRE(s.states.count() == 1);
    CHECK(s.states[0] == PrMailState_Refused);
    CHECK(s.reasons[0] == "the session has no HTTP source to renew the account's sign-in with");
    // A message waits in the store for a session that signs in.
    putMessage(s.store, s.account);
    prNetNullRun(s.net);
    CHECK(s.sent.isEmpty());
    CHECK(s.connects.isEmpty());
}

TEST_CASE("a session resumed with an expired token renews it before its engine or sender tries again") {
    Sessioned s("token-resume", PrMailSignIn_Token, 465, false, false, nullptr, true);
    // The first token, which lasts less than the renewal waits, so that it expires.
    REQUIRE(s.requests.count() == 1);
    s.answerToken("access-1", 10);
    CHECK(s.imapConnects() == 1);
    prNetNullAdvance(s.net, 11000);
    // A message to send, which cannot go now.
    putMessage(s.store, s.account);
    prNetNullRun(s.net);
    uint32_t smtp = s.smtpConnects();
    uint32_t imap = s.imapConnects();
    CHECK(smtp == 1);
    // Resumed, as once the computer wakes, the session renews the token first: neither the engine nor the sender tries
    // the expired one.
    prMailSessionResume(s.session);
    prNetNullRun(s.net);
    REQUIRE(s.requests.count() == 2);
    CHECK(s.smtpConnects() == smtp);
    CHECK(s.imapConnects() == imap);
    // With the new token, both try at once.
    s.answerToken("access-2", 3600);
    CHECK(s.smtpConnects() == smtp + 1);
    CHECK(s.imapConnects() == imap + 1);
}

TEST_CASE("a session sends no token to servers other than those of the provider that issues it") {
    Sessioned s("token-foreign", PrMailSignIn_Token, 465, false, true);
    CHECK(s.imapConnects() == 0);
    REQUIRE(s.states.count() == 1);
    CHECK(s.states[0] == PrMailState_Refused);
    CHECK(s.reasons[0] == "the account's servers are not those of the provider whose sign-in it uses");
}

TEST_CASE("a session's owner may destroy it when it reports the account refused") {
    Sessioned s("token-destroyed", PrMailSignIn_Token, 465, true);
    CHECK(s.session == nullptr);
    CHECK(s.states.isEmpty());
}

TEST_SUITE_END();
