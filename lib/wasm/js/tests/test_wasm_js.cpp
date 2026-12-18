// The WebAssembly namespace in lib/js, driven from script over modules given as bytes, plain and under stress.

#include "pr/js.h"
#include "pr/wasm_js.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A heap and a realm with the namespace bound, the helpers that the scripts share, and the jobs that they queue run
// after each.
struct Realm {
    PrJsHeap* heap;
    PrJsRealm* realm;

    explicit Realm(bool stress) {
        heap = prJsHeapCreate(manualClock());
        prJsHeapSetCollectAlways(heap, stress);
        realm = prJsRealmCreate(heap, nullptr);
        prWasmJsBind(realm);
        evaluate(R"JS(
            function check(value, what) { if (!value) throw new Error('check failed: ' + what); }
            function bytes(hex) {
                const out = new Uint8Array(hex.length / 2);
                for (let i = 0; i < out.length; ++i)
                    out[i] = parseInt(hex.substr(i * 2, 2), 16);
                return out;
            }
            function throws(f, type, what) {
                try { f(); } catch (e) { check(e instanceof type, what + ': ' + e); return; }
                check(false, what + ' did not throw');
            }
        )JS");
    }

    ~Realm() {
        prJsHeapDestroy(heap);
    }

    // Runs `source` and the jobs that it queues, and fails the test with the message of an exception that it throws.
    void evaluate(PrStringView source) {
        uint32_t scope = prJsScopeBegin(heap);
        PrJsValue result = prJsUndefined();
        if (!prJsEvaluate(realm, source, "wasm", 1, &result)) {
            PrStringView text = "exception";
            PrJsValue exception = prJsExceptionTake(heap);
            if (!prJsValueToString(realm, exception, &text))
                prJsExceptionTake(heap);
            FAIL_CHECK(String(text));
        }
        while (prJsHeapRunJob(heap, nullptr)) {
            if (prJsExceptionPending(heap))
                prJsExceptionTake(heap);
        }
        prJsScopeEnd(heap, scope);
    }
};

// gc(): a full collection, which makes every cell that lives old.
bool collectFull(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    prJsHeapCollect(prJsRealmHeap(prJsCallRealm(call)));
    return prJsCallReturn(call, prJsUndefined());
}

// A module of an externref table and a funcref table, with getters and setters of each: table_set.wast's.
constexpr const char* kTables =
    "const m = bytes('0061736d0100000001a2808080000760000060017f016f60017f017060027f6f0060027f700060027f7f0060017f01"
    "7f0388808080000700010203040506048780808000026f000170000207e280808000060d6765742d65787465726e72656600010b676574"
    "2d66756e6372656600020d7365742d65787465726e72656600030b7365742d66756e637265660004107365742d66756e637265662d6672"
    "6f6d00050f69735f6e756c6c2d66756e63726566000609898080800001020141010b0001000ad380808000078280808000000b86808080"
    "0000200025000b868080800000200025010b8880808000002000200126000b8880808000002000200126010b8a808080000020002001"
    "250126010b87808080000020001002d10b');";

// A module of GC objects that script and the store share, whose import `collect` runs script, which collects under
// stress, and whose exports return what lived through it:
//
//   (type $box (struct (field (mut anyref))))
//   (type $hbox (struct (field (mut externref))))
//   (type $pair (struct (field anyref) (field anyref)))
//   (import "js" "collect" (func $collect))
//   (global (mut anyref) (ref.null any))
//   (global anyref (struct.new $box (struct.new $box (ref.i31 (i32.const 3)))))
//   make(i32) -> anyref              (struct.new $box (ref.i31 n))
//   chain(i32) -> anyref             a list of n boxes, held in a local, calling $collect before each allocation
//   length(anyref) -> i32            the boxes of a list
//   operands() -> anyref             (struct.new $pair (struct.new $box (ref.i31 1))
//                                        (block (call $collect) (struct.new $box (ref.i31 2))))
//   setGlobal(anyref), getGlobal() -> anyref, constGlobal() -> anyref
//   setField(anyref, anyref), getField(anyref) -> anyref      a box's field
//   i31Of(anyref) -> i32, hostBox(externref) -> anyref, hostGet(anyref) -> externref, first and second of a pair
//   refresh(i32)                     (struct.set $box 0 (ref.cast (ref $box) (global.get 0))
//                                        (struct.new $box (ref.i31 n)))
constexpr const char* kGcObjects = "var e = new WebAssembly.Instance(new WebAssembly.Module(bytes('"
    "0061736d01000000013c0d5f016e015f016f015f026e006e0060000060017f016e60016e017f6000016e60016e0060026e6e0060016f016e"
    "60016e016f60016e016e60017f00020e01026a7307636f6c6c656374000303100f040405060706080b05090a0b0b060c0613026e01d06e0b"
    "6e004103fb1cfb0000fb00000b0797010f046d616b65000105636861696e0002066c656e6774680003086f706572616e6473000409736574"
    "476c6f62616c000509676574476c6f62616c0006087365744669656c640007086765744669656c640008056933314f66000907686f737442"
    "6f78000a07686f7374476574000b056669727374000c067365636f6e64000d0b636f6e7374476c6f62616c000e0772656672657368000f0a"
    "e5010f09002000fb1cfb00000b2301016e024003402000450d0110002001fb00002101200041016b21000c000b0b20010b2801017f024003"
    "402000fb1400450d01200141016a21012000fb1600fb02000021000c000b0b20010b18004101fb1cfb0000026e10004102fb1cfb00000bfb"
    "00020b0600200024000b040023000b0d002000fb16002001fb0500000b0b002000fb1600fb0200000b09002000fb166cfb1d0b07002000fb"
    "00010b0b002000fb1601fb0201000b0b002000fb1602fb0202000b0b002000fb1602fb0202010b040023010b12002300fb16002000fb1cfb"
    "0000fb0500000b')), {js: {collect() { const junk = []; for (let i = 0; i < 4; ++i) junk.push({i}); }}}).exports;";

