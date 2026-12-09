#include "pr/net_sockets.h"
#include "pr/raw_array.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/net_peer.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestNetCApi(void);

namespace pr_impl {

namespace {

// Where a probe connects.
struct Target {
    PrStringView host;
    uint16_t port;
};

PrStatus openTcp(void* PR_NULLABLE context, PrNet* net, PrNetStreamFn event, void* eventContext,
        PrNetStream* PR_NULLABLE* PR_NONNULL out) {
    const Target* target = static_cast<const Target*>(context);
    PrNetConnectDesc desc{.host = target->host, .port = target->port, .event = event, .context = eventContext};
    return prNetConnect(net, &desc, out);
}

// The network and the peer of one test.
struct Fixture {
    PrNet* net;
    NetPeer peer;
};

bool open(Fixture* fixture) {
    if (!netPeerOpen(&fixture->peer)) {
        FAIL("the tests of lib/net need tools/harness/net_peer.py's servers: ./dev.sh test net");
        return false;
    }
    fixture->net = prNetSocketsCreate();
    return true;
}

void reset(Fixture* fixture) {
    prNetDestroy(fixture->net);
    netPeerReset(&fixture->peer);
}

// An echo server on a listener of the test's network, run on the loop: each connection that it accepts writes back what
// it reads, and finishes once its peer ends.
struct EchoServer {
    PrNet* net;
    PrNetListener* PR_NULLABLE listener = nullptr;
    PrStatus status = PrStatus_Ok;
    uint16_t port = 0;
    uint32_t accepted = 0;
    RawArray<PrNetStream*> streams;
};

void echoAll(PrNetStream* stream) {
    uint8_t bytes[4096];
    for (size_t got; (got = prNetStreamRead(stream, bytes, sizeof(bytes))) != 0;)
        prNetStreamWrite(stream, PrByteView{bytes, got});
}

void echoEvent(void* PR_NULLABLE, PrNetStream* stream, PrNetStreamEvent event) {
    if (event == PrNetStreamEvent_Readable)
        echoAll(stream);
    if (event == PrNetStreamEvent_End) {
        echoAll(stream);
        prNetStreamFinish(stream);
    }
}

void echoAccept(void* PR_NULLABLE context, PrNetListener*, PrNetStream* stream) {
    EchoServer* server = static_cast<EchoServer*>(context);
    ++server->accepted;
    server->streams.push(stream);
    prNetStreamSetEvent(stream, echoEvent, server);
    echoAll(stream);
}

// Starts the server listening on the loopback at `port`, or a port that the system chooses for zero, on the loop.
void echoListen(EchoServer* server, uint16_t port) {
    server->port = port;
    prNetPostBlocking(server->net, [](void* PR_NULLABLE context) {
        EchoServer* task = static_cast<EchoServer*>(context);
        PrNetListenDesc desc{.host = "127.0.0.1", .port = task->port, .accept = echoAccept, .context = task};
        task->status = prNetListen(task->net, &desc, &task->listener);
        if (task->listener != nullptr)
            task->port = prNetListenerPort(task->listener);
    }, server);
}

// Stops the server and closes its connections, on the loop.
void echoStop(EchoServer* server) {
    prNetPostBlocking(server->net, [](void* PR_NULLABLE context) {
        EchoServer* task = static_cast<EchoServer*>(context);
        prNetListenerDestroy(task->listener);
        task->listener = nullptr;
        for (PrNetStream* stream : task->streams)
            prNetStreamDestroy(stream);
        task->streams.reset();
    }, server);
}

void dropAccepted(void* PR_NULLABLE, PrNetListener*, PrNetStream* stream) {
    prNetStreamDestroy(stream);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("net: the public headers compile as C") {
    CHECK(prTestNetCApi() == 0);
}

TEST_CASE("net: a stream sends, finishes, and reads to the peer's end") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    Target target{"127.0.0.1", fixture.peer.tcpEcho};
    NetProbe probe{};
    NetProbeScript script{
        .open = openTcp,
        .context = &target,
        .payload = PrByteView{reinterpret_cast<const uint8_t*>("hello"), 5},
        .finish = true,
    };
    netProbeRun(&probe, fixture.net, &script);
    CHECK(probe.status == PrStatus_Ok);
    CHECK(netProbeReceived(&probe, "hello<eof:clean>"));
    REQUIRE(probe.events.count != 0);
    CHECK(probe.events.data[0] == PrNetStreamEvent_Open);
    CHECK(netProbeEventCount(&probe, PrNetStreamEvent_End) == 1);
    CHECK(netProbeEventCount(&probe, PrNetStreamEvent_Fail) == 0);
    CHECK(probe.error == PrNetError_None);
    netProbeReset(&probe);
    reset(&fixture);
}

TEST_CASE("net: a name that resolves to several addresses connects to the one that accepts") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    // The server listens on 127.0.0.1 alone, so a resolver that gives ::1 first is refused there.
    Target target{"localhost", fixture.peer.tcpEchoIpv4};
    NetProbe probe{};
    NetProbeScript script{
        .open = openTcp,
        .context = &target,
        .payload = PrByteView{reinterpret_cast<const uint8_t*>("x"), 1},
        .finish = true,
    };
    netProbeRun(&probe, fixture.net, &script);
    CHECK(netProbeReceived(&probe, "x<eof:clean>"));
    CHECK(probe.error == PrNetError_None);
    netProbeReset(&probe);
    reset(&fixture);
}

TEST_CASE("net: bytes beyond the buffers flow both ways") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    String payload;
    for (uint32_t i = 0; payload.count() < 3 * 1024 * 1024; ++i)
        formatTo(payload, "line {}\n", i);
    Target target{"127.0.0.1", fixture.peer.tcpEcho};
    NetProbe probe{};
    NetProbeScript script{.open = openTcp, .context = &target, .payload = prStringBytes(payload), .finish = true};
    netProbeRun(&probe, fixture.net, &script);
    CHECK(netProbeReceived(&probe, format("{}<eof:clean>", payload)));
    CHECK(netProbeEventCount(&probe, PrNetStreamEvent_Writable) >= 1);
    netProbeReset(&probe);
    reset(&fixture);
}

