#include "pr/raw_string.h"
#include "pr/url_js.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A realm with URL and URLSearchParams, in a heap of its own, which collects after each script, so what a script keeps
// for the next is what script can still reach.
struct Realm {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);

    Realm() {
        prUrlJsBind(realm);
    }

    ~Realm() {
        prJsHeapDestroy(heap);
    }

    Realm(const Realm&) = delete;
    Realm& operator=(const Realm&) = delete;

    // Runs `source`, and returns its completion value as a string, or the exception that it threw.
    String run(PrStringView source) {
        uint32_t scope = prJsScopeBegin(heap);
        PrJsValue value = prJsUndefined();
        PrStringView text = "an exception";
        if (!prJsEvaluate(realm, source, "url", 1, &value))
            value = prJsExceptionTake(heap);
        prJsValueToString(realm, value, &text);
        String out(text);
        prJsScopeEnd(heap, scope);
        prJsHeapCollect(heap);
        return out;
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a URL parses against its base, and its components read and write its record") {
    Realm r;
    CHECK(r.run("var u = new URL('b/c?x=1#f', 'https://example.test/a/'); [u.href, u.origin, u.pathname, u.search,"
        " u.hash, String(u), JSON.stringify(u)].join(' ')") ==
        "https://example.test/a/b/c?x=1#f https://example.test /a/b/c ?x=1 #f https://example.test/a/b/c?x=1#f "
        "\"https://example.test/a/b/c?x=1#f\"");
    CHECK(r.run("u.port = '8080'; u.hostname = 'other.test'; u.host") == "other.test:8080");
    CHECK(r.run("try { u.href = 'nonsense'; } catch (e) { e.name + ' ' + u.hostname }") == "TypeError other.test");
    CHECK(r.run("try { new URL('nonsense'); } catch (e) { e.name }") == "TypeError");
    CHECK(r.run("[URL.canParse('a', 'https://x.test'), URL.canParse('a'), URL.parse('a'), URL.parse('/p', "
        "'https://x.test').href].join()") == "true,false,,https://x.test/p");
    CHECK(r.run("new URL('https://x.test/\\uD800').pathname") == "/%EF%BF%BD");
}

TEST_CASE("a URL's searchParams is its query, the same object while the URL lives") {
    Realm r;
    CHECK(r.run("var url = new URL('https://x.test/?a=1&b=2&a=3'); var p = url.searchParams; p.expando = 'kept';"
        " p === url.searchParams") == "true");
    CHECK(r.run("p.append('c', 'x y'); p.delete('b'); url.search") == "?a=1&a=3&c=x+y");
    CHECK(r.run("url.search = '?z=9'; [...p].join(';') + ' ' + p.size") == "z,9 1");
    // The list keeps its URL alive, and the URL its list's wrapper.
    CHECK(r.run("var kept = url.searchParams; url = null; 'dropped'") == "dropped");
    CHECK(r.run("kept.set('z', '10'); kept.expando + ' ' + kept.toString()") == "kept z=10");
}

TEST_CASE("URLSearchParams takes a query, pairs or a record, and iterates its live list") {
    Realm r;
    CHECK(r.run("new URLSearchParams('?a=1&b=2').toString()") == "a=1&b=2");
    CHECK(r.run("new URLSearchParams([['a', '1'], ['b', '2']]).get('b')") == "2");
    CHECK(r.run("try { new URLSearchParams([['a']]); } catch (e) { e.name }") == "TypeError");
    CHECK(r.run("new URLSearchParams({ a: '1', b: 2 }).toString()") == "a=1&b=2");
    CHECK(r.run("var q = new URLSearchParams('a=1&a=2&b=3'); [q.getAll('a').join(), String(q.get('x')), q.has('a', '2'),"
        " q.has('a', '9')].join(' ')") == "1,2 null true false");
    CHECK(r.run("var seen = []; var it = q.entries(); seen.push(it.next().value.join('=')); q.append('c', '4');"
        " for (const [k, v] of it) seen.push(k + '=' + v); seen.join()") == "a=1,a=2,b=3,c=4");
    CHECK(r.run("Object.prototype.toString.call(q.keys()) + ' ' + (q[Symbol.iterator] === q.entries)") ==
        "[object URLSearchParams Iterator] true");
    // The iterator prototype's next is enumerable, as an interface's operations are.
    CHECK(r.run("var next = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(q.keys()), 'next'); "
        "[next.writable, next.enumerable, next.configurable].join()") == "true,true,true");
    CHECK(r.run("var order = []; q.forEach((v, k, o) => order.push(k + v + (o === q))); order.join()") ==
        "a1true,a2true,b3true,c4true");
    CHECK(r.run("try { q.keys().next.call(new URLSearchParams().keys()); 'ok' } catch (e) { e.name }") == "ok");
    CHECK(r.run("try { q.keys().next.call([].keys()); } catch (e) { e.name }") == "TypeError");
    CHECK(r.run("q.sort(); q.toString()") == "a=1&a=2&b=3&c=4");
}
