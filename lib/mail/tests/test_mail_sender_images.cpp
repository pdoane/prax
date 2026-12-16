// Tests sender images: when lookups run, what they ask the resolver and the fetcher, and what is cached.

#include "pr/alloc.h"
#include "pr/array.h"
#include "pr/dns_backend.h"
#include "pr/fetch_intercept.h"
#include "pr/mail_identity.h"
#include "pr/mail_sender_images.h"
#include "pr/net.h"
#include "pr/net_null.h"
#include "pr/raw_string.h"
#include "pr/storage_memory.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// Returns the cache key for sender `address`'s image of `kind`.
String keyOf(PrMailSenderImageKind kind, PrStringView address) {
    PrTextBuffer key{};
    prMailSenderImageKey(kind, address, &key);
    String out(prTextBufferView(&key));
    prTextBufferReset(&key);
    return out;
}

// Returns the cache state of sender `address`'s image of `kind`, and writes the image size to `*size`.
PrMailSenderImageState stateOf(PrStorage* cache, PrMailSenderImageKind kind, PrStringView address,
        uint64_t* PR_NULLABLE size = nullptr) {
    const PrBlobSource* bytes = nullptr;
    PrMailSenderImageState state = prMailSenderImageRead(cache, keyOf(kind, address), &bytes);
    if (size != nullptr)
        *size = bytes != nullptr ? prBlobSourceSize(bytes) : 0;
    prBlobSourceRelease(bytes);
    return state;
}

struct Fixture;

// The signature of a PNG file, which is all of one that a lookup needs to know it for an image.
constexpr PrStringView kPng = "\x89PNG\r\n\x1a\n";

// A query to the test's resolver, which waits until the test answers it.
struct FakeQuery {
    PrDnsQuery base;
    Fixture* fixture;
    PrRawString name;
    PrDnsAnswerFn answer;
    void* PR_NULLABLE context;
};

struct FakeResolver {
    PrDnsResolver base;
    Fixture* fixture;
};

void destroyQuery(PrDnsQuery* base);

// Sender image lookups over a resolver and a fetcher whose requests wait until the test answers them, on a null network
// whose clock the test moves, with a random number that the test controls.
struct Fixture {
    PrNet* net = prNetNullCreate(manualClock());
    PrStorage* cache = prStorageMemoryCreate(1 << 20, PrStorageEviction_LeastRecentlyUsed, manualClock());
    FakeResolver resolver{};
    PrFetchNetwork* fetcher = nullptr;
    PrMailSenderImages* images = nullptr;
    double dice = 0.5;
    uint32_t changes = 0;
    uint32_t waiting = 0;
    uint32_t running = 0;
    Array<FakeQuery*> queries;
    Array<PrFetchInterceptRequest*> requests;

    Fixture() {
        resolver.fixture = this;
        resolver.base.destroyFn = [](PrDnsResolver*) {};
        resolver.base.queryCreateFn = [](PrDnsResolver* base, const PrDnsQueryDesc* desc, PrDnsQuery** out) {
            Fixture* f = reinterpret_cast<FakeResolver*>(base)->fixture;
            FakeQuery* query = allocZeroed<FakeQuery>();
            *query = FakeQuery{
                .base = {.destroyFn = destroyQuery},
                .fixture = f,
                .name = prRawStringCopy(desc->name),
                .answer = desc->answer,
                .context = desc->context,
            };
            f->queries.push(query);
            *out = &query->base;
        };
        PrFetchInterceptDesc intercept{
            .net = net,
            .request = [](void* PR_NULLABLE context, PrFetchInterceptRequest* request) {
                static_cast<Fixture*>(context)->requests.push(request);
            },
            .context = this,
        };
        fetcher = prFetchInterceptCreate(&intercept);
        PrMailSenderImagesDesc desc{
            .cache = cache,
            .resolver = &resolver.base,
            .fetcher = fetcher,
            .random = [](void* PR_NULLABLE context) { return static_cast<Fixture*>(context)->dice; },
            .randomContext = this,
            .changed = [](void* PR_NULLABLE context) { ++static_cast<Fixture*>(context)->changes; },
            .changedContext = this,
            .progress = [](void* PR_NULLABLE context, uint32_t queued, uint32_t looking) {
                static_cast<Fixture*>(context)->waiting = queued;
                static_cast<Fixture*>(context)->running = looking;
            },
            .progressContext = this,
        };
        images = prMailSenderImagesCreate(&desc);
    }
    ~Fixture() {
        prMailSenderImagesDestroy(images);
        for (PrFetchInterceptRequest* request : requests)
            prFetchInterceptRequestFail(request, PrNetError_Refused);
        prNetNullRun(net);
        prFetchNetworkDestroy(fetcher);
        prStorageDestroy(cache);
        prNetDestroy(net);
    }

