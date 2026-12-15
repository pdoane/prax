#include "pr/array.h"
#include "pr/compress_select.h"
#include "pr/fetch.h"
#include "pr/fetch_load.h"
#include "pr/fetch_select.h"
#include "pr/file.h"
#include "pr/http.h"
#include "pr/http_select.h"
#include "pr/net_null.h"
#include "pr/net_sockets.h"
#include "pr/storage_disk.h"
#include "pr/storage_memory.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/task_builtin.h"
#include "pr/thread.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/net_peer.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestFetchCApi(void);

namespace pr_impl {

using namespace pr;

namespace {

// The network, the peer and the fetcher of one test, over HTTP without TLS.
struct Fixture {
    PrNet* net;
    PrHttp* http;
    PrCompressCodecSet* compress;
    PrStorage* PR_NULLABLE cache;
    PrFetchNetwork* fetcher;
    NetPeer peer;
};

// Opens the fixture, whose fetcher caches in `cache` if it is given, which the fixture then owns.
bool open(Fixture* fixture, PrStorage* PR_NULLABLE cache = nullptr) {
    if (!netPeerOpen(&fixture->peer)) {
        FAIL("the tests of lib/fetch need tools/harness/net_peer.py's servers: ./dev.sh test fetch");
        return false;
    }
    fixture->net = prNetSocketsCreate(manualClock());
    PrHttpDesc http{.net = fixture->net};
    fixture->http = prHttpCreate(PrHttpBackend_Default, &http);
    fixture->compress = prCompressCodecSetCreateDefault();
    fixture->cache = cache;
    PrFetchNetworkDesc desc{
        .net = fixture->net,
        .http = fixture->http,
        .compress = fixture->compress,
        .cache = cache,
        .userAgent = "Prax tests",
    };
    fixture->fetcher = prFetchNetworkCreate(PrFetchNetworkBackend_Default, &desc);
    return true;
}

void closeOnLoop(void* PR_NULLABLE context) {
    Fixture* fixture = static_cast<Fixture*>(context);
    prFetchNetworkDestroy(fixture->fetcher);
    prHttpDestroy(fixture->http);
}

void reset(Fixture* fixture) {
    prNetPostBlocking(fixture->net, closeOnLoop, fixture);
    prNetDestroy(fixture->net);
    prCompressCodecSetDestroy(fixture->compress);
    prStorageDestroy(fixture->cache);
    netPeerReset(&fixture->peer);
}

// One fetch run from a test's thread, and what it received, which the loop writes before it opens `done`. A test sets
// the request's mode, credentials, origin and referrer before it runs the probe.
struct Probe {
    PrFetchNetwork* fetcher;
    String url;
    String method;
    Array<PrFetchHeader> headers;
    PrFetchRedirect redirect;
    PrFetchMode mode;
    PrFetchCredentials credentials;
    String origin;
    String referrer;
    PrFetchReferrerPolicy referrerPolicy;
    PrFetchEmbedderPolicy embedderPolicy;
    PrFetch* PR_NULLABLE fetch;
    PrStatus created;
    NetLatch done;
    Array<PrFetchEvent> events;
    uint16_t status;
    PrFetchResponseType responseType;
    PrFetchTiming timing;
    String responseUrl;
    String type;
    String received;
    PrNetError error;
};

void probeEvent(void* PR_NULLABLE context, PrFetch* fetch, PrFetchEvent event) {
    Probe* probe = static_cast<Probe*>(context);
    probe->events.push(event);
    if (event == PrFetchEvent_Response) {
        probe->status = prFetchStatus(fetch);
        probe->responseType = prFetchResponseType(fetch);
        PrStringView url = prFetchUrl(fetch);
        probe->responseUrl.assign(url);
        probe->type = String::adopt(prFetchHeaderCombined(fetch, "content-type"));
    }
    uint8_t chunk[4096];
    for (size_t got = prFetchRead(fetch, chunk, sizeof(chunk)); got != 0; got =
            prFetchRead(fetch, chunk, sizeof(chunk)))
        probe->received.append(PrStringView(reinterpret_cast<const char*>(chunk), got));
    if (event == PrFetchEvent_End || event == PrFetchEvent_Fail) {
        probe->error = prFetchError(fetch);
        probe->timing = prFetchTiming(fetch);
        prFetchDestroy(fetch);
        probe->fetch = nullptr;
        netLatchOpen(&probe->done);
    }
}

void startProbe(void* PR_NULLABLE context) {
    Probe* probe = static_cast<Probe*>(context);
    PrFetchRequestDesc desc{
        .url = probe->url,
        .method = probe->method.isEmpty() ? PrStringView{} : PrStringView(probe->method),
        .headers = probe->headers.data(),
        .headerCount = probe->headers.count(),
        .mode = probe->mode,
        .credentials = probe->credentials,
        .redirect = probe->redirect,
        .origin = probe->origin.isEmpty() ? PrStringView{} : PrStringView(probe->origin),
        .referrer = probe->referrer.isEmpty() ? PrStringView{} : PrStringView(probe->referrer),
        .referrerPolicy = probe->referrerPolicy,
        .embedderPolicy = probe->embedderPolicy,
    };
    probe->created = prFetchCreate(probe->fetcher, &desc, probeEvent, probe, &probe->fetch);
    if (probe->created != PrStatus_Ok)
        netLatchOpen(&probe->done);
}

// Fetches `url` with `method` and `redirect`, and waits until the fetch ends or fails.
void run(Fixture* fixture, Probe* probe, PrStringView url, PrFetchRedirect redirect = PrFetchRedirect_Follow,
        PrStringView method = "") {
    probe->fetcher = fixture->fetcher;
    probe->url = url;
    probe->method = method;
    probe->redirect = redirect;
    netLatchInit(&probe->done);
    prNetPost(fixture->net, startProbe, probe);
    netLatchWait(&probe->done);
    netLatchReset(&probe->done);
}

String urlOf(const Fixture& fixture, PrStringView path) {
    return format("http://localhost:{}{}", fixture.peer.http, path);
}

// The peer's origin as the tests' requests name it, and a URL on the same server at another origin, by its address.
String originOf(const Fixture& fixture) {
    return format("http://localhost:{}", fixture.peer.http);
}

String otherUrlOf(const Fixture& fixture, PrStringView path) {
    return format("http://127.0.0.1:{}{}", fixture.peer.http, path);
}

// Fetches `url` with a fetcher of `net`, a network that the test runs, and runs the network until the fetch ends.
void runOn(PrNet* net, PrFetchNetwork* fetcher, Probe* probe, PrStringView url) {
    probe->fetcher = fetcher;
    probe->url = url;
    startProbe(probe);
    prNetNullRun(net);
}

// A task that the loop posts to the owner.
struct OwnerTask {
    PrFetchTaskFn fn;
    void* PR_NULLABLE context;
};

// The owner's queue of a test's loads: the tasks that the loop posts, which the test's thread runs.
struct OwnerQueue {
    PrMutex mutex;
    PrCondition posted;
    Array<OwnerTask> tasks;
};

void postToOwner(void* PR_NULLABLE queue, PrFetchTaskFn fn, void* PR_NULLABLE context) {
    OwnerQueue* owner = static_cast<OwnerQueue*>(queue);
    prMutexLock(&owner->mutex);
    owner->tasks.push(OwnerTask{fn, context});
    prConditionSignal(&owner->posted);
    prMutexUnlock(&owner->mutex);
}

// Runs the tasks that the owner's queue holds, after waiting for one if `wait` is true.
void runOwner(OwnerQueue* owner, bool wait) {
    prMutexLock(&owner->mutex);
    while (wait && owner->tasks.isEmpty())
        prConditionWait(&owner->posted, &owner->mutex);
    Array<OwnerTask> tasks = move(owner->tasks);
    prMutexUnlock(&owner->mutex);
    for (const OwnerTask& task : tasks)
        task.fn(task.context);
}

// What a load delivered, and the load, which `done` destroys.
struct Delivery {
    PrFetchLoad* PR_NULLABLE load;
    uint32_t calls;
    PrStatus status;
    uint16_t responseStatus;
    String url;
    String type;
    String body;
};

void delivered(void* PR_NULLABLE context, const PrFetchResult* response) {
    Delivery* delivery = static_cast<Delivery*>(context);
    ++delivery->calls;
    delivery->status = response->status;
    delivery->responseStatus = response->responseStatus;
    delivery->url.assign(response->url);
    for (uint32_t i = 0; i < response->headerCount; ++i) {
        if (response->headers[i].name == "Content-Type" || response->headers[i].name == "content-type")
            delivery->type.assign(response->headers[i].value);
    }
    delivery->body.assign(prStringFromBytes(response->body));
    prFetchLoadDestroy(delivery->load);
    delivery->load = nullptr;
}

// Loads `url` for the test's thread and waits for the response, with a body of at most `maxBodySize` bytes.
Delivery load(Fixture* fixture, OwnerQueue* owner, PrStringView url, uint64_t maxBodySize = 0) {
    Delivery delivery{};
    PrFetchRequestDesc request{.url = url};
    PrFetchLoadDesc desc{
        .post = postToOwner,
        .queue = owner,
        .done = delivered,
        .context = &delivery,
        .maxBodySize = maxBodySize,
    };
    delivery.load = prFetchLoadCreate(fixture->fetcher, &request, &desc);
    runOwner(owner, true);
    return delivery;
}

void nothing(void* PR_NULLABLE) {}

// Removes the contents of the directory at `path`, including subdirectories, which the tests make and hold no links.
void removeWithin(const String& path) {
    struct Found {
        Array<String> files;
        Array<String> directories;
    } found;
    prFileDirectoryEachEntry(systemFiles(), path, [](void* PR_NULLABLE context, const PrFileDirectoryEntry* entry) {
        Found& f = *static_cast<Found*>(context);
        (entry->info.kind == PrFileKind_Directory ? f.directories : f.files).push(String(entry->name));
    }, &found);
    for (const String& file : found.files)
        REQUIRE(prFileRemove(systemFiles(), format("{}/{}", path, file)));
    for (const String& directory : found.directories) {
        removeWithin(format("{}/{}", path, directory));
        REQUIRE(prFileRemove(systemFiles(), format("{}/{}", path, directory)));
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("fetch: the public headers compile as C") {
    CHECK(prTestFetchCApi() == 0);
}

TEST_CASE("fetch: a redirect is followed, and the response's URL is the one that answered") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    Probe probe{};
    run(&fixture, &probe, urlOf(fixture, "/redirect#part"));
    CHECK(probe.status == 200);
    CHECK(probe.responseUrl == urlOf(fixture, "/hello"));
    CHECK(probe.received == "hello");
    CHECK(probe.events.last() == PrFetchEvent_End);
    reset(&fixture);
}

TEST_CASE("fetch: a 303 is followed with a GET") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    Probe probe{};
    run(&fixture, &probe, urlOf(fixture, "/see-other"), PrFetchRedirect_Follow, "POST");
    CHECK(probe.status == 200);
    CHECK(probe.received == "hello");
    reset(&fixture);
}

TEST_CASE("fetch: the redirect modes error and manual stop at the redirect, and a loop of redirects fails") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    Probe error{.origin = originOf(fixture)};
    run(&fixture, &error, urlOf(fixture, "/redirect"), PrFetchRedirect_Error);
    CHECK(error.events.last() == PrFetchEvent_Fail);
    CHECK(error.error == PrNetError_Protocol);
    Probe manual{.origin = originOf(fixture)};
    run(&fixture, &manual, urlOf(fixture, "/redirect"), PrFetchRedirect_Manual);
    CHECK(manual.status == 302);
    CHECK(manual.events.last() == PrFetchEvent_End);
    Probe loop{};
    run(&fixture, &loop, urlOf(fixture, "/loop"));
    CHECK(loop.events.last() == PrFetchEvent_Fail);
    CHECK(loop.status == 0);
    reset(&fixture);
}

TEST_CASE("fetch: a body in a content coding arrives decoded") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    Probe probe{};
    run(&fixture, &probe, urlOf(fixture, "/gzip"));
    String expected;
    for (int i = 0; i < 1000; ++i)
        expected.append("compressed ");
    CHECK(probe.received == expected);
    reset(&fixture);
}