// A module that throws and catches, with a tag and JSTag that it imports, a tag of its own, and an import `jsThrow`
// that throws script's `toThrow`:
//
//   (import "js" "tag" (tag $tag (param i32)))
//   (import "js" "jsThrow" (func $jsThrow))
//   (import "js" "JSTag" (tag $jsTag (param externref)))
//   (tag $local (param i32))
//   (global (mut exnref) (ref.null exn))
//   throwLocal(i32)                  (throw $local n)
//   catchLocal(i32) -> i32           try_table's catch of throwLocal's exception: n
//   legacyCatch(i32) -> i32          a legacy try's catch of it: n + 1
//   legacyRethrow(i32) -> i32        an inner catch rethrows it, and an outer one doubles n
//   legacyDelegate(i32) -> i32       an inner try delegates past a middle try's catch to an outer one, which adds 10
//   catchJs() -> i32                 1 if $jsThrow throws, by catch_all
//   passJs()                         catches $jsThrow's exception by catch_all_ref, and rethrows it by throw_ref
//   catchJsTag() -> externref        the value of $jsThrow's exception, by a catch of $jsTag
//   throwImported(i32)               (throw $tag n)
//   stash(i32)                       keeps throwLocal's exception in the global, by catch_all_ref
//   rethrowStashed()                 (throw_ref (global.get 0))
constexpr const char* kExceptions = "var tag = new WebAssembly.Tag({parameters: ['i32']}); var toThrow = {};"
    "var x = new WebAssembly.Instance(new WebAssembly.Module(bytes('"
    "0061736d0100000001190660017f006000017f60016f0060017f017f6000006000016f022403026a7303746167040000026a73076a735468"
    "726f770004026a73054a53546167040002030c0b00030303030104050000040d030100000606016901d0690b0793010b0a7468726f774c6f"
    "63616c00010a63617463684c6f63616c00020b6c6567616379436174636800030d6c656761637952657468726f7700040e6c656761637944"
    "656c656761746500050763617463684a73000606706173734a7300070a63617463684a7354616700080d7468726f77496d706f7274656400"
    "09057374617368000a0e72657468726f7753746173686564000b0ab9010b0600200008020b1200027f1f7f0100020020001001417f0b0b0b"
    "1000067f20001001417f070241016a0b0b1800067f067f20001001417f07021a09000b070241026c0b0b1d00067f067f067f20001001417f"
    "180107021a41e4000b0702410a6a0b0b120002401f4001020010000b41000f0b41010b10000264691f4001030010000b000b0a0b1000026f"
    "1f400100010010000bd06f0b0b0600200008000b13000264691f40010300200010010b000b24000b050023000a0b"
    "')), {js: {tag, JSTag: WebAssembly.JSTag, jsThrow() { throw toThrow; }}}).exports;";

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("modules compile, instantiate, and export functions") {
    const bool stresses[] = {false, true};
    for (bool stress : stresses) {
        Realm realm(stress);
        // (func (export "add") (param i32 i32) (result i32) local.get 0 local.get 1 i32.add)
        realm.evaluate(R"JS(
            const add = bytes('0061736d0100000001070160027f7f017f030201000707010361646400000a09010700200020016a0b');
            check(WebAssembly.validate(add), 'validate');
            check(!WebAssembly.validate(bytes('0061736d02000000')), 'invalid');
            const module = new WebAssembly.Module(add);
            const exports = WebAssembly.Module.exports(module);
            check(exports.length === 1 && exports[0].name === 'add' && exports[0].kind === 'function', 'descriptors');
            check(WebAssembly.Module.imports(module).length === 0, 'no imports');
            const instance = new WebAssembly.Instance(module);
            check(instance.exports.add(40, 2) === 42, 'call');
            check(instance.exports.add === instance.exports.add, 'identity');
            check(instance.exports.add.length === 2 && instance.exports.add.name === '0', 'name and length');
            check(Object.isFrozen(instance.exports) && Object.getPrototypeOf(instance.exports) === null, 'exports');
            check(Object.prototype.toString.call(module) === '[object WebAssembly.Module]', 'tag');
            check(String(WebAssembly) === '[object WebAssembly]', 'namespace tag');
            throws(() => new WebAssembly.Module(bytes('0061736d0100000001')), WebAssembly.CompileError, 'compile');
            throws(() => WebAssembly.Module(add), TypeError, 'without new');
            const error = new WebAssembly.CompileError('m', {cause: 1});
            check(error instanceof Error && error.message === 'm' && error.cause === 1, 'error');
            check(WebAssembly.CompileError.prototype.name === 'CompileError', 'error name');
            class Sub extends WebAssembly.LinkError {}
            check(new Sub('x') instanceof Sub, 'error subclass');
        )JS");
    }
}