    // Answers the first pending query with `error` and no records, which removes it.
    void fail(PrDnsError error) {
        answer(nullptr, 0, error);
    }

    // Answers the first pending query with `record` as its one TXT record, which removes it.
    void answer(PrStringView record) {
        answer(&record, 1, PrDnsError_None);
    }

    // Answers the first pending query, which removes it: with each of the `count` `records` as a TXT record, and
    // `error`.
    void answer(const PrStringView* PR_NULLABLE records, uint32_t count, PrDnsError error) {
        REQUIRE(!queries.isEmpty());
        FakeQuery* query = queries[0];
        Array<Array<uint8_t>> datas;
        Array<PrDnsRecord> answers;
        for (uint32_t i = 0; i < count; ++i) {
            PrStringView record = records[i];
            Array<uint8_t> data;
            data.push(uint8_t(record.size));
            data.append(prStringBytes(record));
            datas.push(static_cast<Array<uint8_t>&&>(data));
        }
        for (const Array<uint8_t>& data : datas)
            answers.push(PrDnsRecord{
                .name = prRawStringView(&query->name),
                .type = PrDnsType_Txt,
                .data = {data.data(), data.count()},
            });
        PrDnsAnswer answer{.error = error, .records = answers.data(), .recordCount = answers.count()};
        query->answer(query->context, &query->base, &answer);
        prNetNullRun(net);
    }

    // Runs the queued lookups now, and the loop that delivers their requests.
    void runBatch() {
        prMailSenderImagesRunBatch(images);
        prNetNullRun(net);
    }

    // Returns the name of pending query `index`.
    String nameOf(uint32_t index) {
        REQUIRE(index < queries.count());
        return String(prRawStringView(&queries[index]->name));
    }

    // Returns the URL of pending request `index`.
    String urlOf(uint32_t index) {
        REQUIRE(index < requests.count());
        return String(requests[index]->desc.url);
    }

    // Answers the first pending fetch with `status` and `body`, or fails it if `status` is zero, and removes it.
    void respond(uint16_t status, PrStringView body = {}) {
        REQUIRE(!requests.isEmpty());
        PrFetchInterceptRequest* request = requests[0];
        requests.erase(0);
        if (status == 0) {
            prFetchInterceptRequestFail(request, PrNetError_Refused);
        } else {
            PrFetchInterceptResponse response{.status = status, .body = prStringBytes(body)};
            prFetchInterceptRequestRespond(request, &response);
        }
        prNetNullRun(net);
    }
};

