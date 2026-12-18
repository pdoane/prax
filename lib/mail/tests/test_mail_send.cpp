// Tests mail senders against an SMTP server that the test scripts over the null network's stream pairs, with their
// stores on a simulated disk.

#include "pr/array.h"
#include "pr/mail_store.h"
#include "pr/net_null.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "mail/src/mail_record.h"
#include "mail/src/mail_send.h"
#include "mail/src/mail_store.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/simulated_disk.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace harness;
using namespace pr;

constexpr PrMailAccountId kAccount = 1;

// Returns the part of a Message-ID before its '@', which the tests' messages share with their subjects, or "-" for
// none.
PrStringView nameOf(PrStringView messageId) {
    return messageId.isEmpty() ? PrStringView("-") : prStringHead(messageId, prStringFindByte(messageId, '@'));
}

// Returns a report as the tests read it: the message's name, then "sent", or what became of it and why.
String outcomeText(const MailSendReport& report) {
    PrStringView name = nameOf(report.messageId);
    switch (report.outcome) {
        case PrMailSendOutcome_Sent:
            return report.reason.isEmpty() ? format("{} sent", name) : format("{} sent {}", name, report.reason);
        case PrMailSendOutcome_Held:
            return format("{} held {}", name, report.reason);
        default:
            return format("{} deferred {}", name, report.reason);
    }
}

// Returns the account's handoffs in `store`, one line each: the message's name, its kind (submit, draft or sent),
// "held" and the reason if it is held.
String handoffsOf(PrMailStore* store) {
    static const char* const kKinds[] = {"submit", "draft", "sent"};
    PrMailView* view = prMailStoreView(store);
    Array<PrMailHandoff> handoffs(prMailViewHandoffs(view, kAccount, nullptr, 0));
    prMailViewHandoffs(view, kAccount, handoffs.data(), handoffs.count());
    String lines;
    for (const PrMailHandoff& handoff : handoffs) {
        lines.append(format("{} {}", nameOf(handoff.messageId), kKinds[handoff.kind]));
        if (handoff.held)
            lines.append(format(" held {}", handoff.reason));
        lines.append("\n");
    }
    prMailViewRelease(view);
    return lines;
}

// Returns the bytes of the account's handoff of the message named `name`, or empty if the store holds none.
String handoffBytes(PrMailStore* store, PrStringView name) {
    PrMailView* view = prMailStoreView(store);
    Array<PrMailHandoff> handoffs(prMailViewHandoffs(view, kAccount, nullptr, 0));
    prMailViewHandoffs(view, kAccount, handoffs.data(), handoffs.count());
    String bytes;
    for (const PrMailHandoff& handoff : handoffs) {
        if (nameOf(handoff.messageId) == name)
            bytes = String(prStringFromBytes(handoff.bytes));
    }
    prMailViewRelease(view);
    return bytes;
}

// Writes a Submit handoff of a message to `recipient` with `subject`, which its Message-ID shares, and a Bcc field.
void putSend(PrMailStore* store, PrStringView subject, PrStringView recipient = "ann@example.com") {
    String bytes =
        format("Message-ID: <{}@example.com>\r\nBcc: hidden@example.com\r\nSubject: {}\r\n\r\nhi\r\n", subject, subject);
    PrStringView recipients[] = {recipient, "hidden@example.com"};
    PrMailHandoffDesc desc{
        .account = kAccount,
        .kind = PrMailHandoffKind_Submit,
        .bytes = prStringBytes(bytes.view()),
        .from = "user@example.com",
        .recipients = recipients,
        .recipientCount = 2,
    };
    REQUIRE(prMailStoreHandoff(store, &desc));
}

// A sender whose server the test scripts, and its store. The sender's connection is the other end of `server`, and what
// the sender writes collects in `sentBytes`. If `answers` is set, the server answers the STARTTLS prelude, which the
// test runs in place of a TLS session.
struct Fixture {
    SimulatedDisk disk;
    PrMailStore* store = nullptr;
    PrNet* net = prNetNullCreate(manualClock());
    PrNetStream* PR_NULLABLE server = nullptr;
    String sentBytes;
    Array<String> outcomes;
    Span<PrStringView> answers;
    uint32_t refusals = 0;                  // the next connections that fail
    uint32_t connections = 0;
    bool startTls = false;
    bool copySent = false;
    MailSender* PR_NULLABLE sender = nullptr;