TEST_CASE("v128s and exception references never reach script, and tables that hold no null need a value") {
    // A module of types that script has no values of, and one of tables whose elements are not nullable:
    //
    //   (tag $v (param v128))                 thrower()             (throw $v (v128.const 0))
    //   (global $g (mut exnref) (ref.null))   catchIt() -> exnref   catches thrower's exception, keeps it in $g
    //                                         rethrow()             (throw_ref (global.get $g))
    //   (table $t 1 (ref func) (ref.func $f)) (table $tx 0 (ref extern) ...)
    Realm realm(false);
    realm.evaluate("var a = new WebAssembly.Instance(new WebAssembly.Module(bytes('"
        "0061736d0100000001100460017b006000006000016960017f000304030102010d030100000606016901d0690b072905077468726f7765"
        "720000076361746368497400010772657468726f770002037461670400016703000a31031600fd0c000000000000000000000000000000"
        "0008000b120002691f4001030010000b000b240023000b050023000a0b"
        "'))).exports; var b = new WebAssembly.Instance(new WebAssembly.Module(bytes('"
        "0061736d01000000010f036000017f60017f017f60017f017f030403000102041702400064700001d2000b4000646f00004101fb1cfb1b"
        "0b072005016600000663616c6c497400010669734e756c6c00020174010002747801010a1603040041070b070020001100000b07002000"
        "2500d10b'))).exports;");
    realm.evaluate(R"JS(
        throws(() => a.catchIt(), TypeError, 'an exported function that returns an exnref');
        throws(() => a.g.value, TypeError, "an exnref global's value");
        throws(() => new WebAssembly.Exception(a.tag, [0]), TypeError, 'an exception of a v128 tag');
        throws(() => new WebAssembly.Exception(WebAssembly.JSTag, [1]), TypeError, 'an exception of JSTag');
        let exception;
        try { a.thrower(); } catch (e) { exception = e; }
        throws(() => exception.getArg(a.tag, 0), TypeError, "a v128 argument's value");
        throws(() => b.t.grow(1), TypeError, 'growing a (ref func) table with no value');
        throws(() => b.t.set(0), TypeError, 'setting a (ref func) element to nothing');
        throws(() => b.tx.grow(1), TypeError, 'growing a (ref extern) table with no value');
        check(b.t.length === 1 && b.callIt(0) === 7, 'the table is unchanged');
        check(b.t.grow(1, b.f) === 1 && b.callIt(1) === 7, 'growing it with a value');
    )JS");
}

TEST_CASE("a re-exported import of script is named by how many function imports came before it") {
    Realm realm(true);
    // (import "js" "a" (func)) (import "js" "b" (func)) (export "a" (func 0)) (export "b" (func 1))
    realm.evaluate(R"JS(
        const x = new WebAssembly.Instance(new WebAssembly.Module(bytes(
            '0061736d01000000010401600000020f02026a7301610000026a73016200000709020161000001620001')),
            {js: {a() {}, b() {}}}).exports;
        check(x.a.name === '0' && x.b.name === '1', 'names ' + x.a.name + ' ' + x.b.name);
    )JS");
}

TEST_CASE("an interrupt stops a WebAssembly loop, past every handler of script's") {
    Realm realm(false);
    // (func (export "spin") (loop (br 0)))
    realm.evaluate("var spin = new WebAssembly.Instance(new WebAssembly.Module(bytes("
        "'0061736d0100000001040160000003020100070801047370696e00000a0901070003400c000b0b'))).exports.spin;");
    uint32_t asked = 0;
    prJsHeapSetInterrupt(realm.heap, [](void* PR_NULLABLE context) { return ++*static_cast<uint32_t*>(context) == 3; }, &asked);
    uint32_t scope = prJsScopeBegin(realm.heap);
    PrJsValue result = prJsUndefined();
    CHECK_FALSE(prJsEvaluate(realm.realm, "try { spin(); } catch (e) {} 'caught'", "wasm", 1, &result));
    CHECK(prJsExceptionTerminates(realm.heap));
    prJsHeapSetInterrupt(realm.heap, nullptr, nullptr);
    prJsExceptionTake(realm.heap);
    prJsScopeEnd(realm.heap, scope);
    CHECK(asked == 3);
}

