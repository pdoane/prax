// Tests the prelude that prTlsConnect runs before a backend's TLS, as STARTTLS does, over the null network with a
// backend of the tests' own that runs over a transport.

#include "pr/net.h"
#include "pr/net_null.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/tls.h"
#include "pr/tls_backend.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

using namespace pr;

// A backend that runs over a transport, takes the settings that `refuse` does not name, and makes no session: the tests
// end at the handover.
struct FakeTls {
    PrTls tls{};
    PrStatus refuse = PrStatus_Ok;      // what checkFn and connectFn return for any settings
    uint32_t connects = 0;
    bool sawPrelude = false;            // a connection that reached the backend held a prelude to release
};

// A prelude that sends STARTTLS, and goes on to TLS once a reply ends with "220 go".
PrTlsPreludeStep startTls(void* PR_NULLABLE, PrByteView received, PrTextBuffer* send) {
    PrStringView text = prStringFromBytes(received);
    if (text.isEmpty()) {
        prTextBufferAppend(send, "STARTTLS\r\n");
        return PrTlsPreludeStep_More;
    }
    return prStringEndsWith(text, "220 go\r\n") ? PrTlsPreludeStep_Secure : PrTlsPreludeStep_More;
}

// The client's session over one end of a pair, whose other end the test plays the server on.
struct Fixture {
    PrNet* net = prNetNullCreate(manualClock());
    FakeTls fake;
    PrNetStream* server = nullptr;
    PrNetStream* client = nullptr;
    PrTlsSession* session = nullptr;
    String sent;
    Array<PrNetStreamEvent> events;

    Fixture() {
        fake.tls.destroyFn = [](PrTls*) {};
        fake.tls.connectFn = [](PrTls* tls, const PrTlsSessionDesc* desc, PrTlsSession**) -> PrStatus {
            FakeTls* backend = reinterpret_cast<FakeTls*>(tls);
            ++backend->connects;
            backend->sawPrelude = backend->sawPrelude || desc->prelude.release != nullptr;
            return backend->refuse != PrStatus_Ok ? backend->refuse : PrStatus_NotSupported;
        };
        fake.tls.checkFn = [](PrTls* tls, const PrTlsSessionDesc*) { return reinterpret_cast<FakeTls*>(tls)->refuse; };
        fake.tls.net = net;
        prNetNullCreatePair(net, onServer, this, nullptr, &server, &client);
    }

    ~Fixture() {
        if (session != nullptr)
            prNetStreamDestroy(prTlsSessionAsStream(session));
        else
            prNetStreamDestroy(client);
        prNetStreamDestroy(server);
        prNetNullRun(net);
        prNetDestroy(net);
    }

    static void onServer(void* PR_NULLABLE context, PrNetStream* stream, PrNetStreamEvent event) {
        if (event != PrNetStreamEvent_Readable)
            return;
        uint8_t buffer[512];
        for (size_t size; (size = prNetStreamRead(stream, buffer, sizeof(buffer))) != 0;)
            static_cast<Fixture*>(context)->sent.append(PrStringView(reinterpret_cast<const char*>(buffer), size));
    }

    static void onSession(void* PR_NULLABLE context, PrNetStream*, PrNetStreamEvent event) {
        static_cast<Fixture*>(context)->events.push(event);
    }

