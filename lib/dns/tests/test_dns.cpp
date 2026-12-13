// Tests DNS record parsers, and the DNS-over-HTTPS resolver against tools/harness/net_peer.py's server.

#include "pr/array.h"
#include "pr/callback.h"
#include "pr/dns.h"
#include "pr/dns_select.h"
#include "pr/http_select.h"
#include "pr/lock.h"
#include "pr/mem.h"
#include "pr/net_sockets.h"
#include "pr/string.h"
#include "pr/time.h"

#include "tools/harness/net_peer.h"

#include "tools/harness/test.h"

extern "C" int prTestDnsCApi(void);

namespace pr_impl {

namespace {

using namespace harness;
using namespace pr;

// An answer record, copied off the loop.
struct SeenRecord {
    String name;
    PrDnsType type;
    uint32_t ttl;
    Array<uint8_t> data;
};

// An answer, copied off the loop.
struct Seen {
    PrDnsError error;
    Array<SeenRecord> records;
};

// The peer's DNS-over-HTTPS server, and the answers to a test's queries.
struct Fixture {
    NetPeer peer{};
    PrNet* net = nullptr;
    PrHttp* http = nullptr;
    PrDnsResolver* resolver = nullptr;
    Array<PrDnsQuery*> queries;
    PrMutex mutex;
    PrCondition woken;
    Array<Seen> seen;

    Fixture() {
        prMutexInit(&mutex);
        prConditionInit(&woken);
    }

    bool open() {
        if (!netPeerOpen(&peer)) {
            FAIL("the tests of lib/dns need tools/harness/net_peer.py's servers: ./dev.sh test dns");
            return false;
        }
        net = prNetSocketsCreate();
        PrHttpDesc desc{.net = net};
        http = prHttpCreate(PrHttpBackend_Default, &desc);
        String url = format("http://127.0.0.1:{}/dns-query", peer.http);
        PrDnsResolverDesc resolverDesc{.net = net, .http = http, .url = url};
        resolver = prDnsResolverCreate(PrDnsResolverBackend_Https, &resolverDesc);
        return resolver != nullptr;
    }

    ~Fixture() {
        if (net != nullptr) {
            auto destroyOnLoop = [&] {
                for (PrDnsQuery* query : queries)
                    prDnsQueryDestroy(query);
                prDnsResolverDestroy(resolver);
                prHttpDestroy(http);
            };
            prNetPostBlocking(net, PR_SCOPED_CALLBACK(destroyOnLoop));
            prNetDestroy(net);
        }
        netPeerReset(&peer);
        prConditionReset(&woken);
        prMutexReset(&mutex);
    }

    static void onAnswer(void* PR_NULLABLE context, PrDnsQuery*, const PrDnsAnswer* answer) {
        Fixture* fixture = static_cast<Fixture*>(context);
        Seen copy{.error = answer->error};
        for (uint32_t i = 0; i < answer->recordCount; ++i) {
            const PrDnsRecord& record = answer->records[i];
            SeenRecord seen{record.name, record.type, record.ttl, {}};
            seen.data.append(record.data);
            copy.records.push(static_cast<SeenRecord&&>(seen));
        }
        Lock lock(&fixture->mutex);
        fixture->seen.push(static_cast<Seen&&>(copy));
        prConditionBroadcast(&fixture->woken);
    }

    // Queries the records of `type` at `name`, on the loop.
    void ask(PrStringView name, PrDnsType type) {
        auto create = [&] {
            PrDnsQueryDesc desc{.name = name, .type = type, .answer = onAnswer, .context = this};
            PrDnsQuery* query = nullptr;
            prDnsQueryCreate(resolver, &desc, &query);
            queries.push(query);
        };
        prNetPostBlocking(net, PR_SCOPED_CALLBACK(create));
    }