TEST_CASE("what the engine cannot give fails as an error, not as the end of the process") {
    Realm realm(false);
    // The memories below reserve address space for four of them together.
    prWasmStoreSetMaxReserved(prWasmJsStore(realm.heap), 4 * uint64_t(kPrWasmPageSize));
    // A memory reserves address space in a process of 64-bit addresses.
    realm.evaluate(UINTPTR_MAX > UINT32_MAX ? "var reserves = true;" : "var reserves = false;");
    realm.evaluate(R"JS(
        // (table 20000000 funcref) is past the JS API's limit of a table, which does not compile.
        const table = bytes('0061736d01000000040701700080dac409');
        check(!WebAssembly.validate(table), 'table');
        throws(() => new WebAssembly.Module(table), WebAssembly.CompileError, 'table');
        // A function type of 1001 parameters is past the JS API's limit, and one of 1000 is not.
        function params(count) {
            const body = [0x01, 0x60, count & 0x7f | 0x80, count >> 7, ...new Array(count).fill(0x7f), 0x00];
            const length = [body.length & 0x7f | 0x80, body.length >> 7];
            return new Uint8Array([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0, 1, ...length, ...body]);
        }
        check(WebAssembly.validate(params(1000)), 'params 1000');
        check(!WebAssembly.validate(params(1001)), 'params 1001');
        // A global of an (array i32) of 300 elements by array.new_fixed holds 300 operands at once.
        function fixed(count) {
            const init = [];
            for (let i = 0; i < count; ++i)
                init.push(0x41, i & 0x7f | 0x80, i >> 7);
            init.push(0xfb, 0x08, 0x00, count & 0x7f | 0x80, count >> 7, 0x0b);
            const globals = [0x01, 0x64, 0x00, 0x00, ...init];
            const glen = [globals.length & 0x7f | 0x80, globals.length >> 7];
            const exports = [0x01, 0x01, 0x67, 0x03, 0x00];
            return new Uint8Array([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0, 0x01, 0x04, 0x01, 0x5e, 0x7f, 0x00, 0x06, ...glen,
                ...globals, 0x07, exports.length, ...exports]);
        }
        const g = new WebAssembly.Instance(new WebAssembly.Module(fixed(300))).exports.g;
        check(g instanceof WebAssembly.Global, 'fixed');
        // Memories that nothing reaches give their address space back to the memories that need it.
        for (let i = 0; i < 64; ++i)
            new WebAssembly.Memory({initial: 0, maximum: 1});
        // Memories that script keeps hold theirs, so one past the address space is refused where memories reserve it.
        const kept = [];
        try {
            for (let i = 0; i < 5; ++i)
                kept.push(new WebAssembly.Memory({initial: 0, maximum: 1}));
        } catch (e) {
            check(e instanceof RangeError, 'kept: ' + e);
        }
        check(kept.length === (reserves ? 4 : 5), 'kept');
        // A chain of subtypes 64 deep is past the limit, and one 63 deep is not.
        function chain(count) {
            const body = [0x01, 0x4e, count];
            for (let t = 0; t < count; ++t)
                body.push(...(t === 0 ? [0x50, 0x00] : [0x50, 0x01, t - 1]), 0x5f, 0x00);
            const length = [body.length & 0x7f | 0x80, body.length >> 7];
            return new Uint8Array([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0, 1, ...length, ...body]);
        }
        check(WebAssembly.validate(chain(64)), 'depth 63');
        check(!WebAssembly.validate(chain(65)), 'depth 64');
        // (global (ref $a) (array.new_default $a (i32.const 0x7fffffff))) of an (array (mut i64)) traps.
        const array = bytes('0061736d010000000104015e7e01060e0164000041ffffffff07fb07000b');
        throws(() => new WebAssembly.Instance(new WebAssembly.Module(array)), WebAssembly.RuntimeError, 'array');
    )JS");
}

