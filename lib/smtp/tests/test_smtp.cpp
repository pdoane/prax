#include "pr/function.h"
#include "pr/net_null.h"
#include "pr/smtp.h"
#include "pr/smtp_starttls.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestSmtpCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

// Runs one prelude step on `received`, and writes what it sends to `sent`.
PrTlsPreludeStep stepOf(const PrTlsPrelude& prelude, PrStringView received, String* sent) {
    PrTextBuffer send = {};
    PrTlsPreludeStep next = prelude.step(prelude.context, prStringBytes(received), &send);
    *sent = prTextBufferView(&send);
    prTextBufferReset(&send);
    return next;
}

// A client connected to a server that the test scripts, recording what the client sent and reported, one line each.
struct Fixture {
    PrNet* net = nullptr;
    PrNetStream* server = nullptr;
    PrSmtpClient* client = nullptr;
    String sent;
    String log;

    explicit Fixture(bool greeted = false) {
        net = prNetNullCreate(manualClock());
        PrNetStream* clientEnd = nullptr;
        prNetNullCreatePair(net, onServer, this, nullptr, &server, &clientEnd);
        PrSmtpClientDesc desc = {
            .net = net,
            .stream = clientEnd,
            .domain = "client.example",
            .event = onEvent,
            .context = this,
            .greeted = greeted,
        };
        client = prSmtpClientCreate(&desc);
        prNetNullRun(net);
    }

    ~Fixture() {
        prSmtpClientDestroy(client);
        prNetStreamDestroy(server);
        prNetNullRun(net);
        prNetDestroy(net);
    }

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    void serve(PrStringView text) {
        prNetStreamWrite(server, prStringBytes(text));
        prNetNullRun(net);
    }

    String take() {
        prNetNullRun(net);
        String text = sent;
        sent.clear();
        return text;
    }

    String takeLog() {
        String text = log;
        log.clear();
        return text;
    }

    // Greets the client and answers its EHLO with `extensions`, one per line.
    void greet(PrStringView extensions) {
        serve("220 mail.example ESMTP ready\r\n");
        CHECK(take() == "EHLO client.example\r\n");
        serve(format("250-mail.example\r\n{}", extensions));
        CHECK(takeLog() == "ready 250\n");
    }

    static void onServer(void* PR_NULLABLE context, PrNetStream* stream, PrNetStreamEvent event) {
        Fixture* fixture = static_cast<Fixture*>(context);
        if (event != PrNetStreamEvent_Readable)
            return;
        uint8_t buffer[256];
        for (size_t size; (size = prNetStreamRead(stream, buffer, sizeof(buffer))) != 0;)
            fixture->sent.append(PrStringView(reinterpret_cast<const char*>(buffer), size));
    }