TEST_CASE("net: a refused connection fails") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    Target target{"127.0.0.1", fixture.peer.closed};
    NetProbe probe{};
    NetProbeScript script{.open = openTcp, .context = &target};
    netProbeRun(&probe, fixture.net, &script);
    CHECK(netProbeEventCount(&probe, PrNetStreamEvent_Open) == 0);
    CHECK(netProbeEventCount(&probe, PrNetStreamEvent_Fail) == 1);
    CHECK(probe.error == PrNetError_Refused);
    netProbeReset(&probe);
    reset(&fixture);
}

TEST_CASE("net: a name that does not resolve fails") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    // The .invalid domain never resolves (rfc 6761).
    Target target{"pr-net-test.invalid", 80};
    NetProbe probe{};
    NetProbeScript script{.open = openTcp, .context = &target};
    netProbeRun(&probe, fixture.net, &script);
    CHECK(netProbeEventCount(&probe, PrNetStreamEvent_Fail) == 1);
    CHECK(probe.error == PrNetError_NameNotResolved);
    netProbeReset(&probe);
    reset(&fixture);
}

TEST_CASE("net: a host that is neither a name nor an address is rejected") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    Target target{"two words", 80};
    NetProbe probe{};
    NetProbeScript script{.open = openTcp, .context = &target};
    netProbeRun(&probe, fixture.net, &script);
    CHECK(probe.status == PrStatus_InvalidData);
    netProbeReset(&probe);
    reset(&fixture);
}

TEST_CASE("net: a listener accepts connections on a port that the system chooses, and they carry bytes both ways") {
    PrNet* net = prNetSocketsCreate();
    EchoServer server{.net = net};
    echoListen(&server, 0);
    REQUIRE(server.status == PrStatus_Ok);
    CHECK(server.port != 0);

    Target target{"127.0.0.1", server.port};
    String payload;
    for (uint32_t i = 0; payload.count() < 1024 * 1024; ++i)
        formatTo(payload, "line {}\n", i);
    for (uint32_t i = 0; i < 2; ++i) {
        NetProbe probe{};
        NetProbeScript script{.open = openTcp, .context = &target, .payload = prStringBytes(payload), .finish = true};
        netProbeRun(&probe, net, &script);
        CHECK(probe.status == PrStatus_Ok);
        CHECK(netProbeReceived(&probe, payload));
        CHECK(netProbeEventCount(&probe, PrNetStreamEvent_End) == 1);
        CHECK(probe.error == PrNetError_None);
        netProbeReset(&probe);
    }
    CHECK(server.accepted == 2);
    echoStop(&server);
    prNetDestroy(net);
}

TEST_CASE("net: a listener refuses a host that is no numeric address, and a port that another listener holds") {
    PrNet* net = prNetSocketsCreate();
    EchoServer first{.net = net};
    echoListen(&first, 0);
    REQUIRE(first.status == PrStatus_Ok);
    struct Attempt {
        PrNet* net;
        uint16_t port;
        PrStatus named;
        PrStatus taken;
    };
    Attempt attempt{net, first.port, PrStatus_Ok, PrStatus_Ok};
    prNetPostBlocking(net, [](void* PR_NULLABLE context) {
        Attempt* task = static_cast<Attempt*>(context);
        PrNetListener* listener = nullptr;
        PrNetListenDesc named{.host = "localhost", .accept = dropAccepted};
        task->named = prNetListen(task->net, &named, &listener);
        PrNetListenDesc taken{.host = "127.0.0.1", .port = task->port, .accept = dropAccepted};
        task->taken = prNetListen(task->net, &taken, &listener);
        prNetListenerDestroy(listener);
    }, &attempt);
    CHECK(attempt.named == PrStatus_InvalidData);
    CHECK(attempt.taken == PrStatus_NotAllowed);
    echoStop(&first);
    prNetDestroy(net);
}