    explicit Fixture(bool tls = false, bool copy = false) : startTls(tls), copySent(copy) {
        simulatedDiskInit(&disk, 1);
        REQUIRE(prMailStoreOpen(&disk, "/store", nullptr, &store) == PrStatus_Ok);
        sender = makeSender();
    }

    ~Fixture() {
        mailSenderDestroy(sender);
        prNetStreamDestroy(server);
        prNetNullRun(net);
        prNetDestroy(net);
        prMailStoreClose(store);
    }

    MailSender* makeSender() {
        MailSenderDesc desc{
            .net = net,
            .store = store,
            .account = kAccount,
            .connect = [](void* PR_NULLABLE context, PrTlsPrelude prelude) -> PrNetStream* PR_NULLABLE {
                return static_cast<Fixture*>(context)->connect(prelude);
            },
            .connectContext = this,
            .startTls = startTls,
            .domain = "example.com",
            .username = "user",
            .signIn = PrMailSignIn_Password,
            .secret = [](void* PR_NULLABLE, PrTextBuffer* out) { prTextBufferAppend(out, "secret"); },
            .sent = [](void* PR_NULLABLE context, const MailSendReport* report) {
                Fixture* f = static_cast<Fixture*>(context);
                f->outcomes.push(outcomeText(*report));
            },
            .sentContext = this,
            .copySent = copySent,
        };
        return mailSenderCreate(desc);
    }

    // Resumes the sender, as its owner does once the delay after a failure passes, and runs the network.
    void resume() {
        mailSenderResume(sender);
        prNetNullRun(net);
    }

    // Ends the sender, as its process ends, and starts another of the same account.
    void restart() {
        mailSenderDestroy(sender);
        prNetStreamDestroy(server);
        server = nullptr;
        prNetNullRun(net);
        sender = makeSender();
        prNetNullRun(net);
    }

    PrNetStream* PR_NULLABLE connect(PrTlsPrelude prelude) {
        ++connections;
        if (refusals != 0) {
            --refusals;
            if (prelude.release != nullptr)
                prelude.release(prelude.context);
            return nullptr;
        }
        PrTlsPreludeStep next = PrTlsPreludeStep_Secure;
        if (answers.count() == 0) {
            CHECK(prelude.step == nullptr);
        } else {
            REQUIRE(prelude.step != nullptr);
            PrTextBuffer send = {};
            next = prelude.step(prelude.context, PrByteView{}, &send);
            for (PrStringView answer : answers) {
                if (next != PrTlsPreludeStep_More)
                    break;
                next = prelude.step(prelude.context, prStringBytes(answer), &send);
            }
            prTextBufferReset(&send);
            prelude.release(prelude.context);
        }
        prNetStreamDestroy(server);
        PrNetStream* client = nullptr;
        prNetNullCreatePair(net, [](void* PR_NULLABLE context, PrNetStream* stream, PrNetStreamEvent event) {
            if (event != PrNetStreamEvent_Readable)
                return;
            uint8_t buffer[512];
            for (size_t size; (size = prNetStreamRead(stream, buffer, sizeof(buffer))) != 0;)
                static_cast<String*>(context)->append(PrStringView(reinterpret_cast<const char*>(buffer), size));
        }, &sentBytes, nullptr, &server, &client);
        // A refused prelude fails the session, which the client sees as a close.
        if (next != PrTlsPreludeStep_Secure) {
            prNetStreamDestroy(server);
            server = nullptr;
        }
        return client;
    }

    // Writes a submission to the store, and runs the network, which wakes the sender.
    void send(PrStringView subject, PrStringView recipient = "ann@example.com") {
        putSend(store, subject, recipient);
        prNetNullRun(net);
    }

    void serve(PrStringView text) {
        prNetStreamWrite(server, prStringBytes(text));
        prNetNullRun(net);
    }

    // Closes the server's end of the connection.
    void cut() {
        prNetStreamDestroy(server);
        server = nullptr;
        prNetNullRun(net);
    }

    String take() {
        prNetNullRun(net);
        String text = sentBytes;
        sentBytes.clear();
        return text;
    }

    // Plays the server through signing in, up to the sender's MAIL FROM.
    void signIn() {
        serve("220 ready\r\n");
        CHECK(take() == "EHLO example.com\r\n");
        serve("250-mail.example.com\r\n250 AUTH PLAIN\r\n");
        CHECK(take() == "AUTH PLAIN AHVzZXIAc2VjcmV0\r\n");
        serve("235 ok\r\n");
        CHECK(take() == "MAIL FROM:<user@example.com>\r\n");
    }