    static void onEvent(void* PR_NULLABLE context, PrSmtpClient*, const PrSmtpEvent* event) {
        Fixture* fixture = static_cast<Fixture*>(context);
        const PrSmtpReply& reply = event->reply;
        switch (event->kind) {
            case PrSmtpEventKind_Ready:
                fixture->log.append(format("ready {}\n", reply.code));
                break;
            case PrSmtpEventKind_Done:
                fixture->log.append(format("{} done {}\n", event->request, reply.code));
                break;
            case PrSmtpEventKind_Failed:
                fixture->log.append(format("{} failed {} {}.{}.{} {}{}\n", event->request, reply.code,
                    reply.enhancedClass, reply.enhancedSubject, reply.enhancedDetail, reply.text,
                    event->recipient.isNull() ? String() : format(" at {}", event->recipient)));
                break;
            case PrSmtpEventKind_Closed:
                fixture->log.append(format("closed {}", uint32_t(event->error)));
                if (reply.code != 0)
                    fixture->log.append(format(" {} {}", reply.code, reply.text));
                if (event->bodySent)
                    fixture->log.append(" body sent");
                fixture->log.append('\n');
                break;
        }
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an SMTP client greets the server and reads its extensions") {
    Fixture fixture;
    fixture.greet("250-PIPELINING\r\n250-SIZE 104857600\r\n250-AUTH SCRAM-SHA-256 PLAIN\r\n250 SMTPUTF8\r\n");
    CHECK(prSmtpClientHasExtension(fixture.client, "pipelining"));
    CHECK(prSmtpClientExtension(fixture.client, "AUTH") == "SCRAM-SHA-256 PLAIN");
    CHECK(prSmtpClientExtension(fixture.client, "SMTPUTF8") == "");
    CHECK(prSmtpClientExtension(fixture.client, "STARTTLS").isNull());
}

TEST_CASE("an SMTP client signs in by SCRAM-SHA-256, and verifies the server") {
    Fixture fixture;
    fixture.greet("250 AUTH SCRAM-SHA-256\r\n");
    PrSaslClientDesc desc = {
        .mechanism = PrSaslMechanism_ScramSha256,
        .username = "user",
        .password = "pencil",
        .authorization = "",
        .nonce = "rOprNGfwEbeRWgbNEkqO",
    };
    PrSaslClient* sasl = prSaslClientCreate(&desc);
    prSmtpClientAuthenticate(fixture.client, sasl, PrSaslMechanism_ScramSha256);
    CHECK(fixture.take() == "AUTH SCRAM-SHA-256 biwsbj11c2VyLHI9ck9wck5HZndFYmVSV2diTkVrcU8=\r\n");
    fixture.serve("334 cj1yT3ByTkdmd0ViZVJXZ2JORWtxTyVodllEcFdVYTJSYVRDQWZ1eEZJbGopaE5sRiRrMCxzPVcyMlphSjBTTlk3c29Fc1VFamI2Z1E9PSxpPTQwOTY=\r\n");
    CHECK(fixture.take() == "Yz1iaXdzLHI9ck9wck5HZndFYmVSV2diTkVrcU8laHZZRHBXVWEyUmFUQ0FmdXhGSWxqKWhObEYkazAscD1kSHpiWmFwV0lrNGpVaE4rVXRlOXl0YWc5empmTUhnc3FtbWl6N0FuZFZRPQ==\r\n");
    fixture.serve("334 dj02cnJpVFJCaTIzV3BSUi93dHVwK21NaFVaVW4vZEI1bkxUSlJzamw5NUc0PQ==\r\n");
    CHECK(fixture.take() == "\r\n");
    fixture.serve("235 2.7.0 authenticated\r\n");
    CHECK(fixture.takeLog() == "1 done 235\n");
    prSaslClientDestroy(sasl);
}

TEST_CASE("an SMTP client refuses a server that reports success without proving the password") {
    Fixture fixture;
    fixture.greet("250 AUTH SCRAM-SHA-256\r\n");
    PrSaslClientDesc desc = {
        .mechanism = PrSaslMechanism_ScramSha256,
        .username = "user",
        .password = "pencil",
        .authorization = "",
        .nonce = "",
    };
    PrSaslClient* sasl = prSaslClientCreate(&desc);
    prSmtpClientAuthenticate(fixture.client, sasl, PrSaslMechanism_ScramSha256);
    fixture.take();
    fixture.serve("235 2.7.0 authenticated\r\n");
    CHECK(prStringStartsWith(fixture.takeLog().view(), "1 failed 535 5.7.8"));
    prSaslClientDestroy(sasl);
}

TEST_CASE("an SMTP client closes once its server stays silent past RFC 5321's timeouts while it waits for a reply") {
    Fixture fixture;
    fixture.greet("250 ENHANCEDSTATUSCODES\r\n");
    // With nothing to send, the client waits on nothing.
    prNetNullAdvance(fixture.net, 3600000);
    CHECK(fixture.takeLog() == "");
    PrStringView recipients[] = {"to@example.com"};
    PrSmtpMessage message = {
        .from = "from@example.com",
        .recipients = recipients,
        .recipientCount = 1,
        .bytes = prStringBytes("Subject: slow\r\n\r\nbody"),
    };
    prSmtpClientSend(fixture.client, &message);
    CHECK(fixture.take() == "MAIL FROM:<from@example.com>\r\n");
    fixture.serve("250 ok\r\n");
    CHECK(fixture.take() == "RCPT TO:<to@example.com>\r\n");
    fixture.serve("250 ok\r\n");
    CHECK(fixture.take() == "DATA\r\n");
    fixture.serve("354 go ahead\r\n");
    CHECK(fixture.take() == "Subject: slow\r\n\r\nbody\r\n.\r\n");
    // The server has ten minutes to accept the message.
    prNetNullAdvance(fixture.net, 9 * 60000);
    CHECK(fixture.takeLog() == "");
    prNetNullAdvance(fixture.net, 2 * 60000);
    CHECK(fixture.takeLog() == format("closed {} body sent\n", uint32_t(PrNetError_TimedOut)));
}

TEST_CASE("an SMTP client sends a message to its recipients, with the dots that start lines doubled") {
    Fixture fixture;
    fixture.greet("250-SIZE 1000\r\n250 ENHANCEDSTATUSCODES\r\n");
    PrStringView recipients[] = {"to@example.com", "bcc@example.com"};
    PrSmtpMessage message = {
        .from = "from@example.com",
        .recipients = recipients,
        .recipientCount = 2,
        .bytes = prStringBytes("Subject: dots\r\n\r\n.leading dot\r\n..two\r\nend"),
    };
    prSmtpClientSend(fixture.client, &message);
    CHECK(fixture.take() == "MAIL FROM:<from@example.com> SIZE=41\r\n");
    fixture.serve("250 2.1.0 ok\r\n");
    CHECK(fixture.take() == "RCPT TO:<to@example.com>\r\n");
    fixture.serve("250 2.1.5 ok\r\n");
    CHECK(fixture.take() == "RCPT TO:<bcc@example.com>\r\n");
    fixture.serve("250 2.1.5 ok\r\n");
    CHECK(fixture.take() == "DATA\r\n");
    fixture.serve("354 go ahead\r\n");
    CHECK(fixture.take() == "Subject: dots\r\n\r\n..leading dot\r\n...two\r\nend\r\n.\r\n");
    fixture.serve("250 2.0.0 queued as 12345\r\n");
    CHECK(fixture.takeLog() == "1 done 250\n");

    prSmtpClientQuit(fixture.client);
    // A request made after QUIT does not start on the connection that QUIT closes.
    PrSmtpMessage late = message;
    prSmtpClientSend(fixture.client, &late);
    CHECK(fixture.take() == "QUIT\r\n");
    fixture.serve("221 2.0.0 bye\r\n");
    CHECK(fixture.take() == "");
    prNetStreamDestroy(fixture.server);
    fixture.server = nullptr;
    prNetNullRun(fixture.net);
    CHECK(prStringStartsWith(fixture.takeLog().view(), "2 done 221\n"));
}

TEST_CASE("an SMTP client says whether a connection that closed mid-message had sent the message's body") {
    PrStringView recipient = "to@example.com";
    PrSmtpMessage message = {
        .from = "from@example.com",
        .recipients = &recipient,
        .recipientCount = 1,
        .bytes = prStringBytes("Subject: hi\r\n\r\nhi\r\n"),
    };
    // Closed before the server asked for the body, the server has none of it.
    {
        Fixture fixture;
        fixture.greet("250 ENHANCEDSTATUSCODES\r\n");
        prSmtpClientSend(fixture.client, &message);
        fixture.serve("250 ok\r\n");
        fixture.serve("250 ok\r\n");
        CHECK(prStringEndsWith(fixture.take().view(), "DATA\r\n"));
        prNetStreamDestroy(fixture.server);
        fixture.server = nullptr;
        prNetNullRun(fixture.net);
        String log = fixture.takeLog();
        CHECK(prStringStartsWith(log.view(), "closed "));
        CHECK(!prStringContains(log.view(), "body sent"));
    }
    // Closed once the body went, before the server answered it, the server may have taken it.
    {
        Fixture fixture;
        fixture.greet("250 ENHANCEDSTATUSCODES\r\n");
        prSmtpClientSend(fixture.client, &message);
        fixture.serve("250 ok\r\n");
        fixture.serve("250 ok\r\n");
        fixture.serve("354 go ahead\r\n");
        CHECK(prStringEndsWith(fixture.take().view(), "hi\r\n.\r\n"));
        prNetStreamDestroy(fixture.server);
        fixture.server = nullptr;
        prNetNullRun(fixture.net);
        String log = fixture.takeLog();
        CHECK(prStringStartsWith(log.view(), "closed "));
        CHECK(prStringEndsWith(log.view(), " body sent\n"));
    }
}

TEST_CASE("an SMTP client ends every line of a message in CRLF, so a bare CR hides no dot, and takes only 2xx as done") {
    Fixture fixture;
    fixture.greet("250 SIZE 1000\r\n");
    PrStringView recipients[] = {"to@example.com"};
    PrSmtpMessage message = {
        .from = "from@example.com",
        .recipients = recipients,
        .recipientCount = 1,
        .bytes = prStringBytes("Subject: x\r\n\r\na\r.\nb\r\n"),
    };
    prSmtpClientSend(fixture.client, &message);
    fixture.take();
    fixture.serve("250 ok\r\n");
    fixture.take();
    fixture.serve("250 ok\r\n");
    CHECK(fixture.take() == "DATA\r\n");
    fixture.serve("354 go ahead\r\n");
    CHECK(fixture.take() == "Subject: x\r\n\r\na\r\n..\r\nb\r\n.\r\n");
    // A reply that is not 2xx does not complete the message.
    fixture.serve("354 more\r\n");
    CHECK(prStringStartsWith(fixture.takeLog().view(), "1 failed 354"));
}

TEST_CASE("an SMTP client reports the recipient that the server refuses, resets, and goes on") {
    Fixture fixture;
    fixture.greet("250 SMTPUTF8\r\n");
    PrStringView recipients[] = {"nobody@example.com"};
    PrSmtpMessage message = {
        .from = "caf\xC3\xA9@example.com",
        .recipients = recipients,
        .recipientCount = 1,
        .bytes = prStringBytes("Subject: x\r\n\r\nx\r\n"),
    };
    prSmtpClientSend(fixture.client, &message);
    prSmtpClientSend(fixture.client, &message);
    CHECK(fixture.take() == "MAIL FROM:<caf\xC3\xA9@example.com> SMTPUTF8\r\n");
    fixture.serve("250 ok\r\n");
    CHECK(fixture.take() == "RCPT TO:<nobody@example.com>\r\n");
    fixture.serve("550-5.1.1 no such user\r\n550 5.1.1 really\r\n");
    CHECK(fixture.take() == "RSET\r\n");
    CHECK(fixture.takeLog() == "1 failed 550 5.1.1 5.1.1 no such user\n5.1.1 really at nobody@example.com\n");
    fixture.serve("250 reset\r\n");
    CHECK(fixture.take() == "MAIL FROM:<caf\xC3\xA9@example.com> SMTPUTF8\r\n");
}

TEST_CASE("an SMTP client declares an 8-bit message, and refuses what the server cannot take") {
    PrStringView recipients[] = {"to@example.com"};
    PrSmtpMessage eightBit = {
        .from = "from@example.com",
        .recipients = recipients,
        .recipientCount = 1,
        .bytes = prStringBytes("Subject: x\r\n\r\ncaf\xC3\xA9\r\n"),
    };
    Fixture fixture;
    fixture.greet("250 8BITMIME\r\n");
    prSmtpClientSend(fixture.client, &eightBit);
    CHECK(fixture.take() == "MAIL FROM:<from@example.com> BODY=8BITMIME\r\n");

    // A server of 7-bit text takes neither an 8-bit message nor an address that is not ASCII, so neither is sent. Each
    // fails at the reply to a NOOP, never during the call that sends it.
    Fixture plain;
    plain.greet("250 SIZE 1000\r\n");
    prSmtpClientSend(plain.client, &eightBit);
    PrStringView international[] = {"caf\xC3\xA9@example.com"};
    PrSmtpMessage addressed = {
        .from = "from@example.com",
        .recipients = international,
        .recipientCount = 1,
        .bytes = prStringBytes("x"),
    };
    prSmtpClientSend(plain.client, &addressed);
    CHECK(plain.takeLog() == "");
    CHECK(plain.take() == "NOOP\r\n");
    plain.serve("250 ok\r\n");
    CHECK(plain.takeLog() == "1 failed 0 0.0.0 the server takes only messages of 7-bit text\n");
    CHECK(plain.take() == "NOOP\r\n");
    plain.serve("250 ok\r\n");
    CHECK(plain.takeLog() == "2 failed 0 0.0.0 the server does not take addresses that are not ASCII\n");
}

TEST_CASE("an SMTP client sends nothing for an address that would end its command") {
    CHECK(prSmtpAddressIsValid("ann@example.com"));
    CHECK(prSmtpAddressIsValid("\"ann smith\"@example.com"));
    CHECK(prSmtpAddressIsValid(""));
    CHECK(!prSmtpAddressIsValid("a@b>\r\nRCPT TO:<x@example.com"));
    CHECK(!prSmtpAddressIsValid("a\n@example.com"));
    CHECK(!prSmtpAddressIsValid("a@example.com>"));

    Fixture fixture;
    fixture.greet("250 SIZE 1000\r\n");
    PrStringView injected[] = {"ann@example.com", "a@b>\r\nRCPT TO:<x@example.com"};
    PrSmtpMessage message = {
        .from = "from@example.com",
        .recipients = injected,
        .recipientCount = 2,
        .bytes = prStringBytes("Subject: x\r\n\r\nx\r\n"),
    };
    CHECK(prSmtpClientSend(fixture.client, &message) == 0);
    PrStringView empty[] = {""};
    message.recipients = empty;
    message.recipientCount = 1;
    CHECK(prSmtpClientSend(fixture.client, &message) == 0);
    PrStringView recipients[] = {"ann@example.com"};
    message.from = "from@example.com>\r\nQUIT";
    message.recipients = recipients;
    CHECK(prSmtpClientSend(fixture.client, &message) == 0);
    CHECK(fixture.take() == "");
}

TEST_CASE("an SMTP client closes where a reply of many lines grows past what it holds") {
    Fixture fixture;
    fixture.greet("250 SIZE 1000\r\n");
    prSmtpClientQuit(fixture.client);
    fixture.take();
    String lines;
    for (uint32_t i = 0; i < 2000; ++i)
        lines.append("221-a line of a reply that never ends\r\n");
    fixture.serve(lines);
    CHECK(prStringEndsWith(fixture.takeLog().view(), format("closed {}\n", uint32_t(PrNetError_Protocol))));
}

TEST_CASE("an SMTP client closes where the server refuses the greeting or sends what does not parse") {
    {
        Fixture fixture;
        fixture.serve("554 no service\r\n");
        CHECK(fixture.takeLog() == format("closed {} 554 no service\n", uint32_t(PrNetError_Protocol)));
    }
    {
        Fixture fixture;
        fixture.serve("hello\r\n");
        CHECK(fixture.takeLog() == format("closed {}\n", uint32_t(PrNetError_Protocol)));
    }
}

TEST_CASE("an SMTP client reads the first extension of an EHLO reply whose first line is empty") {
    Fixture fixture;
    fixture.serve("220 mail.example ESMTP ready\r\n");
    CHECK(fixture.take() == "EHLO client.example\r\n");
    fixture.serve("250-\r\n250-PIPELINING\r\n250 SMTPUTF8\r\n");
    CHECK(fixture.takeLog() == "ready 250\n");
    CHECK(prSmtpClientHasExtension(fixture.client, "PIPELINING"));
    CHECK(prSmtpClientHasExtension(fixture.client, "SMTPUTF8"));
}

TEST_CASE("an SMTP client fails the request that the server answers with 421, sends nothing more, and closes") {
    Fixture fixture;
    fixture.greet("250 PIPELINING\r\n");
    PrStringView recipients[] = {"bob@example.com"};
    PrSmtpMessage message = {
        .from = "alice@example.com",
        .recipients = recipients,
        .recipientCount = 1,
        .bytes = prStringBytes("Subject: hi\r\n\r\nhello\r\n"),
    };
    uint32_t first = prSmtpClientSend(fixture.client, &message);
    uint32_t second = prSmtpClientSend(fixture.client, &message);
    CHECK(second != first);
    CHECK(fixture.take() == "MAIL FROM:<alice@example.com>\r\n");
    fixture.serve("421 4.3.2 shutting down\r\n");
    CHECK(fixture.take() == "");
    CHECK(fixture.takeLog() == format("{} failed 421 4.3.2 4.3.2 shutting down\nclosed {} 421 4.3.2 shutting down\n", first,
        uint32_t(PrNetError_Reset)));
}

TEST_CASE("an SMTP client closes with the server's 421, which comes while no command waits") {
    Fixture fixture;
    fixture.greet("250 PIPELINING\r\n");
    fixture.serve("421 4.4.2 idle too long\r\n");
    CHECK(fixture.takeLog() == format("closed {} 421 4.4.2 idle too long\n", uint32_t(PrNetError_Reset)));
}

TEST_CASE("smtp's public header compiles as C") {
    CHECK(prTestSmtpCApi() == 0);
}

TEST_CASE("smtp: a client of a server that greeted it before STARTTLS says EHLO at once") {
    Fixture f(true);
    CHECK(f.take() == "EHLO client.example\r\n");
    f.serve("250-mail.example\r\n250 AUTH PLAIN\r\n");
    CHECK(f.takeLog() == "ready 250\n");
    CHECK(prSmtpClientHasExtension(f.client, "AUTH"));
}

TEST_CASE("smtp: STARTTLS's prelude greets, finds STARTTLS among the extensions, and starts TLS at its 220") {
    PrSmtpStartTls* exchange = prSmtpStartTlsCreate();
    PrTlsPrelude prelude = prSmtpStartTlsPrelude(exchange);
    String sent;
    CHECK(stepOf(prelude, "", &sent) == PrTlsPreludeStep_More);
    CHECK(sent.isEmpty());
    // A multi-line reply arrives in pieces.
    CHECK(stepOf(prelude, "220-mail.example ESMTP\r\n220 rea", &sent) == PrTlsPreludeStep_More);
    CHECK(sent.isEmpty());
    CHECK(stepOf(prelude, "dy\r\n", &sent) == PrTlsPreludeStep_More);
    // What goes before TLS names no one.
    CHECK(sent == "EHLO [127.0.0.1]\r\n");
    CHECK(stepOf(prelude, "250-mail.example\r\n250-starttls\r\n250 SIZE 1000\r\n", &sent) == PrTlsPreludeStep_More);
    CHECK(sent == "STARTTLS\r\n");
    CHECK(stepOf(prelude, "220 2.0.0 go ahead\r\n", &sent) == PrTlsPreludeStep_Secure);
    CHECK(prSmtpStartTlsFailure(exchange).isEmpty());
    prelude.release(prelude.context);
    prSmtpStartTlsRelease(exchange);
}

TEST_CASE("smtp: STARTTLS's prelude fails where the server does not offer it, refuses it, or sends more before TLS") {
    struct Case {
        const char* name;
        PrStringView ehlo;
        PrStringView answer;
        PrStringView failure;
    };
    const Case cases[] = {
        {"not offered", "250-mail.example\r\n250 AUTH PLAIN\r\n", "", "the server does not offer STARTTLS"},
        {
            "refused",
            "250-mail.example\r\n250 STARTTLS\r\n",
            "454 4.7.0 TLS not available\r\n",
            "the server refused STARTTLS: 454 4.7.0 TLS not available",
        },
        {
            "injected",
            "250-mail.example\r\n250 STARTTLS\r\n",
            "220 go\r\n250 injected\r\n",
            "the server sent more before TLS started",
        },
    };
    for (const Case& test : cases) {
        INFO("case: " << test.name);
        PrSmtpStartTls* exchange = prSmtpStartTlsCreate();
        PrTlsPrelude prelude = prSmtpStartTlsPrelude(exchange);
        String sent;
        stepOf(prelude, "", &sent);
        REQUIRE(stepOf(prelude, "220 ready\r\n", &sent) == PrTlsPreludeStep_More);
        PrTlsPreludeStep next = stepOf(prelude, test.ehlo, &sent);
        if (!test.answer.isEmpty()) {
            REQUIRE(next == PrTlsPreludeStep_More);
            next = stepOf(prelude, test.answer, &sent);
        }
        CHECK(next == PrTlsPreludeStep_Refused);
        CHECK(prSmtpStartTlsFailure(exchange) == test.failure);
        prelude.release(prelude.context);
        prSmtpStartTlsRelease(exchange);
    }
    // A server that rejects the connection.
    PrSmtpStartTls* exchange = prSmtpStartTlsCreate();
    PrTlsPrelude prelude = prSmtpStartTlsPrelude(exchange);
    String sent;
    CHECK(stepOf(prelude, "554 no service\r\n", &sent) == PrTlsPreludeStep_Refused);
    CHECK(prSmtpStartTlsFailure(exchange) == "the server refused the connection: 554 no service");
    prSmtpStartTlsRelease(exchange);
    prelude.release(prelude.context);
}

TEST_CASE("smtp: a log leaves out what signs in, until the server answers other than to continue") {
    PrSmtpRedaction redaction{};
    auto logged = [&](PrStringView line) {
        PrTextBuffer out = {};
        prSmtpRedactClientLine(&redaction, line, &out);
        String text(prTextBufferView(&out));
        prTextBufferReset(&out);
        return text;
    };
    CHECK(logged("AUTH PLAIN AHVzZXIAc2VjcmV0") == "AUTH PLAIN <sign-in left out>");
    prSmtpRedactServerLine(&redaction, "235 2.7.0 accepted");
    CHECK(logged("AUTH LOGIN") == "AUTH LOGIN");
    prSmtpRedactServerLine(&redaction, "334 VXNlcm5hbWU6");
    CHECK(logged("dXNlcg==") == "<sign-in left out>");
    prSmtpRedactServerLine(&redaction, "334 UGFzc3dvcmQ6");
    CHECK(logged("c2VjcmV0") == "<sign-in left out>");
    // The lines of a reply before its last do not end it.
    prSmtpRedactServerLine(&redaction, "235-almost");
    CHECK(logged("c2VjcmV0") == "<sign-in left out>");
    prSmtpRedactServerLine(&redaction, "235 accepted");
    CHECK(logged("MAIL FROM:<user@example.com>") == "MAIL FROM:<user@example.com>");
    // A message's lines are never taken for a command, until its lone dot.
    CHECK(logged("DATA") == "DATA");
    prSmtpRedactServerLine(&redaction, "354 go ahead");
    CHECK(logged("AUTH PLAIN in the body") == "AUTH PLAIN in the body");
    CHECK(logged("..") == "..");
    CHECK(logged(".") == ".");
    prSmtpRedactServerLine(&redaction, "250 queued");
    CHECK(logged("AUTH PLAIN AHVzZXIAc2VjcmV0") == "AUTH PLAIN <sign-in left out>");
}

TEST_CASE("a client gives a domain or an address literal in EHLO, and nothing that would end the command") {
    CHECK(prSmtpHelloDomain("client.example") == "client.example");
    CHECK(prSmtpHelloDomain("[192.0.2.1]") == "[192.0.2.1]");
    CHECK(prSmtpHelloDomain("[IPv6:2001:db8::1]") == "[IPv6:2001:db8::1]");
    CHECK(prSmtpHelloDomain("evil.example\r\nRCPT TO:<x@example.com>") == "[127.0.0.1]");
    CHECK(prSmtpHelloDomain("two words") == "[127.0.0.1]");
    CHECK(prSmtpHelloDomain("") == "[127.0.0.1]");
}