TEST_CASE("fetch: a status that is not ok is a response, not a network error") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    Probe probe{};
    run(&fixture, &probe, urlOf(fixture, "/missing"));
    CHECK(probe.status == 404);
    CHECK(probe.received == "missing");
    CHECK(probe.events.last() == PrFetchEvent_End);
    reset(&fixture);
}

TEST_CASE("fetch: a file: URL is read from the file system, with the type that its bytes and name identify, and http: "
        "needs an HTTP source") {
    String directory = format("{}/files", PR_FETCH_TEST_DIR);
    REQUIRE(prFileDirectoryCreate(systemFiles(), directory, PrFileDirectoryMode_Shared));
    String page = format("{}/page one.html", directory);
    String empty = format("{}/empty.css", directory);
    REQUIRE(prFileWrite(systemFiles(), page, PrByteView{reinterpret_cast<const uint8_t*>("<p>file"), 7}));
    REQUIRE(prFileWrite(systemFiles(), empty, PrByteView{nullptr, 0}));
    // XHTML keeps its own type, source code and plain text are text/plain, and text that looks like HTML in a .txt file
    // is plain text.
    struct Typed {
        const char* name;
        const char* content;
        const char* type;
    };
    const Typed kTyped[] = {
        {"page.xhtml", "<?xml version=\"1.0\"?><html/>", "application/xhtml+xml"},
        {"main.py", "print(1)\n", "text/plain"},
        {"notes.txt", "<p>notes\n", "text/plain"},
    };
    for (const Typed& typed : kTyped)
        REQUIRE(prFileWrite(systemFiles(), format("{}/{}", directory, typed.name), prStringBytes(typed.content)));
    PrNet* net = prNetNullCreate(manualClock());
    PrFetchNetworkDesc desc{.net = net, .fs = systemFiles()};
    PrFetchNetwork* fetcher = prFetchNetworkCreate(PrFetchNetworkBackend_Default, &desc);
    Probe file{};
    runOn(net, fetcher, &file, format("file://{}/page%20one.html#part", directory));
    CHECK(file.status == 200);
    CHECK(file.type == "text/html");
    CHECK(file.received == "<p>file");
    Probe nothing{};
    runOn(net, fetcher, &nothing, format("file://{}", empty));
    CHECK(nothing.status == 200);
    CHECK(nothing.type == "text/css");
    CHECK(nothing.received.isEmpty());
    CHECK(nothing.events.last() == PrFetchEvent_End);
    for (const Typed& typed : kTyped) {
        Probe probe{};
        runOn(net, fetcher, &probe, format("file://{}/{}", directory, typed.name));
        CHECK(probe.type == typed.type);
    }
    Probe missing{};
    runOn(net, fetcher, &missing, format("file://{}/missing.html", directory));
    CHECK(missing.events.last() == PrFetchEvent_Fail);
    CHECK(missing.error == PrNetError_Io);
    // A source without a file system reads no file.
    PrFetchNetworkDesc fileless{.net = net};
    PrFetchNetwork* without = prFetchNetworkCreate(PrFetchNetworkBackend_Default, &fileless);
    Probe refused{};
    runOn(net, without, &refused, format("file://{}/page%20one.html", directory));
    CHECK(refused.events.last() == PrFetchEvent_Fail);
    CHECK(refused.error == PrNetError_Io);
    prFetchNetworkDestroy(without);
    Probe http{};
    runOn(net, fetcher, &http, "http://example.com/");
    CHECK(http.events.last() == PrFetchEvent_Fail);
    prFetchNetworkDestroy(fetcher);
    prNetDestroy(net);
}