    // Waits until `count` answers have arrived, or until a timeout.
    bool waitFor(uint32_t count) {
        double deadline = prTimeMonotonicMilliseconds() + 10000;
        Lock lock(&mutex);
        while (seen.count() < count) {
            if (!prConditionWaitFor(&woken, &mutex, deadline - prTimeMonotonicMilliseconds()))
                return false;
        }
        return true;
    }
};

// Returns the text of a TXT record's data.
String txtOf(const uint8_t* PR_NULLABLE data, size_t size) {
    PrTextBuffer text{};
    String out = prDnsTxtAppend(PrByteView{data, size}, &text) ? String(prTextBufferView(&text)) : String("<not txt>");
    prTextBufferReset(&text);
    return out;
}

String txtOf(const Array<uint8_t>& data) {
    return txtOf(data.data(), data.count());
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a domain name has labels of 1 to 63 bytes, and at most 253 bytes") {
    CHECK(prDnsNameIsValid("example.com"));
    CHECK(prDnsNameIsValid("example.com."));
    CHECK(prDnsNameIsValid("_avatars-sec._tcp.example.com"));
    CHECK_FALSE(prDnsNameIsValid(""));
    CHECK_FALSE(prDnsNameIsValid("."));
    CHECK_FALSE(prDnsNameIsValid("a..b"));
    CHECK_FALSE(prDnsNameIsValid(".a"));
    String label;
    for (int i = 0; i < 64; ++i)
        label.append("a");
    CHECK_FALSE(prDnsNameIsValid(label));
    String longName;
    for (int i = 0; i < 64; ++i)
        longName.append("abc.");
    CHECK_FALSE(prDnsNameIsValid(longName));
}

TEST_CASE("a TXT record's strings are joined, and an SRV record's fields read") {
    const uint8_t txt[] = {3, 'v', '=', 'B', 2, ';', ' ', 0};
    CHECK(txtOf(txt, sizeof txt) == "v=B; ");
    const uint8_t cut[] = {5, 'a', 'b'};
    CHECK(txtOf(cut, sizeof cut) == "<not txt>");
    const uint8_t srv[] = {0, 10, 0, 5, 1, 187, 4, 'H', 'o', 's', 't', 2, 'i', 'o', 0};
    PrTextBuffer scratch{};
    PrDnsSrv read{};
    REQUIRE(prDnsSrvRead(PrByteView{srv, sizeof srv}, &scratch, &read));
    CHECK(read.priority == 10);
    CHECK(read.weight == 5);
    CHECK(read.port == 443);
    CHECK(read.target == "host.io");
    CHECK_FALSE(prDnsSrvRead(PrByteView{srv, 6}, &scratch, &read));
    prTextBufferReset(&scratch);
    CHECK(prDnsErrorName(PrDnsError_NoName) == "no such name");
}

TEST_CASE("a resolver over HTTPS answers with records, a CNAME's chain, and why a name has none") {
    Fixture f;
    REQUIRE(f.open());
    f.ask("default._bimi.example.com", PrDnsType_Txt);
    REQUIRE(f.waitFor(1));
    REQUIRE(f.seen[0].error == PrDnsError_None);
    REQUIRE(f.seen[0].records.count() == 1);
    CHECK(f.seen[0].records[0].name == "default._bimi.example.com");
    CHECK(f.seen[0].records[0].ttl == 3600);
    CHECK(txtOf(f.seen[0].records[0].data) == "v=BIMI1; l=https://example.com/logo.svg; a=;");

    f.ask("Alias.Example.com.", PrDnsType_Txt);
    REQUIRE(f.waitFor(2));
    REQUIRE(f.seen[1].records.count() == 2);
    CHECK(f.seen[1].records[0].type == PrDnsType_Cname);
    CHECK(f.seen[1].records[1].type == PrDnsType_Txt);

    // A record of another name, which a server may add, does not answer the question.
    f.ask("stray.example.com", PrDnsType_Txt);
    REQUIRE(f.waitFor(3));
    REQUIRE(f.seen[2].records.count() == 1);
    CHECK(f.seen[2].records[0].name == "stray.example.com");
    CHECK(txtOf(f.seen[2].records[0].data) == "mine");

    f.ask("_avatars-sec._tcp.example.com", PrDnsType_Srv);
    REQUIRE(f.waitFor(4));
    REQUIRE(f.seen[3].records.count() == 1);
    PrTextBuffer scratch{};
    PrDnsSrv srv{};
    REQUIRE(prDnsSrvRead(PrByteView{f.seen[3].records[0].data.data(), f.seen[3].records[0].data.count()}, &scratch, &srv));
    CHECK(srv.target == "avatars.example.com");
    CHECK(srv.port == 443);
    prTextBufferReset(&scratch);

    // The names in a record's data are expanded in full, whatever its type: here an MX record's exchange.
    f.ask("mail.example.com", PrDnsType(15));
    REQUIRE(f.waitFor(5));
    REQUIRE(f.seen[4].records.count() == 1);
    // The string's own terminator is the name's root label.
    const char mx[] = "\x00\x0a" "\x02" "mx" "\x04" "mail" "\x07" "example" "\x03" "com";
    const Array<uint8_t>& data = f.seen[4].records[0].data;
    CHECK(data.count() == sizeof mx);
    CHECK((data.count() == sizeof mx && prMemEquals(data.data(), mx, sizeof mx)));

    // A name in the zone with no records of the type, a name outside the zone, a failing server, and an unparseable
    // answer.
    f.ask("default._bimi.example.com", PrDnsType_Aaaa);
    f.ask("nothing.example.com", PrDnsType_Txt);
    f.ask("x.fail.example.com", PrDnsType_Txt);
    f.ask("x.garbled.example.com", PrDnsType_Txt);
    f.ask("a..b", PrDnsType_Txt);
    REQUIRE(f.waitFor(10));
    Array<PrDnsError> errors;
    for (uint32_t i = 5; i < 10; ++i)
        errors.push(f.seen[i].error);
    // The invalid name is answered first, immediately on the loop, and the rest in the order they were sent.
    CHECK(errors.contains(PrDnsError_InvalidName));
    CHECK(errors.contains(PrDnsError_NoName));
    CHECK(errors.contains(PrDnsError_Server));
    CHECK(errors.contains(PrDnsError_Malformed));
    CHECK(errors.contains(PrDnsError_None));
}

TEST_CASE("a query destroyed before its answer is never answered") {
    Fixture f;
    REQUIRE(f.open());
    auto abandon = [&] {
        PrDnsQueryDesc desc{
            .name = "default._bimi.example.com",
            .type = PrDnsType_Txt,
            .answer = Fixture::onAnswer,
            .context = &f,
        };
        PrDnsQuery* query = nullptr;
        prDnsQueryCreate(f.resolver, &desc, &query);
        prDnsQueryDestroy(query);
        desc.name = "a..b";
        prDnsQueryCreate(f.resolver, &desc, &query);
        prDnsQueryDestroy(query);
    };
    prNetPostBlocking(f.net, PR_SCOPED_CALLBACK(abandon));
    f.ask("default._bimi.example.com", PrDnsType_Txt);
    REQUIRE(f.waitFor(1));
    prThreadSleep(50);
    Lock lock(&f.mutex);
    CHECK(f.seen.count() == 1);
}

TEST_CASE("the POSIX resolver answers queries on several threads, and is destroyed without waiting for them") {
    PrNet* net = prNetSocketsCreate();
    PrDnsResolverDesc desc{.net = net};
    PrDnsResolver* resolver = prDnsResolverCreate(PrDnsResolverBackend_Posix, &desc);
    if (resolver == nullptr) {
        prNetDestroy(net);
        return;
    }
    // The number of answers, which the loop writes and the test reads on the loop.
    uint32_t answered = 0;
    auto ask = [&] {
        auto onAnswer = [](void* PR_NULLABLE context, PrDnsQuery* query, const PrDnsAnswer* answer) {
            CHECK(answer->error == PrDnsError_InvalidName);
            ++*static_cast<uint32_t*>(context);
            prDnsQueryDestroy(query);
        };
        PrDnsQueryDesc invalid{.name = "a..b", .type = PrDnsType_Txt, .answer = onAnswer, .context = &answered};
        for (uint32_t i = 0; i < 10; ++i) {
            PrDnsQuery* query = nullptr;
            prDnsQueryCreate(resolver, &invalid, &query);
        }
    };
    prNetPostBlocking(net, PR_SCOPED_CALLBACK(ask));
    double deadline = prTimeMonotonicMilliseconds() + 5000;
    uint32_t seen = 0;
    while (seen < 10 && prTimeMonotonicMilliseconds() < deadline) {
        auto check = [&] { seen = answered; };
        prNetPostBlocking(net, PR_SCOPED_CALLBACK(check));
    }
    CHECK(seen == 10);
    // Queries that their owner destroys before their answers, and then the resolver and the loop.
    auto abandon = [&] {
        PrDnsQueryDesc invalid{
            .name = "a..b",
            .type = PrDnsType_Txt,
            .answer = [](void* PR_NULLABLE, PrDnsQuery*, const PrDnsAnswer*) { FAIL("an abandoned query was answered"); },
        };
        for (uint32_t i = 0; i < 6; ++i) {
            PrDnsQuery* query = nullptr;
            prDnsQueryCreate(resolver, &invalid, &query);
            prDnsQueryDestroy(query);
        }
        prDnsResolverDestroy(resolver);
    };
    prNetPostBlocking(net, PR_SCOPED_CALLBACK(abandon));
    prNetDestroy(net);
}

TEST_CASE("the platform's resolver answers a name that is not a domain name later, on the loop") {
    PrNet* net = prNetSocketsCreate();
    PrDnsResolverDesc desc{.net = net};
    PrDnsResolver* resolver = prDnsResolverCreate(PrDnsResolverBackend_Default, &desc);
    REQUIRE(resolver != nullptr);
    // The answer, which the loop writes and the test reads on the loop.
    struct Answered {
        PrDnsError error = PrDnsError_None;
        bool arrived = false;
    } answered;
    bool duringCreate = true;
    auto ask = [&] {
        auto onAnswer = [](void* PR_NULLABLE context, PrDnsQuery* query, const PrDnsAnswer* answer) {
            Answered& state = *static_cast<Answered*>(context);
            state.error = answer->error;
            state.arrived = true;
            prDnsQueryDestroy(query);
        };
        PrDnsQueryDesc invalid{.name = "a..b", .type = PrDnsType_Txt, .answer = onAnswer, .context = &answered};
        PrDnsQuery* query = nullptr;
        prDnsQueryCreate(resolver, &invalid, &query);
        duringCreate = answered.arrived;
    };
    prNetPostBlocking(net, PR_SCOPED_CALLBACK(ask));
    double deadline = prTimeMonotonicMilliseconds() + 5000;
    bool arrived = false;
    while (!arrived && prTimeMonotonicMilliseconds() < deadline) {
        auto check = [&] { arrived = answered.arrived; };
        prNetPostBlocking(net, PR_SCOPED_CALLBACK(check));
    }
    CHECK_FALSE(duringCreate);
    CHECK(arrived);
    CHECK(answered.error == PrDnsError_InvalidName);
    auto destroy = [&] { prDnsResolverDestroy(resolver); };
    prNetPostBlocking(net, PR_SCOPED_CALLBACK(destroy));
    prNetDestroy(net);
}

TEST_CASE("dns's public headers compile as C") {
    CHECK(prTestDnsCApi() == 0);
}