    // Plays the server up to the message's text, from the sender's MAIL FROM, and returns the text as it arrived.
    String takeText() {
        serve("250 ok\r\n");
        CHECK(take() == "RCPT TO:<ann@example.com>\r\n");
        serve("250 ok\r\n");
        CHECK(take() == "RCPT TO:<hidden@example.com>\r\n");
        serve("250 ok\r\n");
        CHECK(take() == "DATA\r\n");
        serve("354 go\r\n");
        return take();
    }

    // Plays the server taking the message, from the sender's MAIL FROM, and returns the message's text as it arrived.
    String takeMessage() {
        String text = takeText();
        serve("250 queued\r\n");
        return text;
    }
};

// The faults that an SMTP server injects at a command.
enum : uint8_t {
    SmtpFault_CutBefore,        // the connection closes as the command arrives, which the server never applies
    SmtpFault_CutAfter,         // the server applies the command, and the connection closes before its reply
    SmtpFault_Transient,        // the server refuses the command for now (4xx)
    SmtpFault_Permanent,        // the server refuses the command for good (5xx)
};
typedef uint8_t SmtpFault;

// A connection to the scripted server: what has arrived of the command, and whether the message's text is arriving.
struct SmtpConnection {
    struct SmtpServer* server;
    PrNetStream* PR_NULLABLE stream;
    String input;
    String text;
    bool inData;
    bool closing;
};

// An SMTP server that answers as a well-behaved one does, but for one fault at the command numbered `faultAt`, counting
// every command that it receives on every connection, the text of a message counted as one; and a sender of the
// account, whose store is at /store on `disk`.
struct SmtpServer {
    SimulatedDisk* disk;
    PrMailStore* store = nullptr;
    PrNet* net = prNetNullCreate(manualClock());
    SmtpConnection connections[16];  // in place, as each one's stream reports to it
    uint32_t connectionCount = 0;
    uint32_t commands = 0;
    uint32_t faultAt = 0;
    SmtpFault fault = SmtpFault_CutBefore;
    bool faulted = false;
    bool faultedText = false;   // the fault was at a message's text
    Array<String>* accepted;    // the subjects of the messages that it took, in order, across restarts
    Array<String> outcomes;
    bool deferred = false;      // the sender's last try failed, and it waits to be resumed
    MailSender* PR_NULLABLE sender = nullptr;

    SmtpServer(SimulatedDisk* on, Array<String>* taken) : disk(on), accepted(taken) {
        REQUIRE(prMailStoreOpen(disk, "/store", nullptr, &store) == PrStatus_Ok);
        MailSenderDesc desc{
            .net = net,
            .store = store,
            .account = kAccount,
            .connect = [](void* PR_NULLABLE context, PrTlsPrelude prelude) -> PrNetStream* PR_NULLABLE {
                if (prelude.release != nullptr)
                    prelude.release(prelude.context);
                return static_cast<SmtpServer*>(context)->connect();
            },
            .connectContext = this,
            .startTls = false,
            .domain = "example.com",
            .username = "user",
            .signIn = PrMailSignIn_Password,
            .secret = [](void* PR_NULLABLE, PrTextBuffer* out) { prTextBufferAppend(out, "secret"); },
            .sent = [](void* PR_NULLABLE context, const MailSendReport* report) {
                SmtpServer* server = static_cast<SmtpServer*>(context);
                server->outcomes.push(outcomeText(*report));
                server->deferred = report->outcome == PrMailSendOutcome_Deferred;
            },
            .sentContext = this,
        };
        sender = mailSenderCreate(desc);
    }

    // Ends the sender and closes the store, as their process ends.
    ~SmtpServer() {
        mailSenderDestroy(sender);
        prNetNullRun(net);
        for (uint32_t i = 0; i < connectionCount; ++i)
            prNetStreamDestroy(connections[i].stream);
        prNetNullRun(net);
        prNetDestroy(net);
        prMailStoreClose(store);
    }

    PrNetStream* connect() {
        REQUIRE(connectionCount < 16);
        SmtpConnection* connection = &connections[connectionCount++];
        *connection = SmtpConnection{this, nullptr, {}, {}, false, false};
        PrNetStream* client = nullptr;
        PrNetStream* stream = nullptr;
        prNetNullCreatePair(net, [](void* PR_NULLABLE context, PrNetStream* s, PrNetStreamEvent event) {
            if (event == PrNetStreamEvent_Readable)
                static_cast<SmtpConnection*>(context)->server->readable(*static_cast<SmtpConnection*>(context), s);
        }, connection, nullptr, &stream, &client);
        connection->stream = stream;
        prNetStreamWrite(stream, prStringBytes("220 ready\r\n"));
        return client;
    }