TEST_CASE("fetch: data: and about:blank are answered by the fetcher, and other schemes are network errors") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    Probe data{};
    run(&fixture, &data, "data:text/plain;base64,aGVsbG8=");
    CHECK(data.status == 200);
    CHECK(data.type == "text/plain");
    CHECK(data.received == "hello");
    Probe blank{};
    run(&fixture, &blank, "about:blank");
    CHECK(blank.status == 200);
    CHECK(blank.received.isEmpty());
    Probe other{};
    run(&fixture, &other, "ftp://localhost/file");
    CHECK(other.events.last() == PrFetchEvent_Fail);
    Probe invalid{};
    run(&fixture, &invalid, "not a url");
    CHECK(invalid.created == PrStatus_InvalidData);
    reset(&fixture);
}

TEST_CASE("fetch: a fresh response is answered from the cache, and one that it must not keep is fetched again") {
    Fixture fixture{};
    if (!open(&fixture, prStorageMemoryCreate(1 << 20, PrStorageEviction_LeastRecentlyUsed, manualClock())))
        return;
    Probe first{};
    run(&fixture, &first, urlOf(fixture, "/cache/fresh"));
    Probe second{};
    run(&fixture, &second, urlOf(fixture, "/cache/fresh"));
    CHECK(first.status == 200);
    CHECK(second.received == first.received);
    CHECK(second.events.last() == PrFetchEvent_End);
    Probe stored{};
    run(&fixture, &stored, urlOf(fixture, "/cache/no-store"));
    Probe again{};
    run(&fixture, &again, urlOf(fixture, "/cache/no-store"));
    CHECK(again.received != stored.received);
    Probe expired{};
    run(&fixture, &expired, urlOf(fixture, "/cache/expired"));
    Probe refetched{};
    run(&fixture, &refetched, urlOf(fixture, "/cache/expired"));
    CHECK(refetched.received != expired.received);
    // A response without explicit freshness stays fresh for a part of its age since Last-Modified.
    Probe heuristic{};
    run(&fixture, &heuristic, urlOf(fixture, "/cache/heuristic"));
    Probe reused{};
    run(&fixture, &reused, urlOf(fixture, "/cache/heuristic"));
    CHECK(reused.received == heuristic.received);
    reset(&fixture);
}