TEST_CASE("arguments convert as Web IDL converts them") {
    Realm realm(false);
    realm.evaluate(R"JS(
        // An Exception's payload and options convert whole before the tag and the count are checked.
        const log = [];
        const tag = new WebAssembly.Tag({parameters: ['i32']});
        function* three() { log.push('a'); yield 1; log.push('b'); yield 2; log.push('c'); }
        const options = {get traceStack() { log.push('options'); return false; }};
        throws(() => new WebAssembly.Exception(tag, three(), options), TypeError, 'count');
        check(log.join() === 'a,b,c,options', 'order ' + log.join());
        log.length = 0;
        throws(() => new WebAssembly.Exception(WebAssembly.JSTag, three(), options), TypeError, 'JSTag');
        check(log.join() === 'a,b,c,options', 'JSTag order ' + log.join());
        // A SharedArrayBuffer is no BufferSource.
        const shared = new SharedArrayBuffer(8);
        throws(() => WebAssembly.validate(shared), TypeError, 'shared');
        throws(() => WebAssembly.validate(new Uint8Array(shared)), TypeError, 'shared view');
        // A tag may take a v128, and a global of v128 is not made from script.
        check(new WebAssembly.Tag({parameters: ['v128']}) instanceof WebAssembly.Tag, 'v128 tag');
        throws(() => new WebAssembly.Global({value: 'v128'}), TypeError, 'v128 global');
    )JS");
}

TEST_CASE("tables of externref and funcref keep their elements") {
    Realm realm(true);
    realm.evaluate(kTables);
    realm.evaluate(R"JS(
        const e = new WebAssembly.Instance(new WebAssembly.Module(m)).exports;
        check(e['get-externref'](0) === null, 'initially null');
        const ref = {};
        e['set-externref'](0, ref);
        check(e['get-externref'](0) === ref, 'round trip');
        e['set-externref'](0, null);
        check(e['get-externref'](0) === null, 'null again');
        e['set-externref'](0, -0);
        check(Object.is(e['get-externref'](0), -0), 'a number keeps its sign');
        check(e['get-funcref'](0) === null, 'funcref null');
        e['set-funcref-from'](0, 1);
        check(e['is_null-funcref'](0) === 0, 'funcref set');
        check(typeof e['get-funcref'](0) === 'function', 'funcref wrapped');
        e['set-funcref'](0, null);
        check(e['get-funcref'](0) === null, 'funcref cleared');
    )JS");
}

TEST_CASE("instantiate settles in a later job") {
    Realm realm(true);
    realm.evaluate(kTables);
    realm.evaluate(R"JS(
        var log = [];
        WebAssembly.instantiate(m).then(r => log.push(r.module instanceof WebAssembly.Module,
            r.instance instanceof WebAssembly.Instance));
        WebAssembly.instantiate(new WebAssembly.Module(m)).then(i => log.push(i instanceof WebAssembly.Instance));
        WebAssembly.compile(bytes('00')).catch(e => log.push(e instanceof WebAssembly.CompileError));
        log.push('first');
    )JS");
    realm.evaluate(R"JS(
        check(log[0] === 'first' && log.length === 5 && log.slice(1).every(v => v === true), 'log ' + log.join());
    )JS");
}

TEST_CASE("memories, globals and tables made by script") {
    Realm realm(true);
    realm.evaluate(R"JS(
        const memory = new WebAssembly.Memory({initial: 1, maximum: 2});
        const buffer = memory.buffer;
        check(buffer.byteLength === 65536 && memory.buffer === buffer, 'buffer');
        check(memory.grow(1) === 1, 'grow');
        check(buffer.byteLength === 0, 'old buffer detached');
        check(memory.buffer.byteLength === 131072, 'new buffer');
        throws(() => memory.grow(1), RangeError, 'grow past maximum');

        const g = new WebAssembly.Global({value: 'i64', mutable: true}, 5n);
        check(g.value === 5n, 'i64 global');
        g.value = -(2n ** 63n);
        check(g.valueOf() === -(2n ** 63n), 'set');
        throws(() => { g.value = 1; }, TypeError, 'a number is no i64');
        throws(() => new WebAssembly.Global({value: 'i32'}, 1).value = 2, TypeError, 'immutable');

        const t = new WebAssembly.Table({element: 'externref', initial: 2});
        check(t.get(0) === undefined, 'externref default');
        t.set(1, 'x');
        check(t.get(1) === 'x' && t.grow(1, null) === 2 && t.length === 3 && t.get(2) === null, 'table');
        throws(() => t.get(3), RangeError, 'past the end');
        const t64 = new WebAssembly.Table({element: 'anyfunc', initial: 1n, address: 'i64'});
        check(t64.length === 1n, 'table64');
        // An i64 address is a BigInt in [0, 2^64), not one modulo 2^64.
        throws(() => t64.get(-1n), TypeError, 'a negative i64 address');
        throws(() => t64.get(2n ** 64n), TypeError, 'an i64 address past 2^64');
        throws(() => t64.get(1), TypeError, 'a number is no i64 address');
    )JS");
}