    void reply(SmtpConnection& connection, PrStringView text) {
        prNetStreamWrite(connection.stream, prStringBytes(text));
    }

    // Takes the next command, or the end of a message's text, and answers it, unless the fault is at it.
    void readable(SmtpConnection& connection, PrNetStream* stream) {
        uint8_t buffer[512];
        for (size_t size; (size = prNetStreamRead(stream, buffer, sizeof(buffer))) != 0;)
            connection.input.append(PrStringView(reinterpret_cast<const char*>(buffer), size));
        while (!connection.closing) {
            PrStringView input = connection.input.view();
            size_t end = connection.inData ? prStringFind(input, "\r\n.\r\n") : prStringFind(input, "\r\n");
            if (end == input.size)
                return;
            size_t taken = end + (connection.inData ? 5 : 2);
            String command(prStringHead(input, connection.inData ? end + 2 : end));
            connection.input = String(prStringFrom(input, taken));
            bool text = connection.inData;
            connection.inData = false;
            ++commands;
            bool faulting = commands == faultAt;
            if (faulting) {
                faulted = true;
                faultedText = text;
                if (fault == SmtpFault_CutBefore) {
                    connection.closing = true;
                    return;
                }
                if (fault == SmtpFault_Transient || fault == SmtpFault_Permanent) {
                    reply(connection, fault == SmtpFault_Transient ? "451 4.3.0 try later\r\n" : "554 5.0.0 refused\r\n");
                    continue;
                }
            }
            String answer;
            if (text) {
                // No recipient sees the Bcc field.
                CHECK(prStringFind(command.view(), "Bcc:") == command.view().size);
                size_t subject = prStringFind(command.view(), "Subject: ");
                size_t line = prStringFind(prStringFrom(command.view(), subject), "\r\n");
                accepted->push(String(prStringHead(prStringFrom(command.view(), subject + 9), line - 9)));
                answer = String("250 queued\r\n");
            } else if (prStringStartsWith(command.view(), "EHLO")) {
                answer = String("250-mail.example.com\r\n250 AUTH PLAIN\r\n");
            } else if (prStringStartsWith(command.view(), "AUTH")) {
                answer = String("235 ok\r\n");
            } else if (prStringStartsWith(command.view(), "DATA")) {
                connection.inData = true;
                answer = String("354 go\r\n");
            } else if (prStringStartsWith(command.view(), "QUIT")) {
                answer = String("221 bye\r\n");
                connection.closing = !faulting;
            } else {
                answer = String("250 ok\r\n");
            }
            if (faulting) {
                connection.closing = true;
                return;
            }
            reply(connection, answer.view());
        }
    }

    // Runs the network until it rests, closing the connections that a fault or a QUIT closes, and resuming the sender
    // after each try that failed, as its owner does once the delay passes.
    void settle() {
        uint32_t waits = 0;
        for (uint32_t round = 0; round < 64; ++round) {
            prNetNullRun(net);
            bool closed = false;
            for (uint32_t i = 0; i < connectionCount; ++i) {
                SmtpConnection& connection = connections[i];
                if (connection.closing && connection.stream != nullptr) {
                    prNetStreamDestroy(connection.stream);
                    connection.stream = nullptr;
                    closed = true;
                }
            }
            if (closed)
                continue;
            // A disk that lost power fails every try, as the process that ran the sender is gone.
            if (deferred && !disk->failed) {
                deferred = false;
                mailSenderResume(sender);
                continue;
            }
            if (++waits > 2)
                return;
        }
        FAIL("the sender never rested");
    }
};

// Returns how many of the subjects in `accepted` are `subject`.
uint32_t takenOf(const Array<String>& accepted, PrStringView subject) {
    uint32_t taken = 0;
    for (const String& one : accepted)
        taken += one == subject ? 1 : 0;
    return taken;
}

constexpr SmtpFault kSmtpFaults[] = {SmtpFault_CutBefore, SmtpFault_CutAfter, SmtpFault_Transient, SmtpFault_Permanent};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("mail send");