TEST_CASE("fetch: a response that must be revalidated is answered with its body when the server answers 304") {
    Fixture fixture{};
    if (!open(&fixture, prStorageMemoryCreate(1 << 20, PrStorageEviction_LeastRecentlyUsed, manualClock())))
        return;
    Probe first{};
    run(&fixture, &first, urlOf(fixture, "/cache/validated"));
    Probe second{};
    run(&fixture, &second, urlOf(fixture, "/cache/validated"));
    CHECK(second.status == 200);
    CHECK(second.received == first.received);
    reset(&fixture);
}

TEST_CASE("fetch: a cached response answers only the requests that match what its Vary names") {
    Fixture fixture{};
    if (!open(&fixture, prStorageMemoryCreate(1 << 20, PrStorageEviction_LeastRecentlyUsed, manualClock())))
        return;
    Probe a{};
    a.headers.push(PrFetchHeader{"X-Variant", "a"});
    run(&fixture, &a, urlOf(fixture, "/cache/variant"));
    Probe sameA{};
    sameA.headers.push(PrFetchHeader{"X-Variant", "a"});
    run(&fixture, &sameA, urlOf(fixture, "/cache/variant"));
    Probe b{};
    b.headers.push(PrFetchHeader{"X-Variant", "b"});
    run(&fixture, &b, urlOf(fixture, "/cache/variant"));
    CHECK(sameA.received == a.received);
    CHECK(b.received != a.received);
    CHECK(prStringContains(b.received, " b "));
    reset(&fixture);
}

TEST_CASE("fetch: a request that may change a resource invalidates what the cache has of it") {
    Fixture fixture{};
    if (!open(&fixture, prStorageMemoryCreate(1 << 20, PrStorageEviction_LeastRecentlyUsed, manualClock())))
        return;
    Probe first{};
    run(&fixture, &first, urlOf(fixture, "/cache/fresh"));
    Probe post{};
    run(&fixture, &post, urlOf(fixture, "/cache/fresh"), PrFetchRedirect_Follow, "POST");
    Probe after{};
    run(&fixture, &after, urlOf(fixture, "/cache/fresh"));
    CHECK(post.status == 200);
    CHECK(after.received != first.received);
    reset(&fixture);
}

TEST_CASE("fetch: a cache on disk answers a fetcher made after the one that stored the response") {
    // The store starts in an empty directory, rather than in one that an earlier run, of another build, left.
    String directory = format("{}/cache", PR_FETCH_TEST_DIR);
    removeWithin(directory);
    // The pool that writes the store's files, which outlives every store that the test opens.
    struct Pool {
        PrTaskPool* pool = prTaskBuiltinCreate(1);
        ~Pool() { prTaskPoolDestroy(pool); }
    } writer;
    PrStorageDiskDesc desc{.directory = directory, .limitBytes = 1 << 20, .pool = writer.pool, .fs = systemFiles()};
    PrStorage* store = nullptr;
    REQUIRE(prStorageDiskCreate(&desc, &store) == PrStatus_Ok);
    prStorageClear(store);
    Fixture fixture{};
    if (!open(&fixture, store))
        return;
    Probe first{};
    run(&fixture, &first, urlOf(fixture, "/cache/fresh"));
    reset(&fixture);
    REQUIRE(prStorageDiskCreate(&desc, &store) == PrStatus_Ok);
    Fixture later{};
    if (!open(&later, store))
        return;
    Probe second{};
    run(&later, &second, urlOf(later, "/cache/fresh"));
    CHECK(second.received == first.received);
    reset(&later);
}

TEST_CASE("fetch: a response from another origin is opaque to no-cors, and a same-origin request there fails") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    Probe same{.origin = originOf(fixture)};
    run(&fixture, &same, urlOf(fixture, "/hello"));
    CHECK(same.responseType == PrFetchResponseType_Basic);
    Probe opaque{.origin = originOf(fixture)};
    run(&fixture, &opaque, otherUrlOf(fixture, "/hello"));
    CHECK(opaque.responseType == PrFetchResponseType_Opaque);
    CHECK(opaque.status == 200);
    CHECK(opaque.received == "hello");
    Probe sameOrigin{.mode = PrFetchMode_SameOrigin, .origin = originOf(fixture)};
    run(&fixture, &sameOrigin, otherUrlOf(fixture, "/hello"));
    CHECK(sameOrigin.events.last() == PrFetchEvent_Fail);
    CHECK(sameOrigin.error == PrNetError_Blocked);
    Probe manual{.origin = originOf(fixture)};
    run(&fixture, &manual, otherUrlOf(fixture, "/redirect"), PrFetchRedirect_Manual);
    CHECK(manual.error == PrNetError_Blocked);
    Probe redirect{.origin = originOf(fixture)};
    run(&fixture, &redirect, urlOf(fixture, "/redirect"), PrFetchRedirect_Manual);
    CHECK(redirect.responseType == PrFetchResponseType_OpaqueRedirect);
    reset(&fixture);
}