void destroyQuery(PrDnsQuery* base) {
    FakeQuery* query = reinterpret_cast<FakeQuery*>(base);
    query->fixture->queries.removeFirst(query);
    prRawStringReset(&query->name);
    prMemoryFree(query);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("mail sender images");

TEST_CASE("a sender is looked up in a batch at a random time in its window, and never as they are wanted") {
    Fixture f;
    f.dice = 0.25;
    PrMailSenderImageKindFlags both = PrMailSenderImageKindFlag_Photo | PrMailSenderImageKindFlag_Logo;
    prMailSenderImagesWant(f.images, "Ann@Example.com", both);
    prMailSenderImagesWant(f.images, "ann@example.com", both);
    // Its photo and logo lookups wait until the batch, a quarter of the way into its window.
    CHECK(f.waiting == 2);
    CHECK(f.running == 0);
    double at =
        double(kPrMailSenderBatchEarliest) + 0.25 * double(kPrMailSenderBatchLatest - kPrMailSenderBatchEarliest);
    prNetNullAdvance(f.net, at - 1000);
    CHECK(f.queries.isEmpty());
    CHECK(f.requests.isEmpty());
    prNetNullAdvance(f.net, 1000);
    CHECK(f.waiting == 0);
    CHECK(f.running == 2);
    // One photo and one logo lookup, even though the sender was queued twice. The photo is fetched as an image, with no
    // credentials and no referrer.
    REQUIRE(f.requests.count() == 1);
    PrTextBuffer gravatar = {};
    prMailGravatarUrl("ann@example.com", 128, &gravatar);
    CHECK(f.urlOf(0) == prTextBufferView(&gravatar));
    prTextBufferReset(&gravatar);
    CHECK(f.requests[0]->desc.destination == PrFetchDestination_Image);
    CHECK(f.requests[0]->desc.credentials == PrFetchCredentials_Omit);
    CHECK(f.requests[0]->desc.referrer.isEmpty());
    // The logo is looked up only for a domain that enforces its DMARC policy, and then by its BIMI record.
    REQUIRE(f.queries.count() == 1);
    CHECK(f.nameOf(0) == "_dmarc.example.com");

    f.respond(200, kPng);
    f.answer("v=DMARC1; p=reject");
    REQUIRE(f.queries.count() == 1);
    CHECK(f.nameOf(0) == "default._bimi.example.com");
    f.answer("v=BIMI1; l=https://example.com/logo.svg; a=;");
    REQUIRE(f.requests.count() == 1);
    CHECK(f.urlOf(0) == "https://example.com/logo.svg");
    f.respond(200, "<svg/>");
    CHECK(f.changes == 2);
    CHECK(f.running == 0);
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Photo, "ANN@example.com") == PrMailSenderImageState_Present);
    uint64_t size = 0;
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Logo, "bob@Example.com", &size) == PrMailSenderImageState_Present);
    CHECK(size == 6);

    // A cached result is not looked up again until it expires.
    prMailSenderImagesWant(f.images, "ann@example.com", both);
    CHECK(f.waiting == 0);
    PrStringView photo = kPng;
    prStorageWrite(f.cache, keyOf(PrMailSenderImageKind_Photo, "ann@example.com"), prStringBytes(photo),
        PrTimeSystem{1});
    prMailSenderImagesWant(f.images, "ann@example.com", PrMailSenderImageKindFlag_Photo);
    CHECK(f.waiting == 1);
}