TEST_CASE("a sender sends the store's submissions over a connection each, without their Bcc field, and each leaves the "
        "store once the server accepts it") {
    Fixture f;
    f.send("one");
    CHECK(handoffsOf(f.store) == "one submit\n");
    f.signIn();
    String text = f.takeMessage();
    CHECK(text == "Message-ID: <one@example.com>\r\nSubject: one\r\n\r\nhi\r\n.\r\n");
    REQUIRE(f.outcomes.count() == 1);
    CHECK(f.outcomes[0] == "one sent");
    CHECK(handoffsOf(f.store).isEmpty());
    CHECK(f.take() == "QUIT\r\n");
    f.serve("221 bye\r\n");
    // A message written later goes over a connection of its own.
    f.send("two");
    CHECK(f.connections == 2);
    f.signIn();
    f.takeMessage();
    REQUIRE(f.outcomes.count() == 2);
    CHECK(f.outcomes[1] == "two sent");
}

TEST_CASE("a sender that copies sent messages leaves each as a Sent handoff, with its Bcc field, in the commit that "
        "records its acceptance") {
    Fixture f(false, true);
    f.send("one");
    f.signIn();
    f.takeMessage();
    CHECK(f.outcomes.last() == "one sent");
    CHECK(handoffsOf(f.store) == "one sent\n");
    // The copy keeps the Bcc field, as the sender's own record of whom the message went to.
    CHECK(handoffBytes(f.store, "one") ==
        "Message-ID: <one@example.com>\r\nBcc: hidden@example.com\r\nSubject: one\r\n\r\nhi\r\n");
}

TEST_CASE("a sender sends the submissions that the store held when it started, in order") {
    Fixture f;
    mailSenderDestroy(f.sender);
    f.sender = nullptr;
    putSend(f.store, "one");
    putSend(f.store, "two");
    f.sender = f.makeSender();
    prNetNullRun(f.net);
    CHECK(f.connections == 1);
    f.signIn();
    CHECK(prStringContains(f.takeMessage().view(), "Subject: one"));
    f.take();
    f.serve("221 bye\r\n");
    f.signIn();
    CHECK(prStringContains(f.takeMessage().view(), "Subject: two"));
    REQUIRE(f.outcomes.count() == 2);
    CHECK(f.outcomes[0] == "one sent");
    CHECK(f.outcomes[1] == "two sent");
}

TEST_CASE("a message whose connection closed once its body went out is sent again once resumed, since a duplicate is "
        "better than a loss") {
    Fixture f;
    f.send("one");
    f.signIn();
    CHECK(prStringEndsWith(f.takeText().view(), "Subject: one\r\n\r\nhi\r\n.\r\n"));
    f.cut();
    REQUIRE(f.outcomes.count() == 1);
    CHECK(f.outcomes[0] == "one deferred the connection closed before the server confirmed the message");
    CHECK(handoffsOf(f.store) == "one submit\n");
    f.resume();
    CHECK(f.connections == 2);
    f.signIn();
    f.takeMessage();
    CHECK(f.outcomes.last() == "one sent");
    CHECK(handoffsOf(f.store).isEmpty());
}

TEST_CASE("a message that a sender left part sent goes again with the next sender") {
    // Before its body went, and after it.
    for (uint32_t step = 0; step < 2; ++step) {
        bool bodySent = step != 0;
        CAPTURE(bodySent);
        Fixture f;
        f.send("one");
        putSend(f.store, "two");
        f.signIn();
        if (bodySent) {
            f.takeText();
        } else {
            f.serve("250 ok\r\n");
            CHECK(f.take() == "RCPT TO:<ann@example.com>\r\n");
        }
        f.restart();
        CHECK(handoffsOf(f.store) == "one submit\ntwo submit\n");
        f.signIn();
        CHECK(prStringContains(f.takeMessage().view(), "Subject: one"));
    }
}

TEST_CASE("a sender finds on a check a submission that another process wrote to the store") {
    Fixture f;
    // The sender finds nothing to send when it starts.
    prNetNullRun(f.net);
    PrMailStore* other = nullptr;
    REQUIRE(prMailStoreOpen(&f.disk, "/store", nullptr, &other) == PrStatus_Ok);
    putSend(other, "one");
    prMailStoreClose(other);
    // No local change announces it.
    prNetNullRun(f.net);
    CHECK(f.connections == 0);
    mailSenderCheck(f.sender);
    prNetNullRun(f.net);
    REQUIRE(f.connections == 1);
    f.signIn();
    CHECK(prStringContains(f.takeMessage().view(), "Subject: one"));
}

