#include "pr/atomic.h"
#include "pr/net_null.h"
#include "pr/net_sockets.h"
#include "pr/raw_array.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"
#include "pr/time.h"

#include "tools/harness/harness_clock.h"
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
    fixture->net = prNetSocketsCreate(manualClock());
    return true;
}

void reset(Fixture* fixture) {
    prNetDestroy(fixture->net);
    netPeerReset(&fixture->peer);
}

// Opens the fixture for a test that finishes sending and then reads the echo to its end. Returns false where the peer's
// tunnel cannot carry that (NetPeer).
bool openHalfClosing(Fixture* fixture) {
    if (!open(fixture))
        return false;
    if (!fixture->peer.tunneled)
        return true;
    MESSAGE("the peer is behind a tunnel that carries no half-closed connection");
    reset(fixture);
    return false;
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

// Returns `text` parsed and formatted again, "<public>" or "<local>" after it by prNetAddressIsPublic, or "<none>" if
// it does not parse.
String reformatted(PrStringView text) {
    PrNetAddress address;
    if (!prNetAddressParse(text, &address))
        return "<none>";
    PrTextBuffer out{};
    prNetAddressFormat(&address, &out);
    String result = format("{} {}", prTextBufferView(&out), prNetAddressIsPublic(&address) ? "<public>" : "<local>");
    prTextBufferReset(&out);
    return result;
}

// The result of one resolution, which the loop writes before it opens `done`.
struct Resolved {
    PrNet* net;
    String host;
    PrNetResolution* PR_NULLABLE resolution;
    PrNetError error;
    String addresses;               // each as prNetAddressFormat writes it, after a space
    Atomic<uint32_t> done;
};

void resolvedEvent(void* PR_NULLABLE context, PrNetError error, const PrNetAddress* PR_NULLABLE addresses, uint32_t count) {
    Resolved& r = *static_cast<Resolved*>(context);
    r.error = error;
    for (uint32_t i = 0; i < count; ++i) {
        PrTextBuffer out{};
        prNetAddressFormat(&addresses[i], &out);
        r.addresses.append(format(" {}", prTextBufferView(&out)));
        prTextBufferReset(&out);
    }
    prNetResolutionDestroy(r.resolution);
    r.resolution = nullptr;
    r.done.store(1);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("net: the public headers compile as C") {
    CHECK(prTestNetCApi() == 0);
}

TEST_CASE("net: a timer fires on the loop once its time has passed") {
    struct Fired {
        PrNet* net;
        const PrClock* clock;
        PrNetTimer* timer = nullptr;
        PrClockTime at{};
        uint32_t count = 0;
    };
    TestClock clock;
    PrNet* net = prNetSocketsCreate(clock.get());
    Fired fired{.net = net, .clock = clock.get()};
    prNetPostBlocking(net, [](void* PR_NULLABLE context) {
        Fired& f = *static_cast<Fired*>(context);
        f.timer = prNetTimerCreate(f.net, [](void* PR_NULLABLE context) {
            Fired& f = *static_cast<Fired*>(context);
            f.at = prClockNow(f.clock);
            ++f.count;
        }, &f);
        prNetTimerSet(f.timer, 50);
    }, &fired);
    // The loop runs the timers that are due after each turn's tasks, so a second task follows any timer that the first
    // made due.
    auto advance = [&](double milliseconds) {
        prClockManualAdvance(clock.get(), milliseconds);
        prNetClockMoved(net);
        prNetPostBlocking(net, [](void* PR_NULLABLE) {}, nullptr);
        prNetPostBlocking(net, [](void* PR_NULLABLE) {}, nullptr);
    };
    advance(49);
    CHECK(fired.count == 0);
    advance(1);
    CHECK(fired.count == 1);
    CHECK(fired.at == clock.at(kTestMilliseconds + 50));
    advance(1000);
    CHECK(fired.count == 1);
    prNetPostBlocking(net, [](void* PR_NULLABLE context) {
        prNetTimerDestroy(static_cast<Fired*>(context)->timer);
    }, &fired);
    prNetDestroy(net);
}

TEST_CASE("net: a stream sends, finishes, and reads to the peer's end") {
    Fixture fixture{};
    if (!openHalfClosing(&fixture))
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
    if (!openHalfClosing(&fixture))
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
    if (!openHalfClosing(&fixture))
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

TEST_CASE("net: addresses parse and format as RFC 4291 and RFC 5952 write them") {
    CHECK(reformatted("192.0.2.1") == "192.0.2.1 <local>");
    CHECK(reformatted("2001:DB8:0:0:0:0:0:1") == "2001:db8::1 <local>");
    CHECK(reformatted("2001:db8:0:1:1:1:1:1") == "2001:db8:0:1:1:1:1:1 <local>");
    CHECK(reformatted("2001:db8:0:0:1:0:0:1") == "2001:db8::1:0:0:1 <local>");
    CHECK(reformatted("::") == ":: <local>");
    CHECK(reformatted("::ffff:8.8.8.8") == "::ffff:808:808 <public>");
    const char* const kInvalid[] = {
        "", "1.2.3", "1.2.3.4.5", "256.1.1.1", "01.2.3.4", "1::2::3", ":1::2",
        "1:2:3:4:5:6:7:8:9", "1:2:3:4:5:6:7", "12345::", "[::1]", "example.com",
    };
    for (const char* text : kInvalid)
        CHECK_MESSAGE(reformatted(text) == "<none>", text);
}

TEST_CASE("net: an address is public unless a special-purpose block holds it") {
    const char* const kPublic[] = {
        "8.8.8.8", "1.1.1.1", "2607:f8b0::1", "2001:4860::8888", "::ffff:1.1.1.1",
        "64:ff9b::1.1.1.1", "2002:808:808::1",
    };
    for (const char* text : kPublic)
        CHECK_MESSAGE(prStringEndsWith(reformatted(text), "<public>"), text);
    const char* const kLocal[] = {
        "0.0.0.0", "10.1.2.3", "100.64.0.1", "127.0.0.1", "169.254.169.254", "172.16.0.1",
        "172.31.255.255", "192.168.1.1", "198.18.0.1", "224.0.0.1", "255.255.255.255", "::", "::1", "fc00::1", "fd12::1",
        "fe80::1", "ff02::1", "::ffff:127.0.0.1", "::ffff:10.0.0.1", "64:ff9b::10.0.0.1", "2002:a00:1::1", "2001::1",
        "2001:db8::1",
    };
    for (const char* text : kLocal)
        CHECK_MESSAGE(prStringEndsWith(reformatted(text), "<local>"), text);
}

TEST_CASE("net: a name resolves to its addresses, and one that does not resolve to none") {
    PrNet* net = prNetSocketsCreate(manualClock());
    const char* const kHosts[] = {"127.0.0.1", "localhost", "pr-net-test.invalid"};
    for (const char* host : kHosts) {
        Resolved r{.net = net, .host = host};
        prNetPostBlocking(net, [](void* PR_NULLABLE context) {
            Resolved& r = *static_cast<Resolved*>(context);
            REQUIRE(prNetResolve(r.net, r.host, resolvedEvent, &r, &r.resolution) == PrStatus_Ok);
        }, &r);
        for (uint32_t i = 0; i < 1000 && r.done.load() == 0; ++i)
            prThreadSleep(10);
        REQUIRE(r.done.load() == 1);
        if (r.host == "pr-net-test.invalid") {
            CHECK(r.error == PrNetError_NameNotResolved);
            CHECK(r.addresses.isEmpty());
        } else {
            CHECK(r.error == PrNetError_None);
            CHECK(prStringContains(r.addresses, "127.0.0.1"));
        }
    }
    prNetDestroy(net);
    // The null network resolves an address to itself, and a name to nothing.
    PrNet* null = prNetNullCreate(manualClock());
    Resolved address{.net = null};
    REQUIRE(prNetResolve(null, "::1", resolvedEvent, &address, &address.resolution) == PrStatus_Ok);
    CHECK(address.done.load() == 0);
    prNetNullRun(null);
    CHECK(address.addresses == " ::1");
    Resolved name{.net = null};
    REQUIRE(prNetResolve(null, "example.com", resolvedEvent, &name, &name.resolution) == PrStatus_Ok);
    prNetNullRun(null);
    CHECK(name.error == PrNetError_NameNotResolved);
    // A resolution destroyed before its result arrives hears nothing.
    Resolved abandoned{.net = null};
    REQUIRE(prNetResolve(null, "::1", resolvedEvent, &abandoned, &abandoned.resolution) == PrStatus_Ok);
    prNetResolutionDestroy(abandoned.resolution);
    prNetNullRun(null);
    CHECK(abandoned.done.load() == 0);
    prNetDestroy(null);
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
    PrNet* net = prNetSocketsCreate(manualClock());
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
    PrNet* net = prNetSocketsCreate(manualClock());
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