TEST_CASE("GC objects live while script or the store reaches them, through collections at every safepoint") {
    Realm realm(true);
    realm.evaluate(kGcObjects);
    realm.evaluate(R"JS(
        check(e.length(e.chain(40)) === 40, 'a list in a local, across calls of script');
        const pair = e.operands();
        check(e.i31Of(e.getField(e.first(pair))) === 1 && e.i31Of(e.getField(e.second(pair))) === 2,
            'an operand across a call and an allocation');
        check(e.i31Of(e.getField(e.getField(e.constGlobal()))) === 3, 'a constant expression');

        e.setGlobal(e.make(5));
        for (let i = 0; i < 10; ++i)
            e.make(i);
        check(e.i31Of(e.getField(e.getGlobal())) === 5, 'a global');

        // A young object that only an old one holds lives by the write barrier. Minor collections come between full
        // ones, so a missing barrier shows in some round, where a build with assertions checks each minor collection.
        for (let round = 0; round < 200; ++round) {
            e.refresh(round);
            e.make(-1);
            e.make(-2);
            check(e.i31Of(e.getField(e.getField(e.getGlobal()))) === round, 'a young object in an old one');
        }

        // An object's opaque object is the same one while the object lives, though script let go of it.
        const keys = new WeakMap();
        keys.set(e.getGlobal(), 'kept');
        for (let i = 0; i < 10; ++i)
            e.make(i);
        check(keys.get(e.getGlobal()) === 'kept' && e.getGlobal() === e.getGlobal(), 'identity');

        const held = [e.hostBox({k: 1}), e.hostBox(1.5), e.hostBox('s' + 1), e.hostBox(-0), e.hostBox(7)];
        for (let i = 0; i < 10; ++i)
            e.make(i);
        check(e.hostGet(held[0]).k === 1 && e.hostGet(held[1]) === 1.5 && e.hostGet(held[2]) === 's1' &&
            Object.is(e.hostGet(held[3]), -0) && e.hostGet(held[4]) === 7, 'host values');
    )JS");
}

TEST_CASE("an allocation's collection sees the references among the fields that it takes, after an i32") {
    Realm realm(true);
    // (type $leaf (struct (field i32))) (type $pair (struct (field i32) (field (ref null $leaf)))) f(n) -> i32: the
    // leaf of n is an operand alone while the pair of n and it allocates; a leaf allocated after takes the leaf's cell
    // if the collection freed it. n is an i32 that reads as a host reference if it is traced.
    realm.evaluate(R"JS(
        const f = new WebAssembly.Instance(new WebAssembly.Module(bytes('0061736d010000000111035f017f005f027f0063000060017f017f03020102070501016600000a2401220101630120002000fb0000fb0001210141e300fb00001a2001fb020101fb0200000b'))).exports.f;
        for (let i = 0; i < 10; ++i)
            check(f(510) === 510, 'the leaf lives');
    )JS");
}

TEST_CASE("GC objects that neither script nor the store reaches are freed") {
    Realm realm(false);
    realm.evaluate(kGcObjects);
    realm.evaluate("globalThis.list = e.chain(2000);");
    prJsHeapCollect(realm.heap);
    uint32_t held = prJsHeapStats(realm.heap).cells;
    realm.evaluate("check(e.length(list) === 2000, 'kept'); list = null;");
    prJsHeapCollect(realm.heap);
    CHECK(prJsHeapStats(realm.heap).cells + 2000 <= held);

    realm.evaluate("e.setGlobal(e.chain(1000));");
    prJsHeapCollect(realm.heap);
    held = prJsHeapStats(realm.heap).cells;
    realm.evaluate("e.setGlobal(null);");
    prJsHeapCollect(realm.heap);
    CHECK(prJsHeapStats(realm.heap).cells + 1000 <= held);

    // A cycle through script and the store's objects is garbage once neither reaches it.
    realm.evaluate("globalThis.cycle = {list: e.chain(1000)}; cycle.box = e.hostBox(cycle);");
    prJsHeapCollect(realm.heap);
    held = prJsHeapStats(realm.heap).cells;
    realm.evaluate("cycle = null;");
    prJsHeapCollect(realm.heap);
    CHECK(prJsHeapStats(realm.heap).cells + 1000 <= held);
}

TEST_CASE("instances, memories, tables and imported functions that nothing reaches are freed") {
    Realm realm(false);
    realm.evaluate(kTables);
    // Each instance of kGcObjects imports a script function, which keeps the instance as the instance keeps it: a
    // cycle.
    auto make = [&](uint32_t count) {
        for (uint32_t i = 0; i < count; ++i) {
            realm.evaluate(kGcObjects);
            realm.evaluate(R"JS(
                e = null;
                new WebAssembly.Instance(new WebAssembly.Module(m)).exports['get-funcref'];
                new WebAssembly.Memory({initial: 16}).buffer;
                new WebAssembly.Table({element: 'anyfunc', initial: 4});
            )JS");
        }
        prJsHeapCollect(realm.heap);
        return prJsHeapStats(realm.heap).cells;
    };
    // What the first rounds leave, such as compiled scripts, the later ones share.
    uint32_t settled = make(10);
    CHECK(make(100) <= settled);
}