TEST_CASE("a sender whose try fails waits for its owner: neither time, nor the store's changes, nor a check sends") {
    Fixture f;
    f.refusals = 1;
    f.send("one");
    REQUIRE(f.outcomes.count() == 1);
    CHECK(f.outcomes[0] == "one deferred cannot connect to the server");
    CHECK(handoffsOf(f.store) == "one submit\n");
    prNetNullAdvance(f.net, kPrMailSendRetryLastMilliseconds * 4);
    f.send("two");
    mailSenderCheck(f.sender);
    prNetNullRun(f.net);
    CHECK(f.connections == 1);
    // Resumed, it tries again, and a connection that closes early fails the try too.
    f.resume();
    CHECK(f.connections == 2);
    f.cut();
    CHECK(f.outcomes.last() == "one deferred the connection to the server closed");
    f.resume();
    CHECK(f.connections == 3);
    f.signIn();
    f.takeMessage();
    CHECK(f.outcomes.last() == "one sent");
}

TEST_CASE("a sender sends in order: a message that the server refuses for now holds up the next, until the server "
        "decides it") {
    Fixture f;
    f.send("one");
    f.signIn();
    f.serve("250 ok\r\n");
    CHECK(f.take() == "RCPT TO:<ann@example.com>\r\n");
    f.serve("451 4.7.1 greylisted, try again later\r\n");
    f.take();
    REQUIRE(f.outcomes.count() == 1);
    CHECK(f.outcomes[0] == "one deferred ann@example.com was refused: 4.7.1 greylisted, try again later");
    CHECK(handoffsOf(f.store) == "one submit\n");
    // A message written meanwhile waits behind it.
    f.send("two");
    CHECK(f.connections == 1);
    // A server that refuses the connection, for now or for good, fails the try.
    f.resume();
    f.serve("421 4.3.2 too busy, come back later\r\n");
    CHECK(f.outcomes.last() == "one deferred the server refused the connection: 4.3.2 too busy, come back later");
    f.resume();
    f.serve("554 5.7.1 your address is listed\r\n");
    CHECK(f.outcomes.last() == "one deferred the server refused the connection: 5.7.1 your address is listed");
    // The server refuses the recipient for good: the message is held.
    f.resume();
    f.signIn();
    f.serve("250 ok\r\n");
    f.take();
    f.serve("550 5.1.1 no such user\r\n");
    CHECK(f.outcomes.last() == "one held ann@example.com was refused: 5.1.1 no such user");
    // The client ends the transaction, and the sender the connection.
    CHECK(f.take() == "RSET\r\n");
    f.serve("250 ok\r\n");
    CHECK(f.take() == "QUIT\r\n");
    f.serve("221 bye\r\n");
    CHECK(handoffsOf(f.store) == "one submit held ann@example.com was refused: 5.1.1 no such user\ntwo submit\n");
    // That decided it, so the next goes at once.
    CHECK(f.connections == 5);
    f.signIn();
    CHECK(prStringContains(f.takeMessage().view(), "Subject: two"));
    CHECK(f.outcomes.last() == "two sent");
}

TEST_CASE("a sender takes a 421 to a message's command as the connection's, not the message's refusal") {
    Fixture f;
    f.send("one");
    putSend(f.store, "two");
    f.signIn();
    f.serve("421 4.3.2 shutting down\r\n");
    CHECK(f.outcomes.last() == "one deferred the server refused the message: 4.3.2 shutting down");
    // Both wait: the next does not go at once, and neither is held.
    CHECK(f.connections == 1);
    CHECK(handoffsOf(f.store) == "one submit\ntwo submit\n");
    f.resume();
    CHECK(f.connections == 2);
    f.signIn();
    CHECK(prStringContains(f.takeMessage().view(), "Subject: one"));
}

TEST_CASE("a sender sends a message that the owner writes or retries at once, unless it waits for its owner") {
    Fixture f;
    f.refusals = 1;
    f.send("one");
    CHECK(f.connections == 1);
    CHECK(f.outcomes.last() == "one deferred cannot connect to the server");
    // A new message waits, behind the first.
    f.send("two");
    CHECK(f.connections == 1);
    f.resume();
    CHECK(f.connections == 2);
    f.signIn();
    f.serve("550 5.1.0 sender rejected\r\n");
    CHECK(f.take() == "QUIT\r\n");
    f.serve("221 bye\r\n");
    CHECK(prStringStartsWith(f.outcomes.last().view(), "one held "));
    CHECK(f.connections == 3);
    f.signIn();
    f.takeMessage();
    CHECK(f.outcomes.last() == "two sent");
    f.take();
    f.serve("221 bye\r\n");
    // A message retried goes at once.
    f.refusals = 1;
    REQUIRE(prMailStoreRetry(f.store, "<one@example.com>"));
    prNetNullRun(f.net);
    CHECK(f.connections == 4);
    CHECK(f.outcomes.last() == "one deferred cannot connect to the server");
    // A handoff that is not held is not retried.
    CHECK(!prMailStoreRetry(f.store, "one@example.com"));
    CHECK(!prMailStoreRetry(f.store, "none@example.com"));
}