TEST_CASE("fetch: an opaque response is received only if its resource policy and the client's embedder policy allow it") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    String origin = originOf(fixture);
    auto blocked = [&](PrStringView path, PrFetchEmbedderPolicy policy, PrStringView from) {
        Probe probe{.origin = String(from), .embedderPolicy = policy};
        run(&fixture, &probe, otherUrlOf(fixture, path));
        return probe.error == PrNetError_Blocked;
    };
    // Without an embedder policy, only a policy that names the response's own origin or site refuses it.
    CHECK_FALSE(blocked("/cors", PrFetchEmbedderPolicy_UnsafeNone, origin));
    CHECK(blocked("/cors?corp=same-origin", PrFetchEmbedderPolicy_UnsafeNone, origin));
    CHECK_FALSE(blocked("/cors?corp=cross-origin", PrFetchEmbedderPolicy_UnsafeNone, origin));
    // require-corp refuses a response without a policy, and a policy that is not one value is none.
    CHECK(blocked("/cors", PrFetchEmbedderPolicy_RequireCorp, origin));
    CHECK(blocked("/cors?corp=cross-origin&corp=cross-origin", PrFetchEmbedderPolicy_RequireCorp, origin));
    CHECK_FALSE(blocked("/cors?corp=cross-origin", PrFetchEmbedderPolicy_RequireCorp, origin));
    // A client of an opaque origin is another origin to every response.
    CHECK_FALSE(blocked("/cors?corp=cross-origin", PrFetchEmbedderPolicy_RequireCorp, "null"));
    CHECK(blocked("/cors?corp=same-origin", PrFetchEmbedderPolicy_RequireCorp, "null"));
    // credentialless sends no credentials to another origin, so a response without a policy is received.
    CHECK_FALSE(blocked("/cors", PrFetchEmbedderPolicy_Credentialless, origin));
    // A response from the request's own origin is not opaque, and is not checked.
    Probe same{.origin = origin, .embedderPolicy = PrFetchEmbedderPolicy_RequireCorp};
    run(&fixture, &same, urlOf(fixture, "/cors?corp=same-site"));
    CHECK(same.error == PrNetError_None);
    reset(&fixture);
}

TEST_CASE("fetch: the cross-origin resource policy check compares origins and sites as its policy says") {
    auto allows = [](PrStringView origin, PrFetchEmbedderPolicy embedderPolicy, PrStringView url, PrStringView policy,
            bool credentials = false, bool forNavigation = false) {
        PrFetchCorpCheckDesc desc{.origin = origin, .embedderPolicy = embedderPolicy, .url = url, .policy = policy};
        if (credentials)
            desc.flags |= PrFetchCorpCheckFlag_IncludesCredentials;
        if (forNavigation)
            desc.flags |= PrFetchCorpCheckFlag_ForNavigation;
        return prFetchCrossOriginResourcePolicyAllows(&desc);
    };
    constexpr PrFetchEmbedderPolicy kNone = PrFetchEmbedderPolicy_UnsafeNone;
    constexpr PrFetchEmbedderPolicy kCorp = PrFetchEmbedderPolicy_RequireCorp;
    constexpr PrFetchEmbedderPolicy kCredentialless = PrFetchEmbedderPolicy_Credentialless;
    CHECK(allows("https://a.example.com", kNone, "https://a.example.com/x", "same-origin"));
    CHECK_FALSE(allows("https://a.example.com", kNone, "https://b.example.com/x", "same-origin"));
    CHECK(allows("https://a.example.com", kNone, "https://b.example.com/x", "same-site"));
    CHECK_FALSE(allows("https://a.example.com", kNone, "https://example.org/x", "same-site"));
    // A response delivered securely is same site only with a secure origin.
    CHECK(allows("https://a.example.com", kNone, "http://b.example.com/x", "same-site"));
    CHECK_FALSE(allows("http://a.example.com", kNone, "https://b.example.com/x", "same-site"));
    // The value is case-sensitive, and any other is none.
    CHECK(allows("https://a.example.com", kNone, "https://b.example.com/x", "Same-Origin"));
    CHECK_FALSE(allows("https://a.example.com", kCorp, "https://b.example.com/x", "Same-Origin"));
    // credentialless requires a policy of a response to a request with credentials, and of a nested navigation.
    CHECK(allows("https://a.example.com", kCredentialless, "https://b.example.com/x", PrStringView{}));
    CHECK_FALSE(allows("https://a.example.com", kCredentialless, "https://b.example.com/x", PrStringView{}, true));
    CHECK_FALSE(allows("https://a.example.com", kCredentialless, "https://b.example.com/x", PrStringView{}, false, true));
    // A nested navigation is checked only under an embedder policy.
    CHECK(allows("https://a.example.com", kNone, "https://b.example.com/x", "same-origin", false, true));
    CHECK_FALSE(allows("https://a.example.com", kCorp, "https://b.example.com/x", PrStringView{}, false, true));
}

TEST_CASE("fetch: a CORS response from another origin is received only if it allows the request's origin") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    String origin = originOf(fixture);
    Probe allowed{.mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &allowed, otherUrlOf(fixture, format("/cors?origin={}", origin)));
    CHECK(allowed.responseType == PrFetchResponseType_Cors);
    CHECK(allowed.received == "GET none");
    Probe any{.mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &any, otherUrlOf(fixture, "/cors?origin=*"));
    CHECK(any.responseType == PrFetchResponseType_Cors);
    Probe missing{.mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &missing, otherUrlOf(fixture, "/cors"));
    CHECK(missing.error == PrNetError_Blocked);
    Probe other{.mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &other, otherUrlOf(fixture, "/cors?origin=http://example.com"));
    CHECK(other.error == PrNetError_Blocked);
    Probe twice{.mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &twice, otherUrlOf(fixture, "/cors?origin=*&origin=*"));
    CHECK(twice.error == PrNetError_Blocked);
    reset(&fixture);
}

TEST_CASE("fetch: a CORS response allows credentials only by naming the origin and allowing them") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    String origin = originOf(fixture);
    Probe any{.mode = PrFetchMode_Cors, .credentials = PrFetchCredentials_Include, .origin = origin};
    run(&fixture, &any, otherUrlOf(fixture, "/cors?origin=*&credentials=true"));
    CHECK(any.error == PrNetError_Blocked);
    Probe named{.mode = PrFetchMode_Cors, .credentials = PrFetchCredentials_Include, .origin = origin};
    run(&fixture, &named, otherUrlOf(fixture, format("/cors?origin={}", origin)));
    CHECK(named.error == PrNetError_Blocked);
    Probe allowed{.mode = PrFetchMode_Cors, .credentials = PrFetchCredentials_Include, .origin = origin};
    run(&fixture, &allowed, otherUrlOf(fixture, format("/cors?credentials=true&origin={}", origin)));
    CHECK(allowed.responseType == PrFetchResponseType_Cors);
    reset(&fixture);
}