TEST_CASE("a sender without images is cached as such, and a lookup that fails or is too large is tried again") {
    Fixture f;
    PrMailSenderImageKindFlags both = PrMailSenderImageKindFlag_Photo | PrMailSenderImageKindFlag_Logo;
    prMailSenderImagesWant(f.images, "carol@mail.example.org", both);
    f.runBatch();
    f.respond(404);
    // The domain has no DMARC record, so the organizational domain's covers it, by its policy for subdomains.
    f.answer("v=spf1 -all");
    REQUIRE(f.queries.count() == 1);
    CHECK(f.nameOf(0) == "_dmarc.example.org");
    f.answer("v=DMARC1; p=none; sp=quarantine");
    // The domain has no BIMI record either, so the organizational domain's record is queried, which declares no logo.
    REQUIRE(f.queries.count() == 1);
    CHECK(f.nameOf(0) == "default._bimi.mail.example.org");
    f.answer("v=spf1 -all");
    REQUIRE(f.queries.count() == 1);
    CHECK(f.nameOf(0) == "default._bimi.example.org");
    f.answer("v=BIMI1; l=");
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Photo, "carol@mail.example.org") == PrMailSenderImageState_Absent);
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Logo, "carol@mail.example.org") == PrMailSenderImageState_Absent);

    // A failed query and a failed fetch cache nothing, and the sender is queued again.
    prMailSenderImagesWant(f.images, "dave@example.net", both);
    f.runBatch();
    f.respond(0);
    f.fail(PrDnsError_Network);
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Photo, "dave@example.net") == PrMailSenderImageState_Unknown);
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Logo, "dave@example.net") == PrMailSenderImageState_Unknown);
    prMailSenderImagesWant(f.images, "dave@example.net", both);
    f.runBatch();
    CHECK(f.requests.count() == 1);
    CHECK(f.queries.count() == 1);

    // A logo larger than BIMI allows is no logo, so the sender has none, which is cached. Its location is fetched as
    // the record names it, never as a redirect would name another.
    f.respond(404);
    f.answer("v=DMARC1; p=quarantine");
    f.answer("v=BIMI1; l=https://example.net/logo.svg");
    REQUIRE(!f.requests.isEmpty());
    CHECK(f.requests[0]->desc.redirect == PrFetchRedirect_Manual);
    String large("<svg/>");
    while (large.view().size <= 32 * 1024)
        large.append(large.view());
    f.respond(200, large);
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Logo, "dave@example.net") == PrMailSenderImageState_Absent);
    CHECK(f.running == 0);

    // A refusal decides the answer without its body: a definite one caches none, and a server's failure nothing.
    prMailSenderImagesWant(f.images, "erin@example.com", PrMailSenderImageKindFlag_Photo);
    f.runBatch();
    f.respond(503, large);
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Photo, "erin@example.com") == PrMailSenderImageState_Unknown);
    prMailSenderImagesWant(f.images, "erin@example.com", PrMailSenderImageKindFlag_Photo);
    f.runBatch();
    f.respond(404, large);
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Photo, "erin@example.com") == PrMailSenderImageState_Absent);
    CHECK(f.running == 0);
}

TEST_CASE("a lookup caches no image for an answer that says so, and nothing for a server busy or limiting it") {
    Fixture f;
    PrMailSenderImageKindFlags both = PrMailSenderImageKindFlag_Photo | PrMailSenderImageKindFlag_Logo;
    // A photo service that limits its requests, and a name that is no domain, which has no record.
    prMailSenderImagesWant(f.images, "ann@[192.0.2.1]", both);
    f.runBatch();
    f.respond(429);
    f.fail(PrDnsError_InvalidName);
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Photo, "ann@[192.0.2.1]") == PrMailSenderImageState_Unknown);
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Logo, "ann@[192.0.2.1]") == PrMailSenderImageState_Absent);
    // A photo that is a web page, and a logo that is a PNG, are no images of their kinds.
    prMailSenderImagesWant(f.images, "bob@example.com", both);
    f.runBatch();
    f.respond(200, "<html>not found</html>");
    f.answer("v=DMARC1; p=reject");
    f.answer("v=BIMI1; l=https://example.com/logo.svg");
    f.respond(200, kPng);
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Photo, "bob@example.com") == PrMailSenderImageState_Absent);
    CHECK(stateOf(f.cache, PrMailSenderImageKind_Logo, "bob@example.com") == PrMailSenderImageState_Absent);
}

