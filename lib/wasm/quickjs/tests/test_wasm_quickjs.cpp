// The WebAssembly namespace, driven from script over modules given as bytes.

#include "pr/quickjs_binding.h"
#include "pr/wasm_quickjs.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Runs `source`, and fails the test with the message of an exception that it throws.
void evaluate(JSContext* ctx, const char* source) {
    JSValue result = JS_Eval(ctx, source, PrStringView(source).size, "wasm", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(result)) {
        JSValue error = JS_GetException(ctx);
        const char* text = JS_ToCString(ctx, error);
        JSValue stack = JS_GetPropertyStr(ctx, error, "stack");
        const char* trace = JS_ToCString(ctx, stack);
        INFO(String(PrStringView(text != nullptr ? text : "exception")));
        INFO(String(PrStringView(trace != nullptr ? trace : "")));
        CHECK(false);
        JS_FreeCString(ctx, trace);
        JS_FreeCString(ctx, text);
        JS_FreeValue(ctx, stack);
        JS_FreeValue(ctx, error);
    }
    JS_FreeValue(ctx, result);
}

// A runtime and a realm with the namespace bound, and helpers for the scripts.
struct Realm {
    JSRuntime* runtime = jsRuntimeCreate();
    JSContext* ctx = jsContextCreate(runtime);

    Realm() {
        prJsWasmBind(ctx);
        evaluate(ctx, R"JS(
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
        JS_FreeContext(ctx);
        jsRuntimeDestroy(runtime);
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("modules compile, instantiate, and export functions") {
    Realm realm;
    // (func (export "add") (param i32 i32) (result i32) local.get 0 local.get 1 i32.add)
    evaluate(realm.ctx, R"JS(
        const add = bytes('0061736d0100000001070160027f7f017f030201000707010361646400000a09010700200020016a0b');
        check(WebAssembly.validate(add), 'validate');
        check(!WebAssembly.validate(bytes('0061736d02000000')), 'invalid');
        const module = new WebAssembly.Module(add);
        const exports = WebAssembly.Module.exports(module);
        check(exports.length === 1 && exports[0].name === 'add' && exports[0].kind === 'function', 'descriptors');
        const instance = new WebAssembly.Instance(module);
        check(instance.exports.add(40, 2) === 42, 'call');
        check(instance.exports.add === instance.exports.add, 'identity');
        check(instance.exports.add.length === 2 && instance.exports.add.name === '0', 'name and length');
        check(Object.isFrozen(instance.exports) || !Object.isExtensible(instance.exports), 'exports');
        throws(() => new WebAssembly.Module(bytes('0061736d0100000001')), WebAssembly.CompileError, 'compile');
        check(new WebAssembly.CompileError('m') instanceof Error, 'error class');
        check(WebAssembly.CompileError.prototype.name === 'CompileError', 'error name');
    )JS");
}

TEST_CASE("tables of externref and funcref keep their elements") {
    Realm realm;
    // table_set.wast's module: an externref table and a funcref table, with getters and setters of each.
    evaluate(realm.ctx, R"JS(
        const m = bytes('0061736d0100000001a2808080000760000060017f016f60017f017060027f6f0060027f700060027f7f0060017f017f0388808080000700010203040506048780808000026f000170000207e280808000060d6765742d65787465726e72656600010b6765742d66756e6372656600020d7365742d65787465726e72656600030b7365742d66756e637265660004107365742d66756e637265662d66726f6d00050f69735f6e756c6c2d66756e63726566000609898080800001020141010b0001000ad380808000078280808000000b868080800000200025000b868080800000200025010b8880808000002000200126000b8880808000002000200126010b8a808080000020002001250126010b87808080000020001002d10b');
        const e = new WebAssembly.Instance(new WebAssembly.Module(m)).exports;
        check(e['get-externref'](0) === null, 'initially null');
        const ref = {};
        e['set-externref'](0, ref);
        check(e['get-externref'](0) === ref, 'round trip');
        e['set-externref'](0, null);
        check(e['get-externref'](0) === null, 'null again');
        check(e['get-funcref'](0) === null, 'funcref null');
        e['set-funcref-from'](0, 1);
        check(e['is_null-funcref'](0) === 0, 'funcref set');
        check(typeof e['get-funcref'](0) === 'function', 'funcref wrapped');
        e['set-funcref'](0, null);
        check(e['get-funcref'](0) === null, 'funcref cleared');
    )JS");
}

TEST_CASE("calls made from promise jobs") {
    Realm realm;
    evaluate(realm.ctx, R"JS(
        const m = bytes('0061736d0100000001a2808080000760000060017f016f60017f017060027f6f0060027f700060027f7f0060017f017f0388808080000700010203040506048780808000026f000170000207e280808000060d6765742d65787465726e72656600010b6765742d66756e6372656600020d7365742d65787465726e72656600030b7365742d66756e637265660004107365742d66756e637265662d66726f6d00050f69735f6e756c6c2d66756e63726566000609898080800001020141010b0001000ad380808000078280808000000b868080800000200025000b868080800000200025010b8880808000002000200126000b8880808000002000200126010b8a808080000020002001250126010b87808080000020001002d10b');
        var log = [];
        let chain = Promise.resolve();
        const inst = WebAssembly.instantiate(new WebAssembly.Module(m), {});
        function call(name, args) { return Promise.all([inst, chain]).then(v => v[0].exports[name](...args)); }
        function step(action) { chain = Promise.all([action(), chain]).then(v => log.push(v[0])); }
        const h = {[Symbol('h')]: 1};
        step(() => call('get-externref', [0]));
        step(() => call('set-externref', [0, h]));
        step(() => call('get-externref', [0]));
        step(() => call('set-externref', [0, null]));
        step(() => call('get-externref', [0]));
        step(() => call('get-funcref', [0]));
    )JS");
    for (;;) {
        JSContext* job = nullptr;
        if (JS_ExecutePendingJob(realm.runtime, &job) <= 0)
            break;
    }
    evaluate(realm.ctx, R"JS(
        check(log.length === 6, 'all ran: ' + log.length);
        check(log[0] === null && log[1] === undefined && log[2] === h && log[4] === null && log[5] === null,
            'results ' + log.map(String).join());
    )JS");
}

TEST_CASE("memories, globals and tables made by script") {
    Realm realm;
    evaluate(realm.ctx, R"JS(
        const memory = new WebAssembly.Memory({initial: 1, maximum: 2});
        const buffer = memory.buffer;
        check(buffer.byteLength === 65536 && memory.buffer === buffer, 'buffer');
        check(memory.grow(1) === 1, 'grow');
        check(buffer.byteLength === 0, 'old buffer detached');
        check(memory.buffer.byteLength === 131072, 'new buffer');
        throws(() => memory.grow(1), RangeError, 'grow past maximum');

        const g = new WebAssembly.Global({value: 'i64', mutable: true}, 5n);
        check(g.value === 5n, 'i64 global');
        g.value = 7n;
        check(g.valueOf() === 7n, 'set');
        throws(() => new WebAssembly.Global({value: 'i32'}, 1).value = 2, TypeError, 'immutable');

        const t = new WebAssembly.Table({element: 'externref', initial: 2});
        check(t.get(0) === undefined, 'externref default');
        t.set(1, 'x');
        check(t.get(1) === 'x' && t.grow(1, null) === 2 && t.length === 3 && t.get(2) === null, 'table');
        throws(() => t.get(3), RangeError, 'past the end');
        const t64 = new WebAssembly.Table({element: 'anyfunc', initial: 1n, address: 'i64'});
        check(t64.length === 1n, 'table64');
    )JS");
}