TEST_CASE("fetch: a CORS request that is not simple is sent only if its preflight allows its method and headers") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    String origin = originOf(fixture);
    Probe simple{.headers = Array<PrFetchHeader>({{"Accept", "text/plain"}}), .mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &simple, otherUrlOf(fixture, format("/cors?origin={}", origin)), PrFetchRedirect_Follow, "POST");
    CHECK(simple.received == "POST none");
    Array<PrFetchHeader> headers({{"X-Probe", "1"}, {"Accept", "text/plain"}});
    Probe allowed{.headers = headers, .mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &allowed, otherUrlOf(fixture, format("/cors?methods=PUT&headers=x-probe&origin={}", origin)),
        PrFetchRedirect_Follow, "PUT");
    CHECK(allowed.status == 200);
    CHECK(allowed.received == "PUT PUT;x-probe");
    Probe wildcard{.headers = headers, .mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &wildcard, otherUrlOf(fixture, format("/cors?methods=*&headers=*&origin={}", origin)),
        PrFetchRedirect_Follow, "PUT");
    CHECK(wildcard.status == 200);
    Probe method{.headers = headers, .mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &method, otherUrlOf(fixture, format("/cors?headers=x-probe&origin={}", origin)),
        PrFetchRedirect_Follow, "PUT");
    CHECK(method.error == PrNetError_Blocked);
    Probe header{.headers = headers, .mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &header, otherUrlOf(fixture, format("/cors?methods=PUT&origin={}", origin)), PrFetchRedirect_Follow, "PUT");
    CHECK(header.error == PrNetError_Blocked);
    reset(&fixture);
}

TEST_CASE("fetch: a CORS request redirected through another origin sends its origin as null") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    String origin = originOf(fixture);
    String back = urlOf(fixture, format("/cors?origin={}", origin));
    String backToNull = urlOf(fixture, "/cors?origin=null");
    Probe named{.mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &named, otherUrlOf(fixture, format("/cors?origin={}&to={}", origin, back)));
    CHECK(named.error == PrNetError_Blocked);
    Probe tainted{.mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &tainted, otherUrlOf(fixture, format("/cors?origin={}&to={}", origin, backToNull)));
    CHECK(tainted.responseType == PrFetchResponseType_Cors);
    CHECK(tainted.received == "GET none");
    reset(&fixture);
}

TEST_CASE("fetch: a request sends as much of its referrer as its policy allows, and Origin as its mode says") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    String origin = originOf(fixture);
    String page = urlOf(fixture, "/page?query#fragment");
    String pageSent = urlOf(fixture, "/page?query");
    Probe same{.origin = origin, .referrer = page};
    run(&fixture, &same, urlOf(fixture, "/headers"));
    CHECK(same.received == format("Origin: -\nReferer: {}\n", pageSent));
    Probe cross{.origin = origin, .referrer = page};
    run(&fixture, &cross, otherUrlOf(fixture, "/headers"));
    CHECK(cross.received == format("Origin: -\nReferer: {}/\n", origin));
    Probe none{.origin = origin, .referrer = page, .referrerPolicy = PrFetchReferrerPolicy_NoReferrer};
    run(&fixture, &none, urlOf(fixture, "/headers"));
    CHECK(none.received == "Origin: -\nReferer: -\n");
    Probe unsafe{.origin = origin, .referrer = page, .referrerPolicy = PrFetchReferrerPolicy_UnsafeUrl};
    run(&fixture, &unsafe, otherUrlOf(fixture, "/headers"));
    CHECK(unsafe.received == format("Origin: -\nReferer: {}\n", pageSent));
    Probe post{.origin = origin};
    run(&fixture, &post, urlOf(fixture, "/headers"), PrFetchRedirect_Follow, "POST");
    CHECK(post.received == format("Origin: {}\nReferer: -\n", origin));
    Probe sameCors{.mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &sameCors, urlOf(fixture, "/headers"));
    CHECK(sameCors.received == "Origin: -\nReferer: -\n");
    Probe cors{.mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &cors, otherUrlOf(fixture, "/headers"));
    CHECK(cors.received == format("Origin: {}\nReferer: -\n", origin));
    // A loopback host is potentially trustworthy, so the request is no downgrade, and sends its referrer's origin. The
    // Origin header compares schemes alone, and withholds an https origin from an http URL.
    Probe secure{.origin = "https://example.com", .referrer = "https://example.com/page"};
    run(&fixture, &secure, urlOf(fixture, "/headers"), PrFetchRedirect_Follow, "POST");
    CHECK(secure.received == "Origin: null\nReferer: https://example.com/\n");
    reset(&fixture);
}

TEST_CASE("fetch: a fetcher measures a fetch in order, and a body's size") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    Probe probe{.origin = originOf(fixture)};
    run(&fixture, &probe, urlOf(fixture, "/cors?origin=null"));
    PrFetchTiming timing = probe.timing;
    CHECK(!prClockTimeIsNone(timing.startTime));
    CHECK(timing.postRedirectStart >= timing.startTime);
    CHECK(timing.requestStart >= timing.postRedirectStart);
    CHECK(timing.responseStart >= timing.requestStart);
    CHECK(timing.endTime >= timing.responseStart);
    CHECK(timing.redirectCount == 0);
    CHECK(prClockTimeIsNone(timing.redirectStart));
    CHECK(timing.cacheState == PrFetchCacheState_None);
    CHECK(timing.timingAllowPassed);
    CHECK_FALSE(timing.crossOriginRedirect);
    CHECK(timing.nextHopProtocol == "http/1.1");
    CHECK(timing.decodedBodySize == probe.received.count());
    reset(&fixture);
}

