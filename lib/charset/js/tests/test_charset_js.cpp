#include "pr/charset_js.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A realm with the Encoding Standard's interfaces, in a heap of its own.
struct Realm {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);

    Realm() {
        prCharsetJsBind(realm);
    }

    ~Realm() {
        prJsHeapDestroy(heap);
    }

    Realm(const Realm&) = delete;
    Realm& operator=(const Realm&) = delete;

    // Runs `source`, and checks that it does not throw.
    void run(PrStringView source) {
        uint32_t scope = prJsScopeBegin(heap);
        bool ok = prJsEvaluate(realm, source, "charset", 1, nullptr);
        if (!ok) {
            PrStringView text = "an exception";
            prJsValueToString(realm, prJsExceptionTake(heap), &text);
            MESSAGE(String(text));
        }
        CHECK(ok);
        prJsScopeEnd(heap, scope);
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("TextDecoder decodes buffers and views in its charset, in parts when it streams") {
    Realm realm;
    realm.run(R"JS(
        function check(value, what) { if (!value) throw new Error('check failed: ' + what); }
        var decoder = new TextDecoder();
        check(decoder.encoding === 'utf-8' && !decoder.fatal && !decoder.ignoreBOM, 'defaults');
        check(decoder.decode() === '', 'no input');
        check(decoder.decode(new Uint8Array([0xef, 0xbb, 0xbf, 0x61, 0xe2, 0x82, 0xac])) === 'a€', 'view');
        check(decoder.decode(new Uint8Array([0x61, 0x62]).buffer) === 'ab', 'buffer');
        check(decoder.decode(new DataView(new Uint8Array([0x78, 0x79, 0x7a]).buffer, 1)) === 'yz', 'DataView');
        check(decoder.decode(new Uint16Array([0x6261]).subarray(0, 1)) === 'ab', 'a view of wider elements');
        check(decoder.decode(new Uint8Array([0xe2, 0x82]), {stream: true}) === '', 'held');
        check(decoder.decode(new Uint8Array([0xac])) === '€', 'completed');
        check(decoder.decode(new Uint8Array([0xe2, 0x82])) === '�', 'flushed');
        var legacy = new TextDecoder(' Latin1 ', {ignoreBOM: true});
        check(legacy.encoding === 'windows-1252' && legacy.ignoreBOM, 'label');
        check(legacy.decode(new Uint8Array([0x63, 0x61, 0x66, 0xe9])) === 'café', 'legacy');
        var fatal = new TextDecoder('utf-16le', {fatal: true});
        check(fatal.decode(new Uint8Array([0x3d, 0xd8, 0x00, 0xde])) === '😀', 'pair');
        var threw = false;
        try { fatal.decode(new Uint8Array([0x00, 0xd8])); } catch (e) { threw = e instanceof TypeError; }
        check(threw, 'fatal');
        threw = false;
        try { new TextDecoder('iso-2022-kr'); } catch (e) { threw = e instanceof RangeError; }
        check(threw, 'replacement');
        threw = false;
        try { decoder.decode('text'); } catch (e) { threw = e instanceof TypeError; }
        check(threw, 'not a buffer');
        // The bytes are read after the options, whose getter can detach or shrink their buffer.
        var buffer = new Uint8Array([0x61, 0x62, 0x63]).buffer;
        check(decoder.decode(new Uint8Array(buffer), {get stream() { buffer.transfer(0); return false; }}) === '',
            'detached by the options');
        var resizable = new ArrayBuffer(3, {maxByteLength: 3});
        new Uint8Array(resizable).set([0x61, 0x62, 0x63]);
        check(decoder.decode(resizable, {get stream() { resizable.resize(1); return false; }}) === 'a',
            'shrunk by the options');
    )JS");
}

TEST_CASE("TextEncoder encodes scalar values as UTF-8, and encodes into a buffer as much as fits") {
    Realm realm;
    realm.run(R"JS(
        function check(value, what) { if (!value) throw new Error('check failed: ' + what); }
        var encoder = new TextEncoder();
        check(encoder.encoding === 'utf-8', 'encoding');
        check(new TextEncoder() !== encoder, 'objects');
        check(encoder.encode().length === 0, 'empty');
        check(encoder.encode('a€').join() === '97,226,130,172', 'encode');
        check(encoder.encode('\ud800').join() === '239,191,189', 'lone surrogate');
        var out = new Uint8Array(5);
        var result = encoder.encodeInto('a😀b', out);
        check(result.read === 3 && result.written === 5, 'encodeInto ' + result.read + ' ' + result.written);
        check(Array.prototype.join.call(out) === '97,240,159,152,128', 'written');
        result = encoder.encodeInto('€', new Uint8Array(2));
        check(result.read === 0 && result.written === 0, 'no room');
        var threw = false;
        try { encoder.encodeInto('a', new Int8Array(1)); } catch (e) { threw = e instanceof TypeError; }
        check(threw, 'not a Uint8Array');
    )JS");
}