    PrStatus connect() {
        PrTlsSessionDesc desc{
            .transport = client,
            .host = "mail.example.com",
            .port = 587,
            .prelude = {.step = startTls},
            .event = onSession,
            .context = this,
        };
        PrStatus status = prTlsConnect(&fake.tls, &desc, &session);
        prNetNullRun(net);
        return status;
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("tls prelude");

TEST_CASE("a prelude without a step is none: its context is released at once, and no backend holds it") {
    Fixture f;
    uint32_t released = 0;
    PrTlsSessionDesc desc{
        .transport = f.client,
        .host = "mail.example.com",
        .port = 465,
        .prelude = {.release = [](void* PR_NULLABLE count) { ++*static_cast<uint32_t*>(count); }, .context = &released},
        .event = Fixture::onSession,
        .context = &f,
    };
    CHECK(prTlsConnect(&f.fake.tls, &desc, &f.session) == PrStatus_NotSupported);
    CHECK(f.fake.connects == 1);
    CHECK(!f.fake.sawPrelude);
    CHECK(released == 1);
}

TEST_CASE("a prelude over a given stream reads what the stream held before it was given") {
    Fixture f;
    // The server's reply arrived before the session took the stream, and no event will say so again.
    prNetStreamSetEvent(f.client, [](void* PR_NULLABLE, PrNetStream*, PrNetStreamEvent) {}, nullptr);
    prNetStreamWrite(f.server, prStringBytes("220 go\r\n"));
    prNetNullRun(f.net);
    CHECK(f.connect() == PrStatus_Ok);
    CHECK(f.sent == "STARTTLS\r\n");
    // The prelude ended with what was waiting, and handed the connection to the backend.
    CHECK(f.fake.connects == 1);
}

TEST_CASE("a prelude's first step receives no bytes, even when bytes are already on their way") {
    Fixture f;
    // The greeting is written but not yet delivered, so its event is still to come when the session takes the stream.
    prNetStreamWrite(f.server, prStringBytes("220 go\r\n"));
    Array<size_t> steps;
    PrTlsSessionDesc desc{
        .transport = f.client,
        .host = "mail.example.com",
        .port = 587,
        .prelude = {
            .step = [](void* PR_NULLABLE context, PrByteView received, PrTextBuffer* send) {
                static_cast<Array<size_t>*>(context)->push(received.size);
                return startTls(nullptr, received, send);
            },
            .context = &steps,
        },
        .event = Fixture::onSession,
        .context = &f,
    };
    CHECK(prTlsConnect(&f.fake.tls, &desc, &f.session) == PrStatus_Ok);
    prNetNullRun(f.net);
    REQUIRE(steps.count() == 2);
    CHECK(steps[0] == 0);
    CHECK(steps[1] == 8);
    CHECK(f.sent == "STARTTLS\r\n");
}

TEST_CASE("settings that the backend refuses fail the connection before anything is sent in plaintext") {
    Fixture f;
    f.fake.refuse = PrStatus_InvalidData;
    CHECK(f.connect() == PrStatus_InvalidData);
    CHECK(f.session == nullptr);
    CHECK(f.sent.isEmpty());
    CHECK(f.fake.connects == 0);
}

TEST_CASE("bytes that the server sends after the reply that ends the prelude fail it, as plaintext passed off as TLS") {
    Fixture f;
    REQUIRE(f.connect() == PrStatus_Ok);
    CHECK(f.sent == "STARTTLS\r\n");
    // A reply that fills the runner's read of 4096 bytes exactly, so that the bytes after it arrive apart from it.
    String full;
    while (full.count() + 9 + 8 <= 4096)
        full.append("220-pad\r\n");
    while (full.count() < 4096 - 8)
        full.append('x');
    full.append("220 go\r\n");
    REQUIRE(full.count() == 4096);
    prNetStreamWrite(f.server, prStringBytes(full));
    prNetStreamWrite(f.server, prStringBytes("injected"));
    prNetNullRun(f.net);
    CHECK(f.fake.connects == 0);
    REQUIRE(!f.events.isEmpty());
    CHECK(f.events.last() == PrNetStreamEvent_Fail);
    CHECK(prTlsSessionInfo(f.session).failure == PrTlsFailure_Prelude);
}

TEST_CASE("a backend that refuses the session once the prelude is done fails it as TLS, not as the prelude") {
    Fixture f;
    REQUIRE(f.connect() == PrStatus_Ok);
    // The settings passed the check, and the backend refuses at the handover all the same.
    f.fake.tls.checkFn = nullptr;
    f.fake.refuse = PrStatus_InvalidData;
    prNetStreamWrite(f.server, prStringBytes("220 go\r\n"));
    prNetNullRun(f.net);
    CHECK(f.fake.connects == 1);
    REQUIRE(!f.events.isEmpty());
    CHECK(f.events.last() == PrNetStreamEvent_Fail);
    CHECK(prTlsSessionInfo(f.session).failure == PrTlsFailure_Handshake);
}

TEST_SUITE_END();