TEST_CASE("a logo is shown only for a domain that enforces DMARC on all of its mail, from a public address") {
    Fixture f;
    // Each of these senders has none: a domain that asks nothing of mail that fails DMARC, one that asks it of some of
    // it only, and one without a DMARC record, whose BIMI record is never read.
    const PrStringView kPolicies[] = {"v=DMARC1; p=none", "v=DMARC1; p=reject; pct=50", "v=spf1 -all"};
    for (PrStringView policy : kPolicies) {
        CAPTURE(policy);
        prMailSenderImagesWant(f.images, "ann@example.com", PrMailSenderImageKindFlag_Logo);
        f.runBatch();
        REQUIRE(f.queries.count() == 1);
        f.answer(policy);
        // A domain with no record of its own and no organizational domain of its own has nothing more to ask.
        CHECK(f.queries.isEmpty());
        CHECK(stateOf(f.cache, PrMailSenderImageKind_Logo, "ann@example.com") == PrMailSenderImageState_Absent);
        prStorageRemove(f.cache, keyOf(PrMailSenderImageKind_Logo, "ann@example.com"));
    }
    // A logo at an address of the user's own network, or at a name of none, is never asked for.
    const PrStringView kLocations[] = {
        "v=BIMI1; l=https://192.168.1.1/logo.svg",
        "v=BIMI1; l=https://[::1]/logo.svg",
        "v=BIMI1; l=https://localhost/logo.svg",
    };
    for (PrStringView location : kLocations) {
        CAPTURE(location);
        prMailSenderImagesWant(f.images, "bob@example.com", PrMailSenderImageKindFlag_Logo);
        f.runBatch();
        f.answer("v=DMARC1; p=reject");
        f.answer(location);
        CHECK(f.requests.isEmpty());
        CHECK(stateOf(f.cache, PrMailSenderImageKind_Logo, "bob@example.com") == PrMailSenderImageState_Absent);
        prStorageRemove(f.cache, keyOf(PrMailSenderImageKind_Logo, "bob@example.com"));
    }
    // A logo whose location redirects, or refuses it, has none, which is cached rather than asked for again.
    const uint16_t kStatuses[] = {302, 403};
    for (uint16_t status : kStatuses) {
        CAPTURE(status);
        prMailSenderImagesWant(f.images, "carol@example.com", PrMailSenderImageKindFlag_Logo);
        f.runBatch();
        f.answer("v=DMARC1; p=reject");
        f.answer("v=BIMI1; l=https://example.com/logo.svg");
        f.respond(status);
        CHECK(stateOf(f.cache, PrMailSenderImageKind_Logo, "carol@example.com") == PrMailSenderImageState_Absent);
        prStorageRemove(f.cache, keyOf(PrMailSenderImageKind_Logo, "carol@example.com"));
    }
}

TEST_CASE("a kind that the user turns off is dropped from the queue before the batch runs, and not queued again") {
    Fixture f;
    prMailSenderImagesWant(f.images, "ann@example.com",
        PrMailSenderImageKindFlag_Photo | PrMailSenderImageKindFlag_Logo);
    CHECK(f.waiting == 2);
    prMailSenderImagesAllow(f.images, PrMailSenderImageKindFlag_Logo);
    CHECK(f.waiting == 1);
    prMailSenderImagesWant(f.images, "bob@example.com", PrMailSenderImageKindFlag_Photo);
    CHECK(f.waiting == 1);
    prNetNullAdvance(f.net, double(kPrMailSenderBatchLatest));
    // Only the logo is looked up, by its domain's DMARC record; no photo is fetched.
    CHECK(f.requests.isEmpty());
    CHECK(f.queries.count() == 1);
    // Turning every kind off leaves no batch to run.
    prMailSenderImagesWant(f.images, "carol@example.org", PrMailSenderImageKindFlag_Logo);
    prMailSenderImagesAllow(f.images, 0);
    CHECK(f.waiting == 0);
    prNetNullAdvance(f.net, double(kPrMailSenderBatchLatest));
    CHECK(f.queries.count() == 1);
}

TEST_CASE("lookups that are running when the images are destroyed are abandoned") {
    Fixture f;
    prMailSenderImagesWant(f.images, "erin@example.com", 0);
    CHECK(f.waiting == 0);
    prMailSenderImagesWant(f.images, "erin@example.com",
        PrMailSenderImageKindFlag_Photo | PrMailSenderImageKindFlag_Logo);
    f.runBatch();
    CHECK(f.requests.count() == 1);
    CHECK(f.queries.count() == 1);
    prMailSenderImagesDestroy(f.images);
    f.images = nullptr;
    CHECK(f.queries.isEmpty());
    // The fetch's request is still answered, and its answer goes nowhere.
    f.respond(200, kPng);
    CHECK(f.changes == 0);
}