TEST_CASE("a sender whose store cannot record that the server accepted a message sends nothing more, and does not send "
        "it again, until the store records it") {
    Fixture f;
    f.send("one");
    putSend(f.store, "two");
    f.signIn();
    f.takeText();
    f.disk.failAfter = 1;
    f.disk.failsOnce = true;
    f.serve("250 queued\r\n");
    REQUIRE(f.disk.failed);
    CHECK(f.outcomes.last() == "one sent the message was sent, but the store could not record so yet");
    CHECK(f.take() == "QUIT\r\n");
    f.serve("221 bye\r\n");
    f.disk.failed = false;
    f.disk.failsOnce = false;
    f.disk.failAfter = 0;
    // The next try records the acceptance first, and sends only the next message. A commit that failed at its flush may
    // have recorded it already.
    String held = handoffsOf(f.store);
    CHECK((held == "one submit\ntwo submit\n" || held == "two submit\n"));
    f.signIn();
    CHECK(prStringContains(f.takeMessage().view(), "Subject: two"));
    CHECK(handoffsOf(f.store).isEmpty());
}

TEST_CASE("a submission can be discarded whatever became of it: one discarded before its connection sends goes "
        "unsent, and one being sent leaves nothing once sent") {
    Fixture f;
    f.send("one");
    putSend(f.store, "two");
    f.signIn();
    f.serve("550 5.1.0 sender rejected\r\n");
    CHECK(handoffsOf(f.store) == "one submit held the server refused the message: 5.1.0 sender rejected\ntwo submit\n");
    CHECK(f.take() == "QUIT\r\n");
    f.serve("221 bye\r\n");
    CHECK(prMailStoreDiscard(f.store, "<one@example.com>"));
    CHECK(handoffsOf(f.store) == "two submit\n");
    // The second is being sent: a discard leaves it going, and the store holds nothing once the server accepts it.
    f.signIn();
    CHECK(prMailStoreDiscard(f.store, "two@example.com"));
    f.takeMessage();
    CHECK(f.outcomes.last() == "two sent");
    CHECK(handoffsOf(f.store).isEmpty());
}

TEST_CASE("a sender holds a message to an address that would end its command, and sends no part of it") {
    Fixture f;
    f.send("one", "ann@example.com>\r\nRCPT TO:<x@example.com");
    f.serve("220 ready\r\n");
    f.take();
    f.serve("250-mail.example.com\r\n250 AUTH PLAIN\r\n");
    f.take();
    f.serve("235 ok\r\n");
    CHECK(f.take() == "QUIT\r\n");
    REQUIRE(f.outcomes.count() == 1);
    CHECK(f.outcomes[0] == "one held the message has an address that cannot be sent to");
    CHECK(handoffsOf(f.store) == "one submit held the message has an address that cannot be sent to\n");
}

TEST_CASE("a sender to a server that starts TLS with STARTTLS runs its prelude, and says why one fails") {
    Fixture f(true);
    PrStringView answers[] = {"220 ready\r\n", "250-mail.example.com\r\n250 STARTTLS\r\n", "220 go\r\n"};
    f.answers = Span<PrStringView>(answers, 3);
    // The server greeted the connection before TLS, so the client sends EHLO immediately.
    f.send("one");
    CHECK(f.take() == "EHLO example.com\r\n");
    f.cut();
    REQUIRE(f.outcomes.count() == 1);
    // A server that does not offer STARTTLS leaves the message waiting, with an explanation.
    answers[1] = "250-mail.example.com\r\n250 AUTH PLAIN\r\n";
    f.resume();
    REQUIRE(f.outcomes.count() == 2);
    CHECK(f.outcomes[1] == "one deferred the server does not offer STARTTLS");
}

