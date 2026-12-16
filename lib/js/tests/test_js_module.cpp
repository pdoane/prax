// Modules, through a host that resolves each specifier to a source of its own, which it parses once.

#include "pr/count_of.h"
#include "pr/js.h"
#include "pr/js_module.h"
#include "pr/raw_array.h"
#include "pr/string.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A module's source, by the specifier that names it.
struct Source {
    const char* specifier;
    const char* text;
};

struct Host {
    const Source* sources;
    uint32_t count;
    RawArray<uint32_t> parsed;      // by source, its module, or kPrJsNoModule until it is parsed
    RawArray<uint32_t> imports;     // import() requests, by the source that they load
    RawArray<uint32_t> requests;
    uint32_t requestsMade;          // one past the highest request number that import() gave
};

uint32_t moduleOf(Host* host, PrJsRealm* realm, PrStringView specifier) {
    for (uint32_t i = 0; i < host->count; ++i) {
        if (specifier != host->sources[i].specifier)
            continue;
        if (host->parsed.data[i] == kPrJsNoModule)
            host->parsed.data[i] = prJsModuleParse(realm, host->sources[i].text, host->sources[i].specifier, 1);
        return host->parsed.data[i];
    }
    prJsThrowError(realm, PrJsErrorKind_TypeError, "no such module");
    return kPrJsNoModule;
}

uint32_t resolve(void* context, PrJsRealm* realm, uint32_t referrer, PrStringView specifier, PrStringView type) {
    (void)referrer;
    (void)type;
    return moduleOf(static_cast<Host*>(context), realm, specifier);
}

void import(void* context, PrJsRealm* realm, uint32_t referrer, PrStringView referrerName, PrStringView specifier,
        PrStringView type, uint32_t request) {
    (void)referrer;
    (void)referrerName;
    (void)type;
    Host* host = static_cast<Host*>(context);
    host->imports.push(moduleOf(host, realm, specifier));
    host->requests.push(request);
    if (request + 1 > host->requestsMade)
        host->requestsMade = request + 1;
}

void meta(void* context, PrJsRealm* realm, uint32_t module, PrJsObject* object) {
    (void)context;
    (void)module;
    prJsObjectDefine(prJsRealmHeap(realm), object, "url", prJsString(prJsRealmHeap(realm), "test:url"),
        PrJsAttribute_All);
}

// A heap and a realm whose modules the sources are.
struct Modules {
    Host host;
    PrJsHeap* heap;
    PrJsRealm* realm;
    uint32_t scope;

    Modules(const Source* sources, uint32_t count, bool stress) {
        host = {.sources = sources, .count = count};
        for (uint32_t i = 0; i < count; ++i)
            host.parsed.push(kPrJsNoModule);
        heap = prJsHeapCreate(manualClock());
        prJsHeapSetCollectAlways(heap, stress);
        scope = prJsScopeBegin(heap);
        realm = prJsRealmCreate(heap, nullptr);
        const PrJsModuleHost moduleHost = {.context = &host, .resolve = resolve, .import = import, .meta = meta};
        prJsRealmSetModuleHost(realm, &moduleHost);
        REQUIRE(prJsEvaluate(realm, "var log = [];", "setup", 1, nullptr));
    }

    ~Modules() {
        prJsScopeEnd(heap, scope);
        prJsHeapDestroy(heap);
        host.parsed.reset();
        host.imports.reset();
        host.requests.reset();
    }

    // Runs the jobs, and the imports that wait for them, until none remain.
    void run() {
        for (;;) {
            while (prJsHeapRunJob(heap, nullptr))
                REQUIRE(!prJsExceptionPending(heap));
            if (host.requests.count == 0)
                return;
            uint32_t request = host.requests.data[0];
            uint32_t module = host.imports.data[0];
            host.requests.erase(0);
            host.imports.erase(0);
            PrJsValue error = module == kPrJsNoModule ? prJsExceptionTake(heap) : prJsUndefined();
            REQUIRE(prJsImportFinish(realm, request, module, error));
        }
    }