TEST_CASE("fetch: a redirect to another origin is measured, and fails the TAO check") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    String origin = originOf(fixture);
    Probe probe{.mode = PrFetchMode_Cors, .origin = origin};
    run(&fixture, &probe, urlOf(fixture, format("/cors?origin={}&to={}", origin, otherUrlOf(fixture, "/cors?origin=null"))));
    CHECK(probe.timing.redirectCount == 1);
    CHECK(probe.timing.redirectStart == probe.timing.startTime);
    CHECK(probe.timing.redirectEnd >= probe.timing.redirectStart);
    CHECK(probe.timing.postRedirectStart == probe.timing.redirectEnd);
    CHECK(probe.timing.crossOriginRedirect);
    CHECK_FALSE(probe.timing.timingAllowPassed);
    reset(&fixture);
}

TEST_CASE("fetch: methods and headers are classified as the Fetch standard names them") {
    CHECK(prFetchIsMethod("PATCH"));
    CHECK_FALSE(prFetchIsMethod(""));
    CHECK_FALSE(prFetchIsMethod("GET POST"));
    CHECK(prFetchIsForbiddenMethod("connect"));
    CHECK(prFetchIsForbiddenMethod("TRACK"));
    CHECK_FALSE(prFetchIsForbiddenMethod("PATCH"));
    CHECK(prFetchIsCorsSafelistedMethod("HEAD"));
    CHECK_FALSE(prFetchIsCorsSafelistedMethod("get"));
    CHECK(prFetchNormalizeMethod("pOsT") == "POST");
    CHECK(prFetchNormalizeMethod("patch") == "patch");

    CHECK(prFetchIsHeaderName("X-Custom"));
    CHECK_FALSE(prFetchIsHeaderName("X Custom"));
    CHECK_FALSE(prFetchIsHeaderName(""));
    CHECK(prFetchIsHeaderValue(""));
    CHECK(prFetchIsHeaderValue("a  b"));
    CHECK_FALSE(prFetchIsHeaderValue(" a"));
    CHECK_FALSE(prFetchIsHeaderValue("a\r\nb"));
    CHECK(prFetchNormalizeHeaderValue("\t a b \r\n") == "a b");

    CHECK(prFetchIsForbiddenRequestHeader("Cookie", "a=b"));
    CHECK(prFetchIsForbiddenRequestHeader("sec-fetch-mode", "cors"));
    CHECK(prFetchIsForbiddenRequestHeader("Proxy-Authorization", "x"));
    // A quoted string is one item, read without its quotes.
    CHECK(prFetchIsForbiddenRequestHeader("X-HTTP-Method-Override", "GET, \"x,y\", trace"));
    CHECK(prFetchIsForbiddenRequestHeader("X-Method-Override", "GET, \"tra\\ce\""));
    CHECK_FALSE(prFetchIsForbiddenRequestHeader("X-HTTP-Method-Override", "GET, \"trace,x\""));
    CHECK_FALSE(prFetchIsForbiddenRequestHeader("X-Custom", "trace"));
    CHECK(prFetchIsForbiddenResponseHeaderName("Set-Cookie2"));
    CHECK_FALSE(prFetchIsForbiddenResponseHeaderName("Cookie"));

    CHECK(prFetchIsNoCorsSafelistedRequestHeader("Content-Type", "text/plain; charset=utf-8"));
    CHECK_FALSE(prFetchIsNoCorsSafelistedRequestHeader("Content-Type", "application/json"));
    CHECK_FALSE(prFetchIsNoCorsSafelistedRequestHeader("Range", "bytes=0-1"));
    CHECK(prFetchIsCorsSafelistedRequestHeader("Range", "bytes=0-1"));

    CHECK(prFetchIsCorsExposedHeader("Content-Type", "", PrFetchCredentials_Include));
    CHECK_FALSE(prFetchIsCorsExposedHeader("X-Secret", "", PrFetchCredentials_SameOrigin));
    CHECK(prFetchIsCorsExposedHeader("X-Secret", "x-other, X-SECRET", PrFetchCredentials_SameOrigin));
    CHECK(prFetchIsCorsExposedHeader("X-Secret", " * ", PrFetchCredentials_SameOrigin));
    CHECK_FALSE(prFetchIsCorsExposedHeader("X-Secret", "*", PrFetchCredentials_Include));
    CHECK_FALSE(prFetchIsCorsExposedHeader("Set-Cookie", "set-cookie, *", PrFetchCredentials_Omit));
}

TEST_CASE("fetch: a load delivers a whole response on its owner's thread") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    OwnerQueue owner{};
    prMutexInit(&owner.mutex);
    prConditionInit(&owner.posted);
    Delivery hello = load(&fixture, &owner, urlOf(fixture, "/redirect"));
    CHECK(hello.calls == 1);
    CHECK(hello.status == PrStatus_Ok);
    CHECK(hello.responseStatus == 200);
    CHECK(hello.url == urlOf(fixture, "/hello"));
    CHECK(hello.type == "text/plain");
    CHECK(hello.body == "hello");
    Delivery missing = load(&fixture, &owner, urlOf(fixture, "/missing"));
    CHECK(missing.status == PrStatus_Ok);
    CHECK_FALSE(prFetchIsOkStatus(missing.responseStatus));
    CHECK(missing.body == "missing");
    CHECK(load(&fixture, &owner, "not a url").status == PrStatus_InvalidData);
    CHECK(load(&fixture, &owner, "ftp://localhost/file").status == PrStatus_Io);
    CHECK(load(&fixture, &owner, urlOf(fixture, "/large"), 1024).status == PrStatus_Limit);
    prConditionReset(&owner.posted);
    prMutexReset(&owner.mutex);
    reset(&fixture);
}