TEST_CASE("a sender that cannot read the store says so, and tries again once resumed") {
    Fixture f;
    mailSenderDestroy(f.sender);
    putSend(f.store, "one");
    // The disk fails the read of which message goes next: the sender reports it, and connects to no server. The shared
    // memory holds no whole root, as a process that died writing one leaves it, so the read reaches the disk.
    const uint32_t* shared = f.disk.names.get("/store/shared");
    REQUIRE(shared != nullptr);
    Array<uint8_t>* memory = f.disk.memories.get(*shared);
    REQUIRE(memory != nullptr);
    prMemFill(memory->data() + 8, 0x5a, 2 * 112);
    f.disk.unreadableFrom = 1;
    f.sender = f.makeSender();
    prNetNullRun(f.net);
    CHECK(f.connections == 0);
    REQUIRE(f.outcomes.count() == 1);
    CHECK(f.outcomes[0] == "- deferred the store could not be read");
    // Once the disk reads again, the message goes once the sender is resumed.
    f.disk.unreadableFrom = 0;
    f.resume();
    CHECK(f.connections == 1);
    f.signIn();
    CHECK(prStringContains(f.takeMessage().view(), "Subject: one"));
}

TEST_CASE("a sender loses no message whichever command a fault meets: each is sent, or held if the server refused it "
        "for good, and only one whose acceptance was cut is sent twice") {
    uint32_t commands = 0;
    {
        SimulatedDisk disk;
        simulatedDiskInit(&disk, 1);
        Array<String> accepted;
        SmtpServer server(&disk, &accepted);
        putSend(server.store, "one");
        putSend(server.store, "two");
        server.settle();
        REQUIRE(accepted.count() == 2);
        REQUIRE(handoffsOf(server.store).isEmpty());
        commands = server.commands;
    }
    REQUIRE(commands >= 16);
    for (uint32_t at = 1; at <= commands; ++at) {
        for (SmtpFault fault : kSmtpFaults) {
            CAPTURE(at);
            CAPTURE(fault);
            SimulatedDisk disk;
            simulatedDiskInit(&disk, 1);
            Array<String> accepted;
            SmtpServer server(&disk, &accepted);
            server.faultAt = at;
            server.fault = fault;
            putSend(server.store, "one");
            putSend(server.store, "two");
            server.settle();
            CHECK(server.faulted);
            String handoffs = handoffsOf(server.store);
            const char* const subjects[] = {"one", "two"};
            for (const char* subject : subjects) {
                CAPTURE(subject);
                uint32_t taken = takenOf(accepted, subject);
                bool held = prStringContains(handoffs.view(), format("{} submit held", subject));
                bool waiting = prStringContains(handoffs.view(), format("{} submit\n", subject));
                // Nothing waits once the sender rests, and a message is held only if the server never took it.
                CHECK(!waiting);
                CHECK(held == (taken == 0));
                if (held)
                    CHECK(fault == SmtpFault_Permanent);
                // A message goes twice only if the connection was cut once the server took its text.
                if (taken > 1) {
                    CHECK(taken == 2);
                    CHECK(server.faultedText);
                    CHECK(fault == SmtpFault_CutAfter);
                }
            }
        }
    }
}

TEST_CASE("a submission outlasts a power loss at any write of its sending, and is sent, if twice then only across the loss") {
    // The writes, barriers and flushes that sending a message takes.
    uint64_t operations = 0;
    {
        SimulatedDisk disk;
        simulatedDiskInit(&disk, 1);
        Array<String> accepted;
        SmtpServer server(&disk, &accepted);
        putSend(server.store, "one");
        uint64_t start = disk.operations;
        server.settle();
        operations = disk.operations - start;
        REQUIRE(accepted.count() == 1);
    }
    REQUIRE(operations != 0);
    for (uint64_t at = 1; at <= operations; ++at) {
        CAPTURE(at);
        SimulatedDisk disk;
        simulatedDiskInit(&disk, at);
        Array<String> accepted;
        {
            SmtpServer server(&disk, &accepted);
            putSend(server.store, "one");
            disk.failAfter = at;
            disk.lossOnFail = true;
            server.settle();
            REQUIRE(disk.failed);
        }
        simulatedDiskRestoreLoss(&disk);
        uint32_t takenBefore = takenOf(accepted, "one");
        CHECK(takenBefore <= 1);
        // The next process's sender sends what the store still holds.
        SmtpServer server(&disk, &accepted);
        server.settle();
        CHECK(handoffsOf(server.store).isEmpty());
        uint32_t taken = takenOf(accepted, "one");
        CHECK(taken >= 1);
        CHECK(taken <= 2);
    }
}

TEST_SUITE_END();