    // Links and evaluates the module that `specifier` names, and runs the jobs that follow.
    void evaluate(const char* specifier) {
        uint32_t module = moduleOf(&host, realm, specifier);
        REQUIRE(module != kPrJsNoModule);
        REQUIRE(prJsModuleLink(realm, module));
        REQUIRE(prJsModuleEvaluate(realm, module) != nullptr);
        run();
    }

    String text(const char* expression) {
        PrJsValue value = prJsUndefined();
        REQUIRE(prJsEvaluate(realm, expression, "check", 1, &value));
        PrStringView view = {};
        REQUIRE(prJsValueToString(realm, value, &view));
        return String(view);
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a module graph links its imports to live bindings, evaluates each module once, and cycles see hoisting") {
    const Source sources[] = {
        {
            "main", "import { count, increment } from 'counter'; import * as ns from 'counter'; import def from 'def';"
                " import { ping } from 'cycle'; increment(); log.push('main ' + count + ' ' + ns.count + ' ' + def +"
                " ' ' + ping() + ' ' + Object.keys(ns).join('|'));",
        },
        {"counter", "log.push('counter'); export let count = 0; export function increment() { count++; }"},
        {"def", "log.push('def'); export default 6 * 7;"},
        {"cycle", "import { pong } from 'cycle2'; log.push('cycle'); export function ping() { return pong(); }"},
        {
            "cycle2", "import { ping } from 'cycle'; log.push('cycle2 ' + typeof ping);"
                " export function pong() { return 'pong'; }",
        },
    };
    const bool stresses[] = {false, true};
    for (bool stress : stresses) {
        Modules m(sources, countOf(sources), stress);
        m.evaluate("main");
        CHECK(m.text("log.join()") == "counter,def,cycle2 function,cycle,main 1 1 42 pong count|increment");
    }
}

TEST_CASE("a module whose evaluation terminates gives no promise, and leaves the termination pending") {
    const Source sources[] = {{"main", "for (;;) {}"}};
    Modules m(sources, countOf(sources), false);
    uint32_t module = moduleOf(&m.host, m.realm, "main");
    REQUIRE(prJsModuleLink(m.realm, module));
    prJsHeapSetInterrupt(m.heap, [](void*) { return true; }, nullptr);
    CHECK(prJsModuleEvaluate(m.realm, module) == nullptr);
    CHECK(prJsExceptionTerminates(m.heap));
    prJsExceptionTake(m.heap);
    prJsHeapSetInterrupt(m.heap, nullptr, nullptr);
}

TEST_CASE("a finished import()'s request number is taken by the next, so that the realm keeps only those pending") {
    const Source sources[] = {
        {"main", "for (let i = 0; i < 8; ++i) log.push((await import('lazy')).default);"},
        {"lazy", "export default 'loaded';"},
    };
    Modules m(sources, countOf(sources), false);
    m.evaluate("main");
    CHECK(m.text("log.length + ' ' + log[7]") == "8 loaded");
    CHECK(m.host.requestsMade == 1);
}

TEST_CASE("a module that awaits holds its importers until it settles, and import() and import.meta reach the host") {
    const Source sources[] = {
        {
            "main", "import { value } from 'slow'; log.push('main ' + value + ' ' + import.meta.url);"
                " import('lazy').then(ns => log.push('lazy ' + ns.default + ' ' + Object.prototype.toString.call(ns)));",
        },
        {"slow", "export let value = 'early'; log.push('slow'); await null; value = 'late'; log.push('slow done');"},
        {"lazy", "export default 'loaded';"},
        {"broken", "export { missing } from 'slow';"},
    };
    const bool stresses[] = {false, true};
    for (bool stress : stresses) {
        Modules m(sources, countOf(sources), stress);
        m.evaluate("main");
        CHECK(m.text("log.join()") == "slow,slow done,main late test:url,lazy loaded [object Module]");
        uint32_t broken = moduleOf(&m.host, m.realm, "broken");
        CHECK(!prJsModuleLink(m.realm, broken));
        PrJsValue error = prJsExceptionTake(m.heap);
        PrStringView message = {};
        REQUIRE(prJsValueToString(m.realm, error, &message));
        CHECK(String(message) == "SyntaxError: missing is exported but resolves to no one binding");
    }
}