TEST_CASE("a memory's buffer keeps the memory, and a table's function keeps its instance, through collections") {
    Realm realm(true);
    realm.evaluate(kTables);
    realm.evaluate(R"JS(
        const buffer = new WebAssembly.Memory({initial: 1}).buffer;
        const table = new WebAssembly.Table({element: 'anyfunc', initial: 1});
        (() => {
            const instance = new WebAssembly.Instance(new WebAssembly.Module(m));
            table.set(0, instance.exports['is_null-funcref']);
        })();
        for (let i = 0; i < 100; ++i)
            [{}, {}];
        new Uint8Array(buffer)[100] = 7;
        check(new Uint8Array(buffer)[100] === 7 && buffer.byteLength === 65536, 'the buffer outlives its memory object');
        const f = table.get(0);
        check(f === table.get(0) && f(0) === 1, 'the table keeps the instance and its function object');
    )JS");
}

TEST_CASE("exceptions cross between script and the store's code, and live through collections") {
    const bool stresses[] = {false, true};
    for (bool stress : stresses) {
        Realm realm(stress);
        realm.evaluate(kExceptions);
        realm.evaluate(R"JS(
            check(x.catchLocal(5) === 5, 'try_table');
            check(x.legacyCatch(5) === 6, 'a legacy catch');
            check(x.legacyRethrow(5) === 10, 'rethrow');
            check(x.legacyDelegate(5) === 15, 'delegate');
            check(x.catchJs() === 1, "catch_all of script's exception");
            check(x.catchJsTag() === toThrow, "JSTag's value");

            function thrownBy(f) {
                try { f(); } catch (e) { return e; }
                check(false, 'no exception');
            }
            check(thrownBy(() => x.passJs()) === toThrow, 'throw_ref gives script its value back');
            const imported = thrownBy(() => x.throwImported(7));
            check(imported instanceof WebAssembly.Exception && imported.is(tag) && imported.getArg(tag, 0) === 7,
                "an exception of script's tag");
            check(!Error.isError(imported), 'an exception is no error');

            // A script exception passes through the store's code as itself, and JSTag's catch does not take it.
            toThrow = new WebAssembly.Exception(tag, [3]);
            check(thrownBy(() => x.passJs()) === toThrow, 'an Exception through throw_ref');
            check(thrownBy(() => x.catchJsTag()) === toThrow, 'an Exception past a catch of JSTag');

            // An exception that a global holds lives, and is the same Exception each time it reaches script.
            x.stash(9);
            for (let i = 0; i < 10; ++i)
                x.catchLocal(i);
            const first = thrownBy(() => x.rethrowStashed());
            check(first === thrownBy(() => x.rethrowStashed()) && first instanceof WebAssembly.Exception &&
                !first.is(tag), 'identity');
            throws(() => first.getArg(tag, 0), TypeError, "another tag's argument");
        )JS");
    }
}

TEST_CASE("string builtins read and make strings of any units, and trap past a module's handlers") {
    const bool stresses[] = {false, true};
    for (bool stress : stresses) {
        Realm realm(stress);
        // roundTrip copies a string into an (array (mut i16)) with intoCharCodeArray, and makes a string of the array
        // with fromCharCodeArray; catchLength calls length in a try_table that catches all, returning -1 if it caught.
        realm.evaluate(R"JS(
            const source = bytes(
                '0061736d01000000011f055e770160036f63007f017f600363007f7f01646f60016f017f60016f016f025f030e7761736d3a'
                + '6a732d737472696e6711696e746f43686172436f6465417272617900010e7761736d3a6a732d737472696e671166726f6d'
                + '43686172436f6465417272617900020e7761736d3a6a732d737472696e67066c656e67746800030303020403071b020972'
                + '6f756e645472697000030b63617463684c656e67746800040a34021f01016300200020001002fb07002201410010001a20'
                + '0141002000100210010b120002401f7f010200200010020b0f0b417f0b');
            check(WebAssembly.validate(source, {builtins: ['js-string']}), 'valid');
            check(!WebAssembly.validate(source, {builtins: ['js-string', 'js-string']}), 'a set named twice');
            const module = new WebAssembly.Module(source, {builtins: ['js-string']});
            check(WebAssembly.Module.imports(module).length === 0, 'builtins are not listed');
            const x = new WebAssembly.Instance(module, {}).exports;

            // A rope of text past ASCII, with pairs and lone surrogates, comes back unit for unit.
            let text = '';
            for (let i = 0; i < 200; ++i)
                text += 'aé\u{1F600}' + String.fromCharCode(0xd800 + i) + String.fromCharCode(0xdc00 + i) + 'z';
            text += '\udc00\ud800';
            check(x.roundTrip(text) === text, 'round trip');
            check(x.roundTrip('') === '', 'the empty string');

            // A builtin's trap is no exception of the module's: its catch_all does not take it.
            check(x.catchLength('abc') === 3, 'length');
            let error = null;
            try { x.catchLength(5); } catch (e) { error = e; }
            check(error instanceof WebAssembly.RuntimeError, 'a trap past catch_all');
        )JS");
    }
}