TEST_CASE("fetch: a load destroyed before its response arrives delivers nothing") {
    Fixture fixture{};
    if (!open(&fixture))
        return;
    OwnerQueue owner{};
    prMutexInit(&owner.mutex);
    prConditionInit(&owner.posted);
    Delivery early{};
    Delivery late{};
    String largeUrl = urlOf(fixture, "/large");
    PrFetchRequestDesc request{.url = largeUrl};
    PrFetchLoadDesc desc{.post = postToOwner, .queue = &owner, .done = delivered, .context = &early};
    prFetchLoadDestroy(prFetchLoadCreate(fixture.fetcher, &request, &desc));
    // A load whose response is posted to the owner before the owner destroys it.
    String helloUrl = urlOf(fixture, "/hello");
    PrFetchRequestDesc hello{.url = helloUrl};
    desc.context = &late;
    late.load = prFetchLoadCreate(fixture.fetcher, &hello, &desc);
    prMutexLock(&owner.mutex);
    while (owner.tasks.isEmpty())
        prConditionWait(&owner.posted, &owner.mutex);
    prMutexUnlock(&owner.mutex);
    prFetchLoadDestroy(late.load);
    prNetPostBlocking(fixture.net, nothing, nullptr);
    runOwner(&owner, false);
    CHECK(early.calls == 0);
    CHECK(late.calls == 0);
    prConditionReset(&owner.posted);
    prMutexReset(&owner.mutex);
    reset(&fixture);
}

TEST_CASE("the MIME type of a response is the last of its Content-Type values that parses, with an earlier charset") {
    auto extracted = [](PrStringView values) {
        PrMimeType* type = nullptr;
        if (!prFetchExtractMimeType(values, &type))
            return String("<failure>");
        String serialized = String::adopt(prMimeTypeSerialize(type));
        prMimeTypeDestroy(type);
        return serialized;
    };
    CHECK(extracted(PrStringView{nullptr, 0}) == "<failure>");
    CHECK(extracted(", text/plain") == "text/plain");
    CHECK(extracted("text/html, text/plain") == "text/plain");
    CHECK(extracted("text/plain;charset=gbk, text/plain") == "text/plain;charset=gbk");
    CHECK(extracted("text/plain;charset=gbk, text/html") == "text/html");
    CHECK(extracted("text/plain;charset=gbk;x=foo, text/plain") == "text/plain;charset=gbk");
    // An inherited charset keeps the value that needed quoting.
    CHECK(extracted("text/plain;charset=\"a;b\", text/plain") == "text/plain;charset=\"a;b\"");
    CHECK(extracted("text/plain;charset=gbk, text/plain;charset=utf-8, text/plain") == "text/plain;charset=gbk");
    // */* is never the type, and an earlier value stands.
    CHECK(extracted("text/plain, */*") == "text/plain");
    CHECK(extracted("*/*") == "<failure>");
    // A comma in a quoted string is the value's own.
    CHECK(extracted("text/html;x=\", text/plain") == "text/html;x=\", text/plain\"");
    CHECK(extracted("text/html;\", \\\", text/plain") == "text/html");
    CHECK(extracted("text/html;\", \", text/plain") == "text/plain");
}

TEST_CASE("a response opts out of sniffing if its first X-Content-Type-Options value is nosniff") {
    CHECK(prFetchIsNoSniff("nosniff"));
    CHECK(prFetchIsNoSniff(" NoSniff , other"));
    CHECK_FALSE(prFetchIsNoSniff("other, nosniff"));
    CHECK_FALSE(prFetchIsNoSniff(""));
    CHECK_FALSE(prFetchIsNoSniff(PrStringView{nullptr, 0}));
    // A quoted comma belongs to the first value.
    CHECK_FALSE(prFetchIsNoSniff("\"nosniff,\" x"));
}

TEST_CASE("the fetch schemes are the local schemes, file and HTTP(S)") {
    const char* fetched[] = {"about", "blob", "data", "file", "http", "https"};
    for (const char* scheme : fetched)
        CHECK(prFetchSchemeIsFetch(scheme));
    const char* others[] = {"javascript", "mailto", "ftp", "ws", ""};
    for (const char* scheme : others)
        CHECK_FALSE(prFetchSchemeIsFetch(scheme));
}

TEST_CASE("getting a header combines the values of every header of its name") {
    const PrFetchHeader headers[] = {{"A", "1"}, {"b", "2"}, {"a", "3, 4"}};
    CHECK(String::adopt(prFetchHeaderListCombined(headers, 3, "a")) == "1, 3, 4");
    CHECK(String::adopt(prFetchHeaderListCombined(headers, 3, "B")) == "2");
    PrRawString missing = prFetchHeaderListCombined(headers, 3, "c");
    CHECK(prRawStringIsNull(&missing));
}

TEST_CASE("a script's or a style sheet's response is a network error if its type cannot be what its destination takes") {
    auto blocks = [](PrFetchDestination destination, const char* type, const char* options = nullptr) {
        PrStringView optionsView = options != nullptr ? PrStringView(options) : PrStringView{nullptr, 0};
        PrMimeType* parsed = nullptr;
        if (type != nullptr)
            prFetchExtractMimeType(type, &parsed);
        bool blocked = prFetchIsBlockedByMimeType(destination, parsed, prFetchIsNoSniff(optionsView));
        prMimeTypeDestroy(parsed);
        return blocked;
    };
    // A script is never an image, audio, video or CSV, whether or not the response opts out of sniffing.
    CHECK(blocks(PrFetchDestination_Script, "image/png"));
    CHECK(blocks(PrFetchDestination_Script, "text/csv"));
    CHECK_FALSE(blocks(PrFetchDestination_Script, "text/plain"));
    CHECK_FALSE(blocks(PrFetchDestination_Script, nullptr));
    // Opting out of sniffing requires a JavaScript type of a script and text/css of a style sheet.
    CHECK(blocks(PrFetchDestination_Script, "text/plain", "nosniff"));
    CHECK(blocks(PrFetchDestination_Script, nullptr, "nosniff"));
    CHECK_FALSE(blocks(PrFetchDestination_Script, "text/javascript; charset=utf-8", "nosniff"));
    CHECK(blocks(PrFetchDestination_Style, "text/plain", "nosniff"));
    CHECK_FALSE(blocks(PrFetchDestination_Style, "text/css", "nosniff"));
    CHECK_FALSE(blocks(PrFetchDestination_Style, "text/plain"));
    // Any other destination takes any type.
    CHECK_FALSE(blocks(PrFetchDestination_Image, "text/plain", "nosniff"));
}