TEST_CASE("promising calls suspend with their frames, and resume in any order through collections") {
    const bool stresses[] = {false, true};
    for (bool stress : stresses) {
        Realm realm(stress);
        //   (type $box (struct (field i32)))
        //   (import "js" "wait" (func $wait (param i32) (result i32)))     a suspending import
        //   (import "js" "tag" (tag $js (param externref)))                JSTag
        //   deep(n) -> i32       n frames, each holding a box of its n, under a call of $wait: the wait's result plus
        //                        the boxes' values
        //   tailWait(n) -> i32   (return_call $wait n)
        //   catching(n) -> i32   $wait's result, or -1 if it threw script's exception
        realm.evaluate(R"JS(
            var waits = [];
            var x = new WebAssembly.Instance(new WebAssembly.Module(bytes(
                '0061736d01000000010e035f017f0060017f017f60016f00021502026a7304776169740001026a7303746167040002030403'
                + '010101071e0304646565700001087461696c576169740002086361746368696e6700030a44032601016300200045047f41e4'
                + '001000052000fb00002101200041016b10012001fb0200006a0b0b0600200012000b1400026f1f7f01000000200010000b0f'
                + '0b1a417f0b')), {js: {
                    wait: new WebAssembly.Suspending(n => new Promise((resolve, reject) => waits.push({resolve, reject}))),
                    tag: WebAssembly.JSTag}}).exports;
            var results = {};
            var thrown = new Error('thrown');
            WebAssembly.promising(x.deep)(3).then(v => results.deep = v);
            WebAssembly.promising(x.tailWait)(7).then(v => results.tail = v, e => results.tailRejected = e);
            WebAssembly.promising(x.catching)(1).then(v => results.caught = v);
            WebAssembly.promising(x.catching)(2).then(v => results.returned = v);
            check(waits.length === 4 && Object.keys(results).length === 0, 'all four wait');
        )JS");
        // Each resumes in a job of its own, in the opposite order, with collections between under stress.
        realm.evaluate(R"JS(
            waits[3].resolve(50);
            waits[2].reject('boom');
        )JS");
        realm.evaluate(R"JS(
            check(results.returned === 50 && results.caught === -1, 'catching: ' + JSON.stringify(results));
            waits[1].reject(thrown);
            // Converting the result runs script, which collects under stress while the frames wait to resume.
            waits[0].resolve({valueOf() { const junk = []; for (let i = 0; i < 64; ++i) junk.push({i}); return 100; }});
        )JS");
        realm.evaluate(R"JS(
            check(results.tailRejected === thrown, 'a rejection of a call in tail position');
            check(results.deep === 106, 'the frames of deep: ' + results.deep);
        )JS");
    }
}

TEST_CASE("a promising call that still waits as the heap goes lets go of its suspension once") {
    Realm realm(false);
    //   (import "js" "wait" (func $wait (param i32) (result i32)))     a suspending import
    //   wait(n) -> i32       (call $wait n)
    realm.evaluate(R"JS(
        var x = new WebAssembly.Instance(new WebAssembly.Module(bytes(
            '0061736d0100000001060160017f017f020b01026a730477616974000003020100070801047761697400010a0801060020001000'
            + '0b')), {js: {wait: new WebAssembly.Suspending(n => new Promise(() => {}))}}).exports;
        WebAssembly.promising(x.wait)(1);
    )JS");
}

TEST_CASE("a table's and a global's references that script sets live through minor collections once they are old") {
    Realm realm(false);
    uint32_t scope = prJsScopeBegin(realm.heap);
    PrJsObject* gc = prJsObjectCreateFunction(realm.realm, "gc", 0, collectFull, nullptr);
    prJsObjectDefine(realm.heap, prJsRealmGlobal(realm.realm), "gc", prJsObjectValue(gc), PrJsAttribute_Hidden);
    prJsScopeEnd(realm.heap, scope);
    // The table, the grown table and the global are old once full collections ran, and then hold young objects that
    // nothing else reaches, while minor collections run.
    realm.evaluate(R"JS(
        const table = new WebAssembly.Table({element: 'externref', initial: 1});
        const global = new WebAssembly.Global({value: 'externref', mutable: true}, null);
        const grown = new WebAssembly.Table({element: 'externref', initial: 0});
        gc();
        gc();
        (() => {
            table.set(0, {v: 1, s: 'a' + Math.random()});
            global.value = {v: 2, s: 'b' + Math.random()};
            grown.grow(1, {v: 3, s: 'c' + Math.random()});
        })();
        let junk = [];
        for (let i = 0; i < 300000; ++i) {
            junk.push({i});
            if (junk.length > 1000)
                junk = [];
        }
        check(table.get(0).v === 1 && global.value.v === 2 && grown.get(0).v === 3, 'the references lived');
    )JS");
}
