// Scripts run end to end: the parser, the compiler, the interpreter and the builtins, checked by the text of what each
// script evaluates to.

#include "pr/js.h"
#include "pr/js_serialize.h"
#include "pr/time_zones.h"

#include "js/src/js_heap.h"
#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// The limits that tests lower a heap's to, which a script reaches in microseconds: a string of a megaunit, and a native
// stack that still holds the frames of a script's own run on every platform.
constexpr uint32_t kTestStringLength = 1u << 20;
constexpr size_t kTestStackSize = 256 * 1024;

// A realm whose scripts the test runs, each evaluated to the text of its completion value, or of what it threw.
struct Scripts {
    PrJsHeap* heap;
    PrJsRealm* realm;

    // Under stress, the heap collects at every safepoint, so a value that the engine fails to root is freed while it is
    // in use.
    explicit Scripts(bool stress = false) {
        heap = prJsHeapCreate(manualClock());
        jsHeapSetCollectAlways(reinterpret_cast<JsHeap*>(heap), stress);
        realm = prJsRealmCreate(heap, nullptr);
    }

    ~Scripts() {
        prJsHeapDestroy(heap);
    }

    // Lowers the heap's limits (PrJsHeapLimits), so that a script reaches them at once.
    void limitStrings(uint32_t maxStringLength) {
        PrJsHeapLimits limits = prJsHeapLimits(heap);
        limits.maxStringLength = maxStringLength;
        prJsHeapSetLimits(heap, &limits);
    }
    void limitStack(size_t nativeStackSize) {
        PrJsHeapLimits limits = prJsHeapLimits(heap);
        limits.nativeStackSize = nativeStackSize;
        prJsHeapSetLimits(heap, &limits);
    }
    void limitBacktrack(size_t maxRegexBacktrackBytes) {
        PrJsHeapLimits limits = prJsHeapLimits(heap);
        limits.maxRegexBacktrackBytes = maxRegexBacktrackBytes;
        prJsHeapSetLimits(heap, &limits);
    }

    PrRawString run(PrStringView source) {
        uint32_t scope = prJsScopeBegin(heap);
        PrJsValue value = prJsUndefined();
        PrRawString text = prRawStringNull();
        if (!prJsEvaluate(realm, source, "test", 1, &value)) {
            PrJsValue exception = prJsExceptionTake(heap);
            PrStringView message = "?";
            if (!prJsValueToString(realm, exception, &message))
                prJsExceptionTake(heap);
            text = prRawStringCopy("throws ");
            prRawStringAppend(&text, message);
        } else {
            PrStringView view = "unprintable";
            if (!prJsValueToString(realm, value, &view))
                prJsExceptionTake(heap);
            text = prRawStringCopy(view);
        }
        // The jobs that the script queued run after it, as a host's event loop runs them; what they leave shows in the
        // next script.
        while (prJsHeapRunJob(heap, nullptr)) {
            if (prJsExceptionPending(heap))
                prJsExceptionTake(heap);
        }
        prJsScopeEnd(heap, scope);
        return text;
    }
};

// Evaluates `source` in `script`, and checks the text of its completion.
#define CHECK_SCRIPT(script, source, expected)                                                                         \
    do {                                                                                                               \
        PrRawString result_ = (script).run(source);                                                                    \
        CHECK_MESSAGE(prRawStringView(&result_) == PrStringView(expected), source, " gives ",                          \
            prRawStringView(&result_));                                                                                \
        prRawStringReset(&result_);                                                                                    \
    } while (false)

bool add(void* context, PrJsCall* call) {
    (void)context;
    double sum = 0;
    for (uint32_t i = 0; i < prJsCallArgCount(call); ++i) {
        PrJsValue value = prJsCallArg(call, i);
        if (!prJsValueIsNumber(value))
            return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "add takes numbers");
        sum += prJsValueNumber(value);
    }
    return prJsCallReturn(call, prJsNumber(sum));
}

// Stops script after a number of questions.
bool interruptAfter(void* context) {
    uint32_t* remaining = static_cast<uint32_t*>(context);
    return *remaining == 0 || --*remaining == 0;
}

// The hooks of an observable array of positive numbers, which log each value that they set or delete on the owner's
// arrays `steps`, as [value, index], a deleted value negated, and `removed`.
bool positive(PrJsRealm* realm, PrJsValue owner, PrJsValue value, PrJsValue* out) {
    (void)owner;
    double number = 0;
    if (!prJsValueToNumber(realm, value, &number))
        return false;
    if (!(number > 0))
        return prJsThrowError(realm, PrJsErrorKind_RangeError, "not positive");
    *out = prJsNumber(number);
    return true;
}

bool record(PrJsRealm* realm, PrJsValue owner, PrStringView name, double value, uint32_t index) {
    PrJsValue log = prJsUndefined();
    if (!prJsValueProperty(realm, owner, name, &log))
        return false;
    PrJsObject* entry = prJsObjectCreateArray(realm);
    prJsArrayPush(entry, prJsNumber(value));
    prJsArrayPush(entry, prJsNumber(index));
    prJsArrayPush(prJsValueObject(log), prJsObjectValue(entry));
    return true;
}

bool logSet(PrJsRealm* realm, PrJsValue owner, PrJsValue value, uint32_t index) {
    return record(realm, owner, "steps", prJsValueNumber(value), index);
}

bool logRemoved(PrJsRealm* realm, PrJsValue owner, PrJsValue value, uint32_t index) {
    return record(realm, owner, "removed", prJsValueNumber(value), index) &&
        record(realm, owner, "steps", -prJsValueNumber(value), index);
}

constexpr PrJsObservableArrayHooks kPositiveHooks = {.convert = positive, .set = logSet, .remove = logRemoved};

// A cell of the tests': a value and another cell, which it reaches.
struct TestCell {
    PrJsValue value;
    void* PR_NULLABLE next;
};

void traceTestCell(void* cell, PrJsTracer* tracer) {
    TestCell* test = static_cast<TestCell*>(cell);
    prJsTracerVisit(tracer, test->value);
    prJsTracerVisitCell(tracer, test->next);
}

constexpr PrJsCellClass kTestCellClass = {.traceFn = traceTestCell};

TestCell* createTestCell(PrJsHeap* heap) {
    return static_cast<TestCell*>(prJsCellCreate(heap, &kTestCellClass, sizeof(TestCell)));
}

// The data that the cell test's heap keeps, which reaches one cell.
struct TestData {
    void* PR_NULLABLE cell;
};

void traceTestData(void* data, PrJsTracer* tracer) {
    prJsTracerVisitCell(tracer, static_cast<TestData*>(data)->cell);
}

void destroyTestData(void*) {}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("expressions and operators") {
    Scripts s;
    CHECK_SCRIPT(s, "1 + 2 * 3", "7");
    CHECK_SCRIPT(s, "(1 + 2) * 3 - 4 / 2", "7");
    CHECK_SCRIPT(s, "7 % 3 + 2 ** 10", "1025");
    CHECK_SCRIPT(s, "-7 % 3", "-1");
    CHECK_SCRIPT(s, "0.1 + 0.2", "0.30000000000000004");
    CHECK_SCRIPT(s, "1 / 0", "Infinity");
    CHECK_SCRIPT(s, "1e21", "1e+21");
    CHECK_SCRIPT(s, "123456789012345680000", "123456789012345680000");
    CHECK_SCRIPT(s, "0.000001", "0.000001");
    CHECK_SCRIPT(s, "1e-7", "1e-7");
    CHECK_SCRIPT(s, "'a' + 1 + 2", "a12");
    CHECK_SCRIPT(s, "1 + 2 + 'a'", "3a");
    CHECK_SCRIPT(s, "'3' * '4'", "12");
    CHECK_SCRIPT(s, "5 & 3 | 8 ^ 1", "9");
    CHECK_SCRIPT(s, "-1 >>> 28", "15");
    CHECK_SCRIPT(s, "1 << 31", "-2147483648");
    CHECK_SCRIPT(s, "~5", "-6");
    CHECK_SCRIPT(s, "1 < 2 && 'b' > 'a'", "true");
    CHECK_SCRIPT(s, "null == undefined && null !== undefined", "true");
    CHECK_SCRIPT(s, "'1' == 1 && '1' !== 1", "true");
    CHECK_SCRIPT(s, "NaN == NaN", "false");
    CHECK_SCRIPT(s, "0 || 'x'", "x");
    CHECK_SCRIPT(s, "null ?? 'y'", "y");
    CHECK_SCRIPT(s, "1 ? 'a' : 'b'", "a");
    CHECK_SCRIPT(s, "typeof 1 + typeof 'a' + typeof undefined + typeof null + typeof {} + typeof function () {}",
        "numberstringundefinedobjectobjectfunction");
    CHECK_SCRIPT(s, "typeof notDeclared", "undefined");
    CHECK_SCRIPT(s, "void 0", "undefined");
    CHECK_SCRIPT(s, "var i = 1; i++ + ++i", "4");
    CHECK_SCRIPT(s, "var j = 10; j -= 3; j *= 2; j", "14");
    CHECK_SCRIPT(s, "`a${1 + 1}b${'c'}`", "a2bc");
    CHECK_SCRIPT(s, "'\\u0041\\x42\\n'.length", "3");
}

TEST_CASE("variables, scopes and closures") {
    Scripts s;
    CHECK_SCRIPT(s, "var x = 1; { let x = 2; } x", "1");
    CHECK_SCRIPT(s, "const c = 3; c", "3");
    CHECK_SCRIPT(s, "const d = 3; d = 4", "throws TypeError: d is a constant");
    CHECK_SCRIPT(s, "{ e; let e = 1; }", "throws ReferenceError: e is not initialized");
    CHECK_SCRIPT(s, "missing", "throws ReferenceError: missing is not defined");
    CHECK_SCRIPT(s, "let shared = 1; shared", "1");
    CHECK_SCRIPT(s, "shared + 1", "2");
    CHECK_SCRIPT(s, "'shared' in globalThis", "false");
    CHECK_SCRIPT(s, "let shared = 2", "throws SyntaxError: shared is already declared");
    CHECK_SCRIPT(s, "function early() { return later; } early()", "throws ReferenceError: later is not defined");
    CHECK_SCRIPT(s, "early(); let later = 1", "throws ReferenceError: later is not initialized");
    CHECK_SCRIPT(s, "function counter() { var n = 0; return function () { return ++n; }; }"
        "var f = counter(); f(); f(); f()", "3");
    CHECK_SCRIPT(s, "var fs = []; for (let i = 0; i < 3; i++) fs.push(() => i); fs.map(f => f()).join()", "0,1,2");
    CHECK_SCRIPT(s, "var gs = []; for (var i = 0; i < 3; i++) gs.push(() => i); gs.map(f => f()).join()", "3,3,3");
    CHECK_SCRIPT(s, "hoisted(); function hoisted() { return 'h'; }", "h");
    CHECK_SCRIPT(s, "(function (a, b = a + 1, ...rest) { return [a, b, rest.length]; })(1).join()", "1,2,0");
    CHECK_SCRIPT(s, "(function () { return arguments.length + arguments[1]; })(1, 2, 3)", "5");
    // A parameter, a function or a lexical declaration named arguments replaces the arguments object; a var keeps it.
    CHECK_SCRIPT(s, "(function () { const arguments = [7]; return arguments[0]; })(1)", "7");
    CHECK_SCRIPT(s, "(function (arguments) { return arguments; })(8, 9)", "8");
    CHECK_SCRIPT(s, "(function () { function arguments() {} return typeof arguments; })(1)", "function");
    CHECK_SCRIPT(s, "(function () { var arguments; return arguments.length; })(1, 2)", "2");
    CHECK_SCRIPT(s, "(function (a) { let a = 1; })", "throws SyntaxError: a name is declared twice (line 1)");
    CHECK_SCRIPT(s, "var o = { v: 1, f() { return () => this.v; } }; o.f()()", "1");
    CHECK_SCRIPT(s, "(function () { 'use strict'; return this; })()", "undefined");
    CHECK_SCRIPT(s, "(function () { return typeof this; })()", "object");
    CHECK_SCRIPT(s, "globalThis.g1 = 5; g1", "5");
    CHECK_SCRIPT(s, "var fact = function f(n) { return n <= 1 ? 1 : n * f(n - 1); }; fact(10)", "3628800");
}

TEST_CASE("a break or continue out of a block that disposes reaches its loop, and disposes on the way") {
    Scripts s;
    CHECK_SCRIPT(s, "var log = []; for (const x of [1, 2]) { using r = {[Symbol.dispose]() { log.push('d' + x); }};"
        " break; } log.join()", "d1");
    CHECK_SCRIPT(s, "var cases = []; switch (1) { case 1: { using r = {[Symbol.dispose]() { cases.push('d'); }};"
        " break; } } cases.push('after'); cases.join()", "d,after");
    CHECK_SCRIPT(s, "var n = 0, disposed = 0; while (n < 3) { n++; using r = {[Symbol.dispose]() { disposed++; }};"
        " if (n < 3) continue; } [n, disposed].join()", "3,3");
    CHECK_SCRIPT(s, "(function () { for (;;) { using r = {[Symbol.dispose]() {}}; break; } return 'out'; })()", "out");
}

TEST_CASE("builtins take more values than the registers of a call stack held, which a sort or a list keeps") {
    Scripts s;
    // Enough values that the stack commits more of its reservation for them, a chunk at a time.
    CHECK_SCRIPT(s, "var a = []; for (var i = 0; i < 200000; i++) a.push(200000 - i); a.sort((x, y) => x - y);"
        " [a[0], a[a.length - 1]].join()", "1,200000");
    CHECK_SCRIPT(s, "Math.max.apply(null, new Array(200000).fill(1))", "1");
    CHECK_SCRIPT(s, "new Float64Array(new Array(200000).fill(2)).filter(() => true).length", "200000");
    CHECK_SCRIPT(s, "Uint8Array.from(new Array(200000).fill(3)).length", "200000");
}

TEST_CASE("a string that would pass the longest throws a RangeError where script makes it") {
    Scripts s;
    // Doubling a rope costs nothing, so only the length stops it.
    CHECK_SCRIPT(s, "var rope = 'x'.repeat(65); try { for (var i = 0; i < 26; i++) rope = rope + rope; 'made' }"
        " catch (e) { e instanceof RangeError }", "true");
    CHECK_SCRIPT(s, "try { rope.concat(rope); 'made' } catch (e) { e instanceof RangeError }", "true");
    CHECK_SCRIPT(s, "try { `${rope}${rope}`; 'made' } catch (e) { e instanceof RangeError }", "true");
    CHECK_SCRIPT(s, "try { 'abcd'.repeat(1 << 28); 'made' } catch (e) { e instanceof RangeError }", "true");
    CHECK_SCRIPT(s, "try { 'a'.padStart(2 ** 30); 'made' } catch (e) { e instanceof RangeError }", "true");
    // The rope doubled for as long as it fit in the longest length, which the platform's address size sets.
    uint64_t length = 65;
    while (length * 2 <= kPrJsMaxStringLength)
        length *= 2;
    char digits[kPrU64TextMaxBytes];
    CHECK_SCRIPT(s, "rope.length", (PrStringView{digits, prU64FormatDecimal(length, digits)}));
}

TEST_CASE("strings of surrogate halves search, join and fill templates") {
    Scripts s;
    // A needle that ends in a lone surrogate matches the half of a pair, and a string built a unit at a time stays a
    // rope.
    CHECK_SCRIPT(s, "var a = 'a'.repeat(20000); [a.indexOf(a.slice(0, 10000) + '\\ud800'), "
        "('x\\ud83d\\ude00y').indexOf('\\ud83d'), ('x\\ud83d\\ude00y\\ud83d').lastIndexOf('\\ud83d')].join()", "-1,1,4");
    CHECK_SCRIPT(s, "var text = '\\ud83d\\ude00'.repeat(10000); var built = '';"
        "for (var i = 0; i < text.length; i++) built += String.fromCharCode(text.charCodeAt(i));"
        "[built === text, built.codePointAt(2) === 0x1f600].join()", "true,true");
    CHECK_SCRIPT(s, "'a'.replace(/(?<x>a)/, '$<'.repeat(30000)).length", "60000");
    // A decimal exponent makes up for a run of digits of any length.
    CHECK_SCRIPT(s, "[Number('0.' + '0'.repeat(100000) + '1e100001'), Number('1' + '0'.repeat(100000) + 'e-100000')]"
        ".join()", "1,1");
}

TEST_CASE("a frame's line in a stack is where it called, through a getter or a conversion too") {
    Scripts s;
    CHECK_SCRIPT(s, "var o = { get x() { return new Error().stack; } };\nfunction f() {\nMath.abs(1);\nreturn o.x;\n}\n"
        "f().split('\\n')[2].match(/:(\\d+)\\)/)[1]", "4");
    CHECK_SCRIPT(s, "var v = { valueOf() { return new Error().stack; } };\nfunction g() {\nMath.abs(1);\nreturn '' + v;\n}\n"
        "g().split('\\n')[2].match(/:(\\d+)\\)/)[1]", "4");
    // The instructions whose common case records nothing record themselves before they call into script. The operands
    // are a function's own, which no instruction of the line before the step loads.
#define STACK_LINE_OF(step)                                                                                \
    "var st; var v = { valueOf() { st = new Error().stack; return 0; } }; "                               \
    "var o = { get 0() { st = new Error().stack; return 0; }, set 1(x) { st = new Error().stack; } };\n" \
    "function h(v, o) {\nMath.abs(1);\n" step ";\n}\nh(v, o); st.split('\\n')[2].match(/:(\\d+)\\)/)[1]"
    const char* const scripts[] = {
        STACK_LINE_OF("v - 1"), STACK_LINE_OF("v + 1"), STACK_LINE_OF("-v"),
        STACK_LINE_OF("var b = v < 1"), STACK_LINE_OF("if (v < 1) {}"), STACK_LINE_OF("o[0]"),
        STACK_LINE_OF("o[1] = 0"), STACK_LINE_OF("++v")
    };
#undef STACK_LINE_OF
    for (const char* script : scripts) {
        CAPTURE(script);
        CHECK_SCRIPT(s, script, "4");
    }
}

TEST_CASE("a replace whose lastIndex compiles another pattern takes the match's groups from that pattern") {
    Scripts s;
    CHECK_SCRIPT(s, "var re = /(a)(b)(c)(d)/; re.lastIndex = {valueOf() { re.compile('x'); return 0; }};"
        "'zzxzz'.replace(re, function () { return '[' + [...arguments].join() + ']'; })", "zz[x,2,zzxzz]zz");
}

TEST_CASE("a proxy revoked while its trap is read goes on with the target and handler it had, under collection") {
    Scripts s(true);
    CHECK_SCRIPT(s, "var r = Proxy.revocable([{v: 7}], {get get() { r.revoke(); r = null; [{}, {}, {}];"
        " return undefined; }}); r.proxy[0].v", "7");
    CHECK_SCRIPT(s, "var self = null, handler = {get get() { q.revoke(); return function () { self = this; }; }};"
        " var q = Proxy.revocable({}, handler); q.proxy.x; self === handler", "true");
}

TEST_CASE("a backreference ends where the subject's elements end, whose sizes can differ from the group's") {
    Scripts s;
    // The Kelvin sign takes three bytes and folds to k, which takes one.
    CHECK_SCRIPT(s, "JSON.stringify(/(K)\\1/iu.exec('\\u212Akab'))", "[\"Kk\",\"K\"]");
    CHECK_SCRIPT(s, "JSON.stringify(/(k)\\1(.)/iu.exec('k\\u212Ax'))", "[\"kKx\",\"k\",\"x\"]");
    CHECK_SCRIPT(s, "JSON.stringify(/(?<=(\\u212A)\\1)x/iu.exec('\\u212Akx'))", "[\"x\",\"k\"]");
    // Half of a pair and a lone surrogate are the same unit in different sizes.
    CHECK_SCRIPT(s, "/(.).\\1(.)/.exec('\\u{1F600}\\uD83D')", "null");
    CHECK_SCRIPT(s, "/(.).\\1/.exec('\\u{1F600}\\uD83D')[0].length", "3");
}

TEST_CASE("what a class or for-in stores after script that collects survives minor collections") {
    // Under stress, each safepoint of the churn collects.
    Scripts s(true);
    CHECK_SCRIPT(s, "function churn() { let junk = []; for (let i = 0; i < 20; i++) junk.push({i}); }"
        "function key(k) { churn(); return k; }"
        "function accessors() { return class { static get x() { return this._v; } static [key('y')]() {}"
        " static set x(v) { this._v = v * 2; } }; }"
        "function fields() { return class { [key('a')] = 1; b = (() => 42)(); c = [1, 2, 3]; }; }"
        "var made = []; for (let n = 0; n < 20; n++) made.push([accessors(), fields()]);for (let n = 0; n < 20; n++) churn();"
        "var sum = 0; for (const [A, F] of made) { A.x = 21; const o = new F(); sum += A.x + o.b + o.c.length; } sum", "1740");
    CHECK_SCRIPT(s, "var target = {}; for (let i = 0; i < 100; i++) target[i] = i;"
        "var p = new Proxy(target, {getOwnPropertyDescriptor(t, k) { churn(); return Reflect.getOwnPropertyDescriptor(t, k); }});"
        "var keys = 0; for (const k in p) { churn(); keys += Number(k); } keys", "4950");
}

TEST_CASE("a store that a prototype's setter or proxy turned into an own property keeps calling them") {
    Scripts s;
    CHECK_SCRIPT(s, "var calls = 0; var proto = {set x(v) { calls++; Object.defineProperty(this, 'x', {value: v,"
        " writable: true, enumerable: true, configurable: true}); }};"
        "function store(o, v) { o.x = v; } for (let i = 0; i < 5; i++) store(Object.create(proto), i); calls", "5");
    CHECK_SCRIPT(s, "var traps = 0; var handler = {set(t, k, v, r) { traps++; Object.defineProperty(r, k, {value: v,"
        " writable: true, enumerable: true, configurable: true}); return true; }};"
        "var viaProxy = Object.create(new Proxy({}, handler));"
        "function put(o) { o.y = 1; } for (let i = 0; i < 5; i++) put(Object.create(viaProxy)); traps", "5");
}

TEST_CASE("code and objects that nest past the native stack throw a RangeError, and a long chain of operators compiles") {
    // The chains compile in a stack that their length would pass, were it recursion.
    Scripts s;
    s.limitStack(kTestStackSize);
    CHECK_SCRIPT(s, "try { eval('['.repeat(20000) + ']'.repeat(20000)); 'parsed' } catch (e) { e instanceof RangeError }",
        "true");
    CHECK_SCRIPT(s, "try { eval('{'.repeat(20000) + '}'.repeat(20000)); 'parsed' } catch (e) { e instanceof RangeError }",
        "true");
    CHECK_SCRIPT(s, "try { eval('let ' + '['.repeat(20000) + 'a' + ']'.repeat(20000) + ' = [];'); 'parsed' }"
        " catch (e) { e instanceof RangeError }", "true");
    CHECK_SCRIPT(s, "eval('1' + '+1'.repeat(20000))", "20001");
    CHECK_SCRIPT(s, "[eval('0' + '||0'.repeat(20000) + '||7'), eval('1' + '&&1'.repeat(20000) + ' ? 8 : 9'),"
        "eval('null' + '??null'.repeat(20000) + '??6')].join()", "7,8,6");
    CHECK_SCRIPT(s, "var bound = function () {}; for (let i = 0; i < 20000; i++) bound = bound.bind(null);"
        "[() => bound(), () => new bound(), () => ({}) instanceof bound].map(f => { try { f(); return 'ran'; }"
        " catch (e) { return e instanceof RangeError; } }).join()", "true,true,true");
    CHECK_SCRIPT(s, "var proxy = []; for (let i = 0; i < 20000; i++) proxy = new Proxy(proxy, {});"
        "try { proxy.length; 'read' } catch (e) { e instanceof RangeError }", "true");
    CHECK_SCRIPT(s, "var nested = []; for (let i = 0; i < 20000; i++) nested = [nested];"
        "try { JSON.stringify(nested); 'written' } catch (e) { e instanceof RangeError }", "true");
}

TEST_CASE("an arrow's parameters read templates and regular expressions as any expression does") {
    Scripts s;
    CHECK_SCRIPT(s, "var g = () => 'g'; ((a = `${g()}x`) => a)()", "gx");
    CHECK_SCRIPT(s, "((a = /[)]/) => a.source)()", "[)]");
    CHECK_SCRIPT(s, "((a = /\\)/, b = 2) => a.source + b)()", "\\)2");
    CHECK_SCRIPT(s, "((a = `${`${'(('}`}`) => a)()", "((");
    CHECK_SCRIPT(s, "(async (a = /=>/) => a.source)() instanceof Promise", "true");
    CHECK_SCRIPT(s, "var q = (1) / 2 / (3); q", "0.16666666666666666");
}

TEST_CASE("a waiter of Atomics.waitAsync is woken at its element after a grow that moves the buffer's bytes") {
    Scripts s;
    CHECK_SCRIPT(s, "globalThis.log = []; const buffer = new SharedArrayBuffer(8, {maxByteLength: 1 << 20});"
        " const array = new Int32Array(buffer); Atomics.waitAsync(array, 1, 0).value.then(v => log.push(v));"
        " buffer.grow(1 << 20); log.push(Atomics.notify(array, 0), Atomics.notify(array, 1)); 0", "0");
    CHECK_SCRIPT(s, "log.join()", "0,1,ok");
}

TEST_CASE("a chain of bound functions or proxies that a job begins throws as the native stack runs out") {
    Scripts s;
    s.limitStack(kTestStackSize);
    CHECK_SCRIPT(s, "globalThis.log = []; var bound = function () {}; for (let i = 0; i < 20000; ++i)"
        " bound = bound.bind(null); var proxy = function () {}; for (let i = 0; i < 20000; ++i)"
        " proxy = new Proxy(proxy, {}); Promise.resolve().then(bound).catch(e => log.push(e.name));"
        " Promise.resolve().then(proxy).catch(e => log.push(e.name)); 0", "0");
    CHECK_SCRIPT(s, "log.join()", "RangeError,RangeError");
}

TEST_CASE("apply's arguments are held while it reads them, through collections that their getters cause") {
    Scripts s(true);
    CHECK_SCRIPT(s, "(function () { return arguments.length + arguments[0]; }).apply(null,"
        " {length: 300000, get 0() { for (let i = 0; i < 10; ++i) [i]; return 1; }})", "300001");
}

TEST_CASE("an arrow's parameters read a regular expression where a statement may begin, and a division elsewhere") {
    Scripts s;
    CHECK_SCRIPT(s, "((a = function (x) { if (x) /[)]/.test(''); }) => 1)()", "1");
    CHECK_SCRIPT(s, "((a = function () { {} /\\)/; }) => 1)()", "1");
    CHECK_SCRIPT(s, "((a = function (x) { while (0) /[(]/; }) => 1)()", "1");
    CHECK_SCRIPT(s, "((a = function () { function f() {} /[)]/; }) => 1)()", "1");
    CHECK_SCRIPT(s, "((a = function () { return 4; }() / 2) => a)()", "2");
    CHECK_SCRIPT(s, "((a = {b: 4}.b / 2) => a)()", "2");
    CHECK_SCRIPT(s, "((a = (() => {}) / 1, b = 3) => b)()", "3");
    // A colon is followed by a statement only after a label or a case.
    CHECK_SCRIPT(s, "((a = {b: {} / 2}) => String(a.b))()", "NaN");
    CHECK_SCRIPT(s, "((a = 1 ? {} / 2 : 0) => String(a))()", "NaN");
    CHECK_SCRIPT(s, "((a = function (x) { switch (x) { case x ? 1 : 2: {} /[)]/; } }) => 1)()", "1");
    CHECK_SCRIPT(s, "((a = function () { l: {} /[)]/; }) => 1)()", "1");
    // A line break where no operator follows begins a statement, as do a static block and debugger.
    CHECK_SCRIPT(s, "((x = function () {\nvar a = 1\nfunction f() {}\n/[)]/.test('x')\n}) => 1)()", "1");
    CHECK_SCRIPT(s, "((x = function () {\nvar a = 1\n{}\n/[)]/.test('x')\n}) => 1)()", "1");
    CHECK_SCRIPT(s, "((x = class { static { function f() {} /[)]/; } }) => 1)()", "1");
    CHECK_SCRIPT(s, "((x = function () { debugger\n/[)]/; }) => 1)()", "1");
    CHECK_SCRIPT(s, "((x = class extends /[)]/.constructor {}) => typeof x)()", "function");
}

TEST_CASE("an arrow's scan of delimiters nested past the native stack throws a RangeError") {
    Scripts s;
    s.limitStack(kTestStackSize);
    CHECK_SCRIPT(s, "try { Function('return ' + '('.repeat(20000)) } catch (e) { e.name }", "RangeError");
    CHECK_SCRIPT(s, "try { eval('var x = ' + '{[('.repeat(20000) + '1' + ')]: 1}'.repeat(20000)) } catch (e) { e.name }",
        "RangeError");
}

TEST_CASE("parentheses that never close are scanned for an arrow once") {
    Scripts s;
    CHECK_SCRIPT(s, "try { eval('('.repeat(100000) + 'a+'.repeat(20000) + 'a'); } catch (e) { e.name }", "RangeError");
}

TEST_CASE("RegExp.prototype.compile keeps its new source through collections, though setting lastIndex throws") {
    Scripts s(true);
    CHECK_SCRIPT(s, "var re = /a/; Object.defineProperty(re, 'lastIndex', {writable: false}); var thrown = 0;"
        " for (let i = 0; i < 20; i++) { try { re.compile('pat' + i + 'x'.repeat(i)); } catch (e) { thrown++; }"
        " for (let k = 0; k < 50; k++) ({k}); } thrown + ' ' + re.source", "20 pat19xxxxxxxxxxxxxxxxxxx");
}

TEST_CASE("a registry's cleanup keeps the held value that it passes while the callback runs") {
    Scripts s(true);
    CHECK_SCRIPT(s, "globalThis.seen = ''; var registry = new FinalizationRegistry(Array.from);"
        " (function () { registry.register({}, {length: {valueOf() { for (let i = 0; i < 50; i++) ({i}); return 1; }},"
        " get 0() { seen = this.tag; return 0; }, tag: 'held'}); })(); 0", "0");
    CHECK_SCRIPT(s, "for (let i = 0; i < 100; i++) ({i}); 0", "0");
    CHECK_SCRIPT(s, "seen", "held");
}

TEST_CASE("an async generator's request settles though a then getter collects as it resolves") {
    Scripts s(true);
    CHECK_SCRIPT(s, "globalThis.log = []; Object.defineProperty(Object.prototype, 'then', {configurable: true,"
        " get() { for (let i = 0; i < 20; i++) ({i}); }}); async function* generate() { yield 1; }"
        " var it = generate(); it.next().then(v => log.push(v.value)); it.next().then(v => log.push(v.done)); 0", "0");
    CHECK_SCRIPT(s, "delete Object.prototype.then; log.join()", "1,true");
}

TEST_CASE("an async generator's queued requests settle each in order as the queue drains") {
    Scripts s;
    CHECK_SCRIPT(s, "globalThis.log = []; async function* count() { for (let i = 0; ; ++i) yield i; }"
        " var it = count(); for (let i = 0; i < 300; i++) it.next().then(r => log.push(r.value)); 0", "0");
    CHECK_SCRIPT(s, "log.length + ' ' + log.every((v, i) => v === i)", "300 true");
}

TEST_CASE("new nested past the native stack is a RangeError, and a long chain compiles where a local is assigned") {
    // The chains compile in a stack that their nesting would pass, were it recursion.
    Scripts s;
    s.limitStack(kTestStackSize);
    CHECK_SCRIPT(s, "try { eval('new '.repeat(20000) + 'Object'); } catch (e) { e.name }", "RangeError");
    CHECK_SCRIPT(s, "(function () { let x = 0; x += eval('(function () { return ' + '1+'.repeat(20000) + '1; })')();"
        " return x; })()", "20001");
    CHECK_SCRIPT(s, "eval('(function () { let x = 0; x += ' + '1+'.repeat(20000) + '1; return x; })')()", "20001");
    CHECK_SCRIPT(s, "eval('(function () { let X = Array; return new X(' + '0+'.repeat(20000) + '3).length; })')()", "3");
}

TEST_CASE("lengths that no array or string could have convert without overflow") {
    Scripts s;
    CHECK_SCRIPT(s, "try { Uint8Array.from({length: Infinity}); } catch (e) { e.name }", "RangeError");
    CHECK_SCRIPT(s, "''.repeat(1e300).length + ' ' + ''.repeat(2 ** 32).length", "0 0");
    CHECK_SCRIPT(s, "'\\u00e9'.repeat(3).normalize('NFD').length + ' ' + new Uint8Array([1, 255]).toHex()", "6 01ff");
}

TEST_CASE("an interrupt in a builtin's iteration runs no iterator's return, and stays pending") {
    Scripts s;
    CHECK_SCRIPT(s, "globalThis.closed = false; function* items() { try { yield 1; } finally { closed = true; } } 0", "0");
    uint32_t remaining = 3;
    prJsHeapSetInterrupt(s.heap, interruptAfter, &remaining);
    CHECK_SCRIPT(s, "Array.from(items(), () => { for (;;) {} })", "throws Error: the script was interrupted");
    prJsHeapSetInterrupt(s.heap, nullptr, nullptr);
    CHECK_SCRIPT(s, "closed", "false");
}

TEST_CASE("an arrow's parameters divide after yield, await and of as names, and read regexps in substitutions") {
    Scripts s;
    CHECK_SCRIPT(s, "var yield = 6; ((a = yield / 2) => a / 1)()", "3");
    CHECK_SCRIPT(s, "var await = 6; ((a = await / 2) => a / 1)()", "3");
    CHECK_SCRIPT(s, "var of = 6; ((a = of / 2) => a / 1)()", "3");
    CHECK_SCRIPT(s, "((a = `${/\\d/.source}`) => a)()", "\\d");
    CHECK_SCRIPT(s, "((a = `x${1}${/[)]/.source}`) => a)()", "x1[)]");
    CHECK_SCRIPT(s, "((a = function () { for (const x of /[)]/.exec(')') ?? []) return x; }) => a())()", ")");
}

TEST_CASE("JSON.parse reads what JSON.stringify writes, and nesting past the native stack throws a RangeError") {
    Scripts s;
    CHECK_SCRIPT(s, "var deep = '['.repeat(100) + ']'.repeat(100); JSON.stringify(JSON.parse(deep)) === deep", "true");
    CHECK_SCRIPT(s, "JSON.parse(deep, (k, v) => v).length", "1");
    Scripts limited;
    limited.limitStack(kTestStackSize);
    CHECK_SCRIPT(limited, "try { JSON.parse('['.repeat(100000) + ']'.repeat(100000)); } catch (e) { e.name }",
        "RangeError");
    CHECK_SCRIPT(limited, "var nested = []; for (let i = 0; i < 100000; ++i) nested = [nested];"
        " try { JSON.stringify(nested); } catch (e) { e.name }", "RangeError");
    CHECK_SCRIPT(s, "try { JSON.parse('['.repeat(10) + ']'.repeat(9)); } catch (e) { e.name }", "SyntaxError");
}

TEST_CASE("a reviver revives an array's elements by the length the array had before the first") {
    Scripts s;
    CHECK_SCRIPT(s, "var seen = []; var r = JSON.parse('[[1,2],3]', function (k, v) { seen.push(k); "
        "if (k === '0' && Array.isArray(v)) this.push(9); return v; }); JSON.stringify(r) + ' ' + seen.join()",
        "[[1,2],3,9] 0,1,0,1,");
    CHECK_SCRIPT(s, "var keys = []; var a = JSON.parse('[1,2,3]', function (k, v) { keys.push(k + '=' + v); "
        "if (k === '0') this.length = 1; return v; }); a.length + ' ' + keys.join()",
        "1 0=1,1=undefined,2=undefined,=1");
}

TEST_CASE("an array that holds itself joins it as the empty string") {
    Scripts s;
    CHECK_SCRIPT(s, "var a = [1, 2]; a.push(a); [a.join(), String(a), a.toLocaleString(), [a, [a]].join('-')].join('|')",
        "1,2,|1,2,|1,2,|1,2,-1,2,");
    // A join that throws ends, so that the array joins in full afterward.
    CHECK_SCRIPT(s, "var b = [1, { toString() { throw 0; } }]; try { b.join(); } catch (e) {} b[1] = 3; b.join()", "1,3");
}

TEST_CASE("Date.parse reads what toUTCString writes, negative years too") {
    Scripts s;
    CHECK_SCRIPT(s, "var d = new Date(Date.UTC(-1, 0, 1, 2, 3, 4)); d.toUTCString()", "Fri, 01 Jan -0001 02:03:04 GMT");
    CHECK_SCRIPT(s, "Date.parse(d.toUTCString()) === d.getTime()", "true");
    CHECK_SCRIPT(s, "var e = new Date(8.64e15); Date.parse(e.toUTCString()) === e.getTime()", "true");
    CHECK_SCRIPT(s, "Date.parse('Thu, 01 Jan 1970 00:00:00 GMT')", "0");
}

TEST_CASE("Date's local time is the heap's zone, through the zone's history") {
    Scripts s;
    prJsHeapSetLocalTimeZone(s.heap, PrTimeZone_America_New_York);
    CHECK_SCRIPT(s, "[new Date(Date.UTC(2026, 0, 15, 12)).getHours(), new Date(Date.UTC(2026, 6, 15, 12)).getHours()]"
        ".join()", "7,8");
    CHECK_SCRIPT(s, "[new Date(Date.UTC(2026, 0, 15, 12)).getTimezoneOffset(),"
        "new Date(Date.UTC(2026, 6, 15, 12)).getTimezoneOffset()].join()", "300,240");
    // Before 1883, New York kept its local mean time, 4:56:02 behind UTC.
    CHECK_SCRIPT(s, "new Date(Date.UTC(1800, 0, 1)).getTimezoneOffset() === 17762 / 60", "true");
    CHECK_SCRIPT(s, "new Date(2300, 6, 4, 12).getTimezoneOffset()", "240");
    prJsHeapSetLocalTimeZone(s.heap, PrTimeZone_Asia_Kolkata);
    CHECK_SCRIPT(s, "var k = new Date(Date.UTC(2026, 0, 15)); [k.getTimezoneOffset(), k.getMinutes()].join()", "-330,30");
    prJsHeapSetLocalTimeZone(s.heap, PrTimeZone_UTC);
    CHECK_SCRIPT(s, "Object.is(new Date(0).getTimezoneOffset(), 0)", "true");
    // A heap's local zone is UTC until the host sets one.
    Scripts fresh;
    CHECK(prJsHeapLocalTimeZone(fresh.heap) == PrTimeZone_UTC);
}

TEST_CASE("a local time that the clock shows twice is the earlier moment, and one that it skips takes the offset before") {
    Scripts s;
    prJsHeapSetLocalTimeZone(s.heap, PrTimeZone_America_New_York);
    // The clock goes back from 2:00 EDT to 1:00 EST on 2026-11-01, and shows 1:30 twice.
    CHECK_SCRIPT(s, "new Date(2026, 10, 1, 1, 30).getTime() === Date.UTC(2026, 10, 1, 5, 30)", "true");
    // The clock goes forward from 2:00 EST to 3:00 EDT on 2026-03-08, and skips 2:30, which is read in EST.
    CHECK_SCRIPT(s, "new Date(2026, 2, 8, 2, 30).getTime() === Date.UTC(2026, 2, 8, 7, 30)", "true");
    CHECK_SCRIPT(s, "new Date(2026, 2, 8, 2, 30).getHours()", "3");
}

TEST_CASE("a BigInt in a radix that is a power of two reads and writes its digits as runs of bits") {
    Scripts s;
    CHECK_SCRIPT(s, "var h = 'f0e1d2c3b4a59687'.repeat(25000); var v = BigInt('0x' + h); v.toString(16) === h", "true");
    CHECK_SCRIPT(s, "[(-(2n ** 64n)).toString(2).length, (2n ** 64n - 1n).toString(32), 0n.toString(4), 0o17n.toString(8)].join()",
        "66,fvvvvvvvvvvvv,0,17");
    CHECK_SCRIPT(s, "eval('0b' + '1'.repeat(130) + 'n') === 2n ** 130n - 1n", "true");
}

TEST_CASE("a value read from a data property lives while the native that read it runs script") {
    Scripts s(true);
    CHECK_SCRIPT(s, "var made = 0; function fresh() { return { tag: 'kept' + made++ }; }"
        "function churn() { for (var i = 0; i < 50; ++i) fresh(); }", "undefined");
    // A descriptor's value, while its other fields' getters run.
    CHECK_SCRIPT(s, "var t = {}; Object.defineProperty(t, 'x', { value: { tag: 'v' }, get writable() { delete this.value;"
        " churn(); return true; } }); t.x.tag", "v");
    // A Map entry's key, while its value's getter runs.
    CHECK_SCRIPT(s, "var entry = [{ tag: 'k' }]; Object.defineProperty(entry, 1, { get() { delete entry[0]; churn();"
        " return 1; } }); [...new Map([entry]).keys()][0].tag", "k");
    // Reflect.apply's arguments, while a later one's getter runs.
    CHECK_SCRIPT(s, "var list = [{ tag: 'a' }]; Object.defineProperty(list, 1, { get() { list[0] = 0; churn(); return 0; }"
        " }); Reflect.apply(function (a) { return a.tag; }, null, list)", "a");
    // A symbol that an ownKeys trap answered, while a later key's getter drops it.
    CHECK_SCRIPT(s, "var answer = [Symbol('original')]; Object.defineProperty(answer, 1, { get() { answer[0] = 'x';"
        " churn(); for (var i = 0; i < 20; ++i) Symbol('impostor'); return 'y'; } });"
        "String(Reflect.ownKeys(new Proxy({}, { ownKeys() { return answer; } }))[0])", "Symbol(original)");
}

TEST_CASE("an exception that an iterator's return runs past stays alive until it is thrown") {
    Scripts s(true);
    CHECK_SCRIPT(s, "class Throwing extends Map { set() { throw { tag: 'thrown' }; } }"
        "var it = { [Symbol.iterator]() { return this; }, next() { return { value: [1, 2], done: false }; },"
        " return() { for (var i = 0; i < 50; ++i) ({ junk: i }); return {}; } };"
        "try { new Throwing(it); } catch (e) { e.tag }", "thrown");
}

TEST_CASE("a return's value is taken before the finally blocks that it runs through") {
    Scripts s;
    CHECK_SCRIPT(s, "(function () { let x = 1; try { return x; } finally { x = 2; } })()", "1");
    CHECK_SCRIPT(s, "(function (x) { try { try { return x; } finally { x = 2; } } finally { x = 3; } })(1)", "1");
    CHECK_SCRIPT(s, "(function () { for (var i = 0; i < 3; ++i) { try { return i; } finally { i = 9; } } })()", "0");
    CHECK_SCRIPT(s, "JSON.stringify((function* () { let x = 1; try { return x; } finally { x = 2; } })().next())",
        "{\"value\":1,\"done\":true}");
}

TEST_CASE("an operand is evaluated before the operands after it, which may assign its local") {
    Scripts s;
    CHECK_SCRIPT(s, "(function () { let i = 0; const a = []; a[i] = i++; return JSON.stringify([a, i]); })()",
        "[[0],1]");
    CHECK_SCRIPT(s, "(function () { let o = {}, k = 'a'; o[k] = (k = 'b', 1); return Object.keys(o).join(); })()", "a");
    CHECK_SCRIPT(s, "(function () { let o = {}; const first = o; o.p = (o = {}, 1); return first.p; })()", "1");
    CHECK_SCRIPT(s, "(function () { let o = { p: 1 }; return o[(o = { p: 2 }, 'p')]; })()", "1");
    CHECK_SCRIPT(s, "(function () { let x = 1; return x < (x = 5, 3) ? 'less' : 'not'; })()", "less");
    CHECK_SCRIPT(s, "(function () { let x = 1; if (x === (x = 5, 5)) return 'same'; return 'differ'; })()", "differ");
    CHECK_SCRIPT(s, "(function () { let o = { p: 1 }; const first = o; delete o[(o = {}, 'p')]; return 'p' in first; })()",
        "false");
    CHECK_SCRIPT(s, "(function () { let x = 1; x += ([x] = [5], 1); return x; })()", "2");
    CHECK_SCRIPT(s, "(function () { class C {} class D {} let K = C; return new K(([K] = [D], 0)) instanceof C; })()", "true");
    CHECK_SCRIPT(s, "(function () { let o = {}, k = 'a'; [o[k] = (k = 'z', 1)] = []; return Object.keys(o).join(); })()",
        "a");
}

TEST_CASE("an arrow's parameters are found past functions, methods and property names in them") {
    Scripts s;
    CHECK_SCRIPT(s, "((a = function* () { yield /[)]/; }) => typeof a)()", "function");
    CHECK_SCRIPT(s, "((a = async function () { await /[)]/; }) => typeof a)()", "function");
    CHECK_SCRIPT(s, "((a = async () => await /[)]/) => typeof a)()", "function");
    CHECK_SCRIPT(s, "((a = { *m() { yield /[)]/; } }) => typeof a.m)()", "function");
    CHECK_SCRIPT(s, "var stats = { delete: 8, typeof: 6 }; ((x = stats.delete / 2, y = stats?.typeof / 3) => x + y)()", "6");
    CHECK_SCRIPT(s, "((a = x => /[)]/) => typeof a)()", "function");
    CHECK_SCRIPT(s, "(function (a = async () => await 1) { return typeof a; })()", "function");
}

TEST_CASE("the parser keeps strictness, literals and early errors to their own code") {
    Scripts s;
    CHECK_SCRIPT(s, "eval('function f() { \"use strict\"; }\\n010')", "8");
    CHECK_SCRIPT(s, "eval('class A {} 010')", "8");
    CHECK_SCRIPT(s, "eval('(function () { \"use strict\"\\n+ 1; with ({}) {} return 1; })()')", "1");
    CHECK_SCRIPT(s, "[08.5, 09e1, 019.5e-1, eval('09.e1')].join()", "8.5,90,1.95,90");
    CHECK_SCRIPT(s, "try { eval('09n'); } catch (e) { e.name }", "SyntaxError");
    CHECK_SCRIPT(s, "try { eval('class A { #x; m() { delete this?.#x } }'); } catch (e) { e.name }", "SyntaxError");
    CHECK_SCRIPT(s, "try { eval('class A { #x; m() { delete ((this?.a.#x)) } }'); } catch (e) { e.name }", "SyntaxError");
    CHECK_SCRIPT(s, "try { eval('class A extends '.repeat(100000) + 'B {}' + ' {}'.repeat(99999)); } catch (e) { e.name }",
        "RangeError");
}

TEST_CASE("bind asks the target's [[GetPrototypeOf]], and union copies the receiver after keys()") {
    Scripts s;
    CHECK_SCRIPT(s, "var target = new Proxy(function () {}, { getPrototypeOf() { return Array.prototype; } });"
        "Object.getPrototypeOf(target.bind(null)) === Array.prototype", "true");
    CHECK_SCRIPT(s, "var set = new Set([1]); var other = { size: 1, has() { return false; },"
        "keys() { set.add(2); return [3][Symbol.iterator](); } };"
        "[...set.union(other)].join() + ' ' + [...new Set([1]).symmetricDifference({ size: 1, has() { return false; },"
        "keys() { return [1, 4][Symbol.iterator](); } })].join()", "1,2,3 4");
}

TEST_CASE("numbers write their digits in any radix as far as their precision, and hypot scales its squares") {
    Scripts s;
    CHECK_SCRIPT(s, "(0.1).toString(2)", "0.0001100110011001100110011001100110011001100110011001101");
    CHECK_SCRIPT(s, "(1e21).toString(7) + ' ' + (-255.5).toString(16) + ' ' + (0.5).toString(36)",
        "5135235413265003022600000 -ff.8 0.i");
    CHECK_SCRIPT(s, "(1e-20).toString(2).length", "121");
    CHECK_SCRIPT(s, "Math.hypot(1e200, 1e200) + ' ' + Math.hypot(3e-200, 4e-200) + ' ' + Math.hypot(-0, 0)",
        "1.414213562373095e+200 5e-200 0");
}

TEST_CASE("Date.parse reads the dates that pages write besides the ones that the language names") {
    Scripts s;
    CHECK_SCRIPT(s, "[Date.parse('Jan 15, 2024 10:30:00 GMT'), Date.parse('2024-01-15T10:30:00.000+0000'),"
        "Date.parse('1/15/2024 10:30 PM UTC'), Date.parse('15 Jan 24 10:30:00 Z'),"
        "Date.parse('2024/01/15 10:30:00.5 +01:00')].join()",
        "1705314600000,1705314600000,1705357800000,1705314600000,1705311000500");
    CHECK_SCRIPT(s, "[Date.parse('the 15th of Jan'), Date.parse('2024/13/01'), Date.parse('1/15/2024 13:00 PM')].join()",
        "NaN,NaN,NaN");
}

TEST_CASE("a RegExp reads lastIndex before its flags, and a pattern of code points starts at a whole one") {
    Scripts s;
    CHECK_SCRIPT(s, "var re = /a/g; re.lastIndex = { valueOf() { re.compile('a', 'y'); return 1; } };"
        "String(re.exec('xxa')) + ' ' + re.lastIndex", "null 0");
    CHECK_SCRIPT(s, "var r = /(?:)/gu; r.lastIndex = 1; var m = r.exec('\\u{1D306}'); m.index + ' ' + r.lastIndex", "0 0");
    CHECK_SCRIPT(s, "var r = /./yu; r.lastIndex = 1; var m = r.exec('\\u{1D306}x'); [m.index, m[0].length].join()", "0,2");
}

TEST_CASE("split's matches set the legacy statics, and source writes an escaped line terminator as its escape") {
    Scripts s;
    CHECK_SCRIPT(s, "/(z)/.exec('z'); 'a1b'.split(/(\\d)/); RegExp.$1 + RegExp.lastMatch", "11");
    CHECK_SCRIPT(s, "new RegExp('\\\\\\n').source + ' ' + new RegExp('\\\\\\u2028').source + ' ' + new RegExp('a\\\\ b').source",
        "\\n \\u2028 a\\ b");
}

TEST_CASE("v-mode class escapes fold before their set operations, and a search past its memory throws") {
    Scripts s;
    CHECK_SCRIPT(s, "[/[\\w--[a-z]]/vi.test('A'), /[\\w--[a-z]]/vi.test('_'), /[\\W]/vi.test('\\u017f')].join()",
        "false,true,false");
    s.limitBacktrack(64 * 1024);
    CHECK_SCRIPT(s, "try { /^(?:a|b)*$/.test('a'.repeat(100000)); } catch (e) { e.name }", "RangeError");
}

TEST_CASE("indexed properties added in any order list ascending, and leave as they are deleted or cut by a length") {
    Scripts s;
    CHECK_SCRIPT(s, "var o = {}; for (let i = 20; i > 0; i--) o[i * 3] = i; delete o[30]; delete o[3]; o[31] = 0;"
        "Object.keys(o).join()", "6,9,12,15,18,21,24,27,31,33,36,39,42,45,48,51,54,57,60");
    CHECK_SCRIPT(s, "var a = []; for (let i = 9000; i > 0; i -= 1000) a[i] = i; a.length = 5001;"
        "Object.defineProperty(a, 4000, { value: 0, configurable: false }); a.length = 0;"
        "[a.length, Object.keys(a).join()].join(' ')", "4001 1000,2000,3000,4000");
    CHECK_SCRIPT(s, "Object.keys(JSON.parse('{\"3\":1,\"2\":2,\"b\":3,\"1\":4,\"3\":5}')).join() + ' ' +"
        "JSON.stringify(JSON.parse('{\"3\":1,\"2\":2,\"3\":5}', (k, v) => v))", "1,2,3,b {\"2\":2,\"3\":5}");
    CHECK_SCRIPT(s, "var b = new Array(5); for (let i = 4; i >= 0; i--) b[i] = i; b.join() + ' ' + (1 in new Array(3))",
        "0,1,2,3,4 false");
}

TEST_CASE("BigInts multiply by halves and write their digits by halves, and an interrupt stops either") {
    Scripts s;
    // Operands of a few hundred limbs split more than once, past kKaratsubaLimbs and kSplitLimbs.
    CHECK_SCRIPT(s, "var p = (1n << 127n) - 1n; var x = 3n ** 8000n + 12345n; var y = 7n ** 4000n - 1n;"
        "[(x * y) / y === x, (x * y) % y === 0n, (x * x) % p === ((x % p) * (x % p)) % p].join()", "true,true,true");
    CHECK_SCRIPT(s, "var d = 10n ** 5000n + 7n; var t = d.toString();"
        "[t.length, t.slice(0, 2), t.slice(-3), BigInt(t) === d, (d * 3n).toString(7) === (d * 3n).toString(7)].join()",
        "5001,10,007,true,true");
    // The first question comes at the script's first safepoint, and the second within the operation, which runs for
    // more limb operations than the interval between questions.
    uint32_t remaining = 2;
    prJsHeapSetInterrupt(s.heap, interruptAfter, &remaining);
    CHECK_SCRIPT(s, "var big = (1n << 3000000n) - 1n; big * big; 0", "throws Error: the script was interrupted");
    remaining = 2;
    CHECK_SCRIPT(s, "big.toString().length", "throws Error: the script was interrupted");
    prJsHeapSetInterrupt(s.heap, nullptr, nullptr);
}

TEST_CASE("an async generator that completes a step is still running, so a request from a then getter waits") {
    Scripts s;
    CHECK_SCRIPT(s, "var log = []; var g; var left = 2;"
        "async function* ag() { log.push('start'); log.push('got ' + (yield 1)); log.push('got ' + (yield 2)); }"
        "Object.defineProperty(Object.prototype, 'then', { configurable: true, get() {"
        " if (left > 0 && this && 'done' in this) { left--; log.push('then ' + this.value); g.next('inner'); }"
        " return undefined; } });g = ag(); g.next('outer'); log.push('after'); 0", "0");
    CHECK_SCRIPT(s, "delete Object.prototype.then; log.join()", "start,after,then 1,got inner,then 2,got inner");
}

TEST_CASE("a cached property read takes the receiver's class into account, as a RegExp's prototype does") {
    Scripts s;
    CHECK_SCRIPT(s, "var P = { length: 'from P' }; function len(o) { return o.length; }"
        "len(Object.create(P)); len(Object.create(P)); var a = [1, 2, 3]; Object.setPrototypeOf(a, P); len(a)", "3");
    CHECK_SCRIPT(s, "function inf(o) { return o.Infinity; } Object.prototype.Infinity = 1; var ta = new Uint8Array(1);"
        "inf(Object.create(Uint8Array.prototype)); String(inf(ta))", "undefined");
    CHECK_SCRIPT(s, "class R extends RegExp {} function foo(r) { return r.foo; } foo(new R('a'));"
        "R.prototype.foo = 'mine'; foo(new R('b'))", "mine");
    CHECK_SCRIPT(s, "try { Reflect.apply(function () {}, null, { length: 2 ** 32 + 1 }); } catch (e) { e.name }",
        "RangeError");
}

TEST_CASE("an array's length that grows keeps its indexed properties, and a preset length keeps writes dense") {
    Scripts s;
    CHECK_SCRIPT(s, "var a = []; a[1e6] = 'far'; a.length = 2e6; a.push('end'); [a[1e6], a.length, a[2e6]].join()",
        "far,2000001,end");
    CHECK_SCRIPT(s, "var b = new Array(5); b[4] = 4; b[0] = 0; b[2] = 2; [b.length, Object.keys(b).join('')].join()", "5,024");
    CHECK_SCRIPT(s, "var c = []; Object.defineProperty(c, 3, { value: 3, configurable: false, writable: true });"
        "c.length = 10; [c.length, c[3]].join()", "10,3");
}

TEST_CASE("a for-in loop lists each key once, the nearest object's, in order") {
    Scripts s;
    CHECK_SCRIPT(s, "var p = { a: 1, b: 2, c: 3 }; var o = Object.create(p); o.b = 0; o.d = 4;"
        "Object.defineProperty(o, 'c', { value: 0, enumerable: false }); var k = []; for (var x in o) k.push(x);"
        "k.join()", "b,d,a");
    // A key deleted during the loop is skipped, by the object that has it.
    CHECK_SCRIPT(s, "var o = { a: 1, b: 2, c: 3 }; var k = []; for (var x in o) { k.push(x); delete o.b; } k.join()", "a,c");
    // A proxy's keys are as its traps give them, with no has trap asked.
    CHECK_SCRIPT(s, "var has = 0; var p = new Proxy({}, { ownKeys: () => ['v'], has: () => { has++; return false; },"
        "getOwnPropertyDescriptor: () => ({ value: 1, enumerable: true, configurable: true }) });"
        "var k = []; for (var x in p) k.push(x); k.join() + ' ' + has", "v 0");
}

TEST_CASE("a dictionary's deleted properties leave no trace in its keys, its lookups or its order") {
    Scripts s;
    CHECK_SCRIPT(s, "var o = {}; for (var i = 0; i < 40; i++) o['k' + i] = i;"
        "for (var i = 0; i < 40; i += 3) delete o['k' + i]; o.k0 = 'again'; o.k3 = 'again';"
        "var keys = Object.keys(o); [keys.length, keys[0], keys[keys.length - 1], o.k1, String(o.k6), o.k3].join()",
        "28,k1,k3,1,undefined,again");
    CHECK_SCRIPT(s, "var d = {}; for (var i = 0; i < 1000; i++) { d['w' + i] = i; if (i >= 10) delete d['w' + (i - 10)]; }"
        "Object.keys(d).join()", "w990,w991,w992,w993,w994,w995,w996,w997,w998,w999");
}

TEST_CASE("a FinalizationRegistry unregisters every entry of a token, however its entries were added") {
    Scripts s;
    CHECK_SCRIPT(s, "var r = new FinalizationRegistry(function () {}); var keep = []; var tokens = [{}, {}, {}];"
        "for (var i = 0; i < 12; i++) { var t = {}; keep.push(t); r.register(t, i, tokens[i % 3]); }"
        "[r.unregister(tokens[1]), r.unregister(tokens[1]), r.unregister(tokens[0]), r.unregister({}),"
        " r.unregister(tokens[2]), r.unregister(tokens[2])].join()", "true,false,true,false,true,false");
}

TEST_CASE("JSON.stringify's replacer list takes each key once, in its first place") {
    Scripts s;
    CHECK_SCRIPT(s, "JSON.stringify({ a: 1, b: 2, 1: 3 }, ['b', 'a', 'b', 1, '1', new String('a')])",
        "{\"b\":2,\"a\":1,\"1\":3}");
}

TEST_CASE("a string that would pass the longest length stops being built at once") {
    Scripts s;
    s.limitStrings(kTestStringLength);
    CHECK_SCRIPT(s, "var big = 'x'.repeat(2 ** 10); var calls = 0;"
        "try { big.replaceAll('x', function () { calls++; return 'y'.repeat(2 ** 12); }); } catch (e) { e.name }",
        "RangeError");
    CHECK_SCRIPT(s, "calls < 2 ** 10", "true");
}

TEST_CASE("Date.parse reads North American zones, and the times and days that a date can have") {
    Scripts s;
    CHECK_SCRIPT(s, "[Date.parse('Jan 2 2020 10:00 EST') === Date.UTC(2020, 0, 2, 15),"
        " Date.parse('Jan 2 2020 10:00 PDT') === Date.UTC(2020, 0, 2, 17),"
        " Date.parse('Jan 2 2020 10:00 EST+0100') === Date.UTC(2020, 0, 2, 9)].join()", "true,true,true");
    CHECK_SCRIPT(s, "['Jan 2 2020 24:30', 'Jan 32 2020', 'Thu Jan 32 2020', 'Jan 2 -2020', 'Jan 2 2020 Mon']"
        ".map(Date.parse).join()", "NaN,NaN,NaN,NaN,NaN");
    CHECK_SCRIPT(s, "[Date.parse('02 Jan 2020 10:00:00') === new Date(2020, 0, 2, 10).getTime(),"
        " Date.parse('Thu Jan  2 10:00:00 2020') === new Date(2020, 0, 2, 10).getTime(),"
        " Date.parse('Jan 2 2020 0:30 PM') === new Date(2020, 0, 2, 12, 30).getTime(),"
        " Date.parse('Jan 2 2020 0:00 AM') === new Date(2020, 0, 2).getTime(),"
        " Date.parse('Jan 2 2020 24:00') === new Date(2020, 0, 3).getTime(),"
        " Date.parse('Jan. 2 2020\\n') === new Date(2020, 0, 2).getTime(), Date.parse('2020-02-30') === Date.UTC(2020, 2, 1),"
        " Date.parse('2020-1-2') === new Date(2020, 0, 2).getTime()].join()",
        "true,true,true,true,true,true,true,true");
}

TEST_CASE("parseInt rounds once to the nearest number in radix 10 and in the radices that are powers of two") {
    Scripts s;
    CHECK_SCRIPT(s, "[parseInt('9007199254740993'), parseInt('900719925474099300000000000000000001'),"
        " parseInt('0x20000000000001'), parseInt('20000000000001000000000000000000000001', 16),"
        " parseInt('1fffffffffffff7ff', 16), parseInt('1' + '0'.repeat(52) + '1' + '0'.repeat(30) + '1', 2)].join()",
        "9007199254740992,9.007199254740993e+35,9007199254740992,7.136238463529801e+44,36893488147419100000,"
            "1.934281311383407e+25");
    CHECK_SCRIPT(s, "[parseInt('f'.repeat(300), 16), Object.is(parseInt('-0'), -0), parseInt('0x'), parseInt('zz', 36)].join()",
        "Infinity,true,NaN,1295");
}

TEST_CASE("padStart and padEnd convert the fill string only for a string that they pad") {
    Scripts s;
    CHECK_SCRIPT(s, "var order = []; var fill = { toString() { order.push('fill'); return 'x'; } };"
        "['ab'.padStart(1, fill), 'ab'.padEnd(4, fill), order.join()].join()", "ab,abxx,fill");
}

TEST_CASE("a direct eval's var takes its function's var scope, past the function's own name and beside its parameters") {
    Scripts s;
    CHECK_SCRIPT(s, "(function () { function f(a = 1, g = () => a) { eval('var a = 5'); return a + ',' + g(); } return f(); })()",
        "5,1");
    CHECK_SCRIPT(s, "(function () { function f(a = 1) { eval('function a() {}'); return typeof a; } return f(); })()",
        "function");
    CHECK_SCRIPT(s, "(function () { var h = function g() { eval('var g = 3'); return g; }; return h(); })()", "3");
    CHECK_SCRIPT(s, "(function () { var h = function g() { eval('function g() { return 1 }'); return g(); }; return h(); })()",
        "1");
    CHECK_SCRIPT(s, "(function () { var h = function g() { return typeof g; }; return h(); })()", "function");
    CHECK_SCRIPT(s, "(function () { var x = 'inner'; return (eval)('x'); })()", "inner");
}

TEST_CASE("this in a direct eval in an arrow at the top level is the top level's") {
    Scripts s;
    CHECK_SCRIPT(s, "(() => { 'use strict'; return eval('this') === globalThis; })()", "true");
    CHECK_SCRIPT(s, "(function () { 'use strict'; return (() => eval('this'))(); }).call(7)", "7");
}

TEST_CASE("a catch block's completion value is its own") {
    Scripts s;
    CHECK_SCRIPT(s, "String(eval('13; try { 14; throw 1 } catch (e) {}'))", "undefined");
    CHECK_SCRIPT(s, "String(eval('13; try { 14; throw 1 } catch (e) { 15 }'))", "15");
}

TEST_CASE("a class field's anonymous function takes its key's name, whatever the key") {
    Scripts s;
    CHECK_SCRIPT(s, "var sym = Symbol('d'); var k = 'comp'; class A { [sym] = function () {}; static [k] = class {};"
        " 'str' = () => {}; 42 = function () {}; [1 + 1] = function () {}; plain = function () {} }; var a = new A();"
        "[a[sym].name, A[k].name, a.str.name, a[42].name, a[2].name, a.plain.name].join()", "[d],comp,str,42,2,plain");
}

TEST_CASE("early errors: async accessors, await as the base of **, and let before a for-of's of") {
    Scripts s;
    CHECK_SCRIPT(s, "['({ async get x() {} })', 'async function f() { await 2 ** 2 }', 'for (let.x of []) ;']"
        ".map(function (source) { try { eval(source); return 'parsed'; } catch (e) { return e.name; } }).join()",
        "SyntaxError,SyntaxError,SyntaxError");
    CHECK_SCRIPT(s, "({ async get() { return 1 } }).get() instanceof Promise", "true");
}

TEST_CASE("an arrow's parameters scan past regular expressions after statements that end in braces") {
    Scripts s;
    CHECK_SCRIPT(s, "[\"((a = function () { class C {} /[)]/.test('x') }) => 1)\","
        " \"((a = function () { try {} catch (e) {} /[)]/.test('x') }) => 1)\","
        " \"((a = function () { switch (1) {} /[)]/.test('x') }) => 1)\", \"((a = function () { L: {} /[)]/.test('x') }) => 1)\","
        " \"((a = function () { var x\\n++/[)]/.lastIndex }) => 1)\","
        " \"((a = function () { async function f() {} /[)]/.test('x') }) => 1)\","
        " \"((a = function () { x => {}\\n/[)]/.test('x') }) => 1)\", \"((a = { m() { {} /[)]/ } }) => 1)\"]"
        ".map(function (source) { return typeof eval(source); }).join()",
        "function,function,function,function,function,function,function,function");
}

TEST_CASE("an assignment to a local leaves it unchanged until the assignment completes") {
    Scripts s;
    // A compound assignment reads the local before its right side runs, even if that side assigns it.
    CHECK_SCRIPT(s, "(function () { let x = 1; x += (x = 5); return x; })()", "6");
    // A right side that throws leaves the local as it was, for the catch to read.
    CHECK_SCRIPT(s, "(function () { let x = 1; const o = { valueOf() { throw 'no'; } };"
        " try { x += o; } catch (e) {} return x; })()", "1");
    CHECK_SCRIPT(s, "(function () { let x = 1; const f = () => { throw 'no'; };"
        " try { x = f(); } catch (e) {} return x; })()", "1");
    CHECK_SCRIPT(s, "(function () { let x = 'a'; try { ++x; } finally { return typeof x; } })()", "number");
    // Increments and decrements give the value that their form names.
    CHECK_SCRIPT(s, "(function () { let i = 1; const a = i++; const b = ++i; i--; return [a, b, i].join(); })()", "1,3,2");
    // An assignment's value, where an expression uses it, and a destructuring assignment as a statement.
    CHECK_SCRIPT(s, "(function () { let x; const y = (x = 2) + 1; return x + y; })()", "5");
    CHECK_SCRIPT(s, "(function () { let a; ({ a } = { a: 3 }); return a; })()", "3");
}

TEST_CASE("a function's lexical bindings check their temporal dead zone where a read can meet it") {
    Scripts s;
    // A read after the declaration needs no check, and one before it, or in its own initializer, throws.
    CHECK_SCRIPT(s, "(function () { let a = 1; const b = a + 1; return a + b; })()", "3");
    CHECK_SCRIPT(s, "(function () { const r = a; let a = 1; return r; })()", "throws ReferenceError: a is not initialized");
    CHECK_SCRIPT(s, "(function () { let a = a + 1; return a; })()", "throws ReferenceError: a is not initialized");
    // An assignment checks as a read does.
    CHECK_SCRIPT(s, "(function () { let a; a = 2; return a; })()", "2");
    CHECK_SCRIPT(s, "(function () { a = 2; let a; })()", "throws ReferenceError: a is not initialized");
    // A destructuring declaration's defaults and computed keys read as any read does.
    CHECK_SCRIPT(s, "(function () { let { x = x } = {}; return x; })()", "throws ReferenceError: x is not initialized");
    CHECK_SCRIPT(s, "(function () { let { [k]: v } = { a: 1 }; let k = 'a'; return v; })()",
        "throws ReferenceError: k is not initialized");
    CHECK_SCRIPT(s, "(function () { let { a, b: [c = a] } = { a: 1, b: [] }; return a + c; })()", "2");
    // A closure may run before the declaration.
    CHECK_SCRIPT(s, "(function () { const f = () => a; f(); let a = 1; })()", "throws ReferenceError: a is not initialized");
    // A switch jumps into its block past a declaration of an earlier case.
    CHECK_SCRIPT(s, "(function (v) { switch (v) { case 0: let a = 1; return a; case 1: return a; } })(1)",
        "throws ReferenceError: a is not initialized");
    CHECK_SCRIPT(s, "(function (v) { switch (v) { case 0: let a = 1; return a; case 1: return a; } })(0)", "1");
    // Each iteration of a loop enters its body's block anew, before the declaration.
    CHECK_SCRIPT(s, "(function () { let n = 0; for (let i = 0; i < 3; ++i) { if (i > 0) n += b; let b = i; } return n; })()",
        "throws ReferenceError: b is not initialized");
    CHECK_SCRIPT(s, "(function () { let n = 0; for (let i = 0; i < 3; ++i) { let b = i; n += b; } return n; })()", "3");
    // A class's binding is initialized once its declaration is evaluated.
    CHECK_SCRIPT(s, "(function () { class C extends (C, Object) {} })()", "throws ReferenceError: C is not initialized");
    CHECK_SCRIPT(s, "(function () { class C { static v = 2; } return C.v; })()", "2");
}

// Annex B's block functions: in sloppy code, a block's function also gives a var of its name its value where the
// declaration runs, unless the var would collide with a lexical declaration, a parameter or the arguments object.
TEST_CASE("a sloppy block's function gives a var its value where its declaration runs") {
    Scripts s;
    CHECK_SCRIPT(s, "var before = typeof g1; { function g1() {} } before + ',' + typeof g1", "undefined,function");
    CHECK_SCRIPT(s, "(function () { var r = typeof f; { function f() { return 1; } } return r + ',' + f(); })()",
        "undefined,1");
    CHECK_SCRIPT(s, "(function () { if (true) function f() { return 2; } return f(); })()", "2");
    CHECK_SCRIPT(s, "(function () { switch (1) { case 1: function f() { return 3; } } return f(); })()", "3");
    CHECK_SCRIPT(s, "(function () { eval('{ function f() { return f; } }'); return typeof f; })()", "function");
    CHECK_SCRIPT(s, "eval('{ function g2() {} }'); typeof g2", "function");
    // The var takes the block's binding's value when the declaration runs, and the two are bindings apart.
    CHECK_SCRIPT(s, "(function () { { function f() { return 'a'; } f = 1; } return typeof f; })()", "function");
    CHECK_SCRIPT(s, "(function () { { function f() {} } { function f() { return 'b'; } } return f(); })()", "b");
    // A lexical declaration, a parameter or arguments keeps its name, and strict code and generators bind no var.
    CHECK_SCRIPT(s, "(function () { let f = 1; { function f() {} } return f; })()", "1");
    CHECK_SCRIPT(s, "(function (f) { { function f() {} } return f; })(5)", "5");
    CHECK_SCRIPT(s, "(function () { { function arguments() {} } return typeof arguments; })()", "object");
    CHECK_SCRIPT(s, "(function () { 'use strict'; { function f() {} } return typeof f; })()", "undefined");
    CHECK_SCRIPT(s, "(function () { { function* f() {} } return typeof f; })()", "undefined");
    // Sloppy blocks may declare a function twice, but no var may take a block's function's name.
    CHECK_SCRIPT(s, "(function () { { function f() { return 1; } function f() { return 2; } } return f(); })()", "2");
    CHECK_SCRIPT(s, "{ function g3() {} var g3; }", "throws SyntaxError: a name is declared twice (line 1)");
    CHECK_SCRIPT(s, "'use strict'; { function f() {} function f() {} }",
        "throws SyntaxError: a name is declared twice (line 1)");
}

TEST_CASE("a sloppy call may be an assignment's target, and throws a ReferenceError once it is called") {
    Scripts s;
    CHECK_SCRIPT(s, "var called = []; function f() { called.push('f'); return {}; } function g() { called.push('g'); }"
        " try { f() = g(); } catch (e) { called.push(e.name); } called.join()", "f,ReferenceError");
    CHECK_SCRIPT(s, "try { f()++; } catch (e) { e.name }", "ReferenceError");
    CHECK_SCRIPT(s, "try { for (f() in { a: 1 }) {} } catch (e) { e.name }", "ReferenceError");
    CHECK_SCRIPT(s, "'use strict'; f() = 1", "throws SyntaxError: invalid assignment target (line 1)");
    CHECK_SCRIPT(s, "f() &&= 1", "throws SyntaxError: invalid assignment target (line 1)");
    CHECK_SCRIPT(s, "f()`` = 1", "throws SyntaxError: invalid assignment target (line 1)");
}

TEST_CASE("Annex B's String methods: HTML elements around the string, and trimLeft and trimRight") {
    Scripts s;
    CHECK_SCRIPT(s, "'x'.anchor('a\"b') + 'y'.bold() + 'z'.fontsize(3)",
        "<a name=\"a&quot;b\">x</a><b>y</b><font size=\"3\">z</font>");
    CHECK_SCRIPT(s, "String.prototype.trimLeft === String.prototype.trimStart && ' a '.trimRight() === ' a'", "true");
}

TEST_CASE("RegExp's legacy properties note the last match of a RegExp that RegExp made, and compile changes one") {
    Scripts s;
    CHECK_SCRIPT(s, "/(b)(c)?/.exec('abcd'); [RegExp.$1, RegExp.$2, RegExp.lastMatch, RegExp['$`'], RegExp.rightContext,"
        " RegExp.lastParen, RegExp.input].join()", "b,c,bc,a,d,c,abcd");
    CHECK_SCRIPT(s, "RegExp.input = 5; RegExp.$_", "5");
    CHECK_SCRIPT(s, "class R extends RegExp {} new R('x').exec('x'); try { RegExp.$1 } catch (e) { e.name }", "TypeError");
    CHECK_SCRIPT(s, "/y/.test('y'); try { Object.getOwnPropertyDescriptor(RegExp, '$1').get.call({}) } catch (e) {"
        " e.name }", "TypeError");
    CHECK_SCRIPT(s, "var re = /a/g; re.lastIndex = 3; re.compile('b', 'i'); [re.source, re.flags, re.lastIndex].join()", "b,i,0");
    CHECK_SCRIPT(s, "class R2 extends RegExp {} try { new R2('x').compile('y') } catch (e) { e.name }", "TypeError");
    // A replacer that recompiles its RegExp leaves the replacement that the original pattern's matches give.
    CHECK_SCRIPT(s, "var re2 = /(a)/g; 'aXa'.replace(re2, function (m, g) { re2.compile('(Z)(Y)?'); return g + g; })", "aaXaa");
}

TEST_CASE("a script's completion value is what its last statement that gives one gives") {
    Scripts s;
    CHECK_SCRIPT(s, "String(eval('1; if (false) {}'))", "undefined");
    CHECK_SCRIPT(s, "String(eval('1; for (var i = 0; i < 2; ++i) {}'))", "undefined");
    CHECK_SCRIPT(s, "String(eval('1; while (true) { 2; break; }'))", "2");
    CHECK_SCRIPT(s, "String(eval('1; try { 2 } finally { 3 }'))", "2");
    CHECK_SCRIPT(s, "String(eval('1; l: try { 2 } finally { 3; break l; }'))", "3");
    CHECK_SCRIPT(s, "String(eval('1; l: { break l; }'))", "1");
    CHECK_SCRIPT(s, "String(eval('1; var x = 5; function f() {}'))", "1");
}

TEST_CASE("a statement's body is no declaration, but for an if's sloppy function and a label's") {
    Scripts s;
    CHECK_SCRIPT(s, "while (false) async function f() {}",
        "throws SyntaxError: an async function declaration cannot be the body of a statement (line 1)");
    CHECK_SCRIPT(s, "if (true) function* g() {}",
        "throws SyntaxError: a function declaration cannot be the body of a statement (line 1)");
    CHECK_SCRIPT(s, "while (false) l: function f() {}",
        "throws SyntaxError: a labelled function cannot be the body of a statement (line 1)");
    CHECK_SCRIPT(s, "l: function labelled() { return 1; } labelled()", "1");
    // A let on its own line is a name, which a semicolon ends, and on its line begins a declaration.
    CHECK_SCRIPT(s, "var let = 7; if (false) let\n{} let", "7");
    CHECK_SCRIPT(s, "if (true) let x = 1", "throws SyntaxError: a lexical declaration cannot be the body of a statement (line 1)");
    CHECK_SCRIPT(s, "let\nlet = 1", "throws SyntaxError: a lexical declaration cannot bind let (line 2)");
    CHECK_SCRIPT(s, "try {} catch (e) { let e; }", "throws SyntaxError: a catch's block declares its parameter's name (line 1)");
}

TEST_CASE("a compound assignment to an element converts its key once, and leaves a local key as it was") {
    Scripts s;
    CHECK_SCRIPT(s, "var n = 0; var key = { toString() { ++n; return 'k'; } }; var o = { k: 1 }; o[key] += 2;"
        " o[key]++; [o.k, n].join()", "4,2");
    CHECK_SCRIPT(s, "var i = 1.5; var p = {}; p[i] = 1; p[i] += 1; [typeof i, p[1.5]].join()", "number,2");
    CHECK_SCRIPT(s, "var nothing = null; try { nothing[key] += 1; } catch (e) { [e.name, n].join() }", "TypeError,2");
    CHECK_SCRIPT(s, "eval('1 + 1')", "2");
}

TEST_CASE("a reference to a name that a with's object holds is resolved before what it assigns is evaluated") {
    Scripts s;
    CHECK_SCRIPT(s, "(function () { var x = 0; var scope = { x: 1 }; with (scope) { x = (delete scope.x, 2); }"
        " return [scope.x, x].join(); })()", "2,0");
    CHECK_SCRIPT(s, "(function () { var x = 0; var scope = { x: 1 }; with (scope) { x += (delete scope.x, 2); }"
        " return [scope.x, x].join(); })()", "3,0");
    CHECK_SCRIPT(s, "(function () { var x = 0; var scope = {}; with (scope) { x = (scope.x = 5, 2); }"
        " return [scope.x, x].join(); })()", "5,2");
}

TEST_CASE("a parameter's default reads the parameters before it, and the others are in their dead zone") {
    Scripts s;
    CHECK_SCRIPT(s, "(function (a, b = a + 1) { return b; })(1)", "2");
    CHECK_SCRIPT(s, "(function (a = b, b) {})()", "throws ReferenceError: b is not initialized");
    CHECK_SCRIPT(s, "(function (a = a) {})()", "throws ReferenceError: a is not initialized");
    CHECK_SCRIPT(s, "(function ([a, b = a]) { return b; })([3])", "3");
    CHECK_SCRIPT(s, "(function (a = () => b, b = 2) { return a(); })()", "2");
}

TEST_CASE("a function whose parameters have expressions keeps its body's vars apart from them") {
    Scripts s;
    CHECK_SCRIPT(s, "var x = 'outside'; var probe; (function (_ = probe = () => x) { var x = 'inside'; })(); probe()",
        "outside");
    CHECK_SCRIPT(s, "(function (a, b = 1) { var a; return a; })(5)", "5");
    CHECK_SCRIPT(s, "(function (a, b = 1) { var a = 2; return [a, arguments[0]].join(); })(5)", "2,5");
    CHECK_SCRIPT(s, "(function (a = 1) { eval('var e = 3'); return e; })()", "3");
    CHECK_SCRIPT(s, "(function* (a = 1) { var v = a + 1; yield v; })().next().value", "2");
    // A var named arguments starts as the arguments object, which the parameters have.
    CHECK_SCRIPT(s, "(function (a = 0) { var arguments; return typeof arguments + arguments.length; })(1, 2)", "object2");
    CHECK_SCRIPT(s, "(function (a = 0) { { var arguments; } return (() => arguments[1])(); })(1, 2)", "2");
    // A Function's body is scanned apart from its parameters, whose text it does not share.
    CHECK_SCRIPT(s, "Function('a = (1)', 'f = (x) => x * 2; return f(a)')()", "2");
    CHECK_SCRIPT(s, "Function('a = (x) => x', 'var f = (1); return f')()", "1");
}

TEST_CASE("a sloppy function reflects its activations in its caller and arguments") {
    Scripts s;
    CHECK_SCRIPT(s, "function inner() { return inner.caller; } function outer() { return inner(); } outer() === outer", "true");
    CHECK_SCRIPT(s, "function f() { return f.arguments.length + ':' + f.arguments[1]; } f(1, 2, 3)", "3:2");
    CHECK_SCRIPT(s, "function idle() {} [idle.caller, idle.arguments].join() + typeof idle.caller", ",object");
    // A strict caller is not revealed, and a strict function has no such properties of its own.
    CHECK_SCRIPT(s, "function g() { return g.caller; } (function () { 'use strict'; return g(); })()", "null");
    CHECK_SCRIPT(s, "(function () { 'use strict'; }).hasOwnProperty('caller') + ',' + (() => 0).hasOwnProperty('caller')",
        "false,false");
}

TEST_CASE("anonymous functions take the names of what they are assigned to") {
    Scripts s;
    CHECK_SCRIPT(s, "var k = Symbol('sym'); ({ [k]: function () {} })[k].name", "[sym]");
    CHECK_SCRIPT(s, "({ ['x' + 1]: class {} }).x1.name + ',' + ({ ['y']: class { static name() {} } }).y.name()",
        "x1,undefined");
    CHECK_SCRIPT(s, "var d = Object.getOwnPropertyDescriptor({ get id() {}, set ['i' + 'd'](v) {} }, 'id'); d.get.name + ','"
        " + d.set.name", "get id,set id");
    CHECK_SCRIPT(s, "var a = 0, b = 1, c; a ||= () => 0; b &&= function () {}; c ?\?= class {}; [a.name, b.name, c.name].join()",
        "a,b,c");
    CHECK_SCRIPT(s, "var p; (p) = function () {}; p.name", "");
    // A computed key converts before the value evaluates.
    CHECK_SCRIPT(s, "var log = []; ({ [{ toString() { log.push('key'); return 'k'; } }]: log.push('value') }); log.join()",
        "key,value");
}

TEST_CASE("a generator's return at a yield in an array pattern closes the pattern's iterator") {
    Scripts s;
    CHECK_SCRIPT(s, "var closed = 0; var it = { [Symbol.iterator]() { return this; }, next() { return { done: false }; },"
        " return() { ++closed; return {}; } }; function* g() { var a; [a = yield] = it; } var gen = g(); gen.next();"
        " gen.return(1); closed", "1");
    // A done iterator is not closed.
    CHECK_SCRIPT(s, "var closed = 0; var it = { [Symbol.iterator]() { return this; }, next() { return { done: true }; },"
        " return() { ++closed; return {}; } }; function* g() { var a, b; [a, b = yield] = it; } var gen = g();"
        " gen.next(); gen.return(1); closed", "0");
}

TEST_CASE("a named function expression's own name is immutable") {
    Scripts s;
    CHECK_SCRIPT(s, "(function f() { f = 1; return typeof f; })()", "function");
    CHECK_SCRIPT(s, "(function f() { 'use strict'; (() => { f = 1; })(); })()", "throws TypeError: f is a constant");
}

TEST_CASE("an eval in a function's parameters declares no var of a parameter's name") {
    Scripts s;
    CHECK_SCRIPT(s, "(function (a = eval('var a = 1')) {})()",
        "throws SyntaxError: an eval in a function's parameters declares the name of a parameter (line 1)");
    CHECK_SCRIPT(s, "(function (a = eval('var b = 2'), c = b) { return c; })()", "2");
}

TEST_CASE("a super reference takes its base before its key converts") {
    Scripts s;
    CHECK_SCRIPT(s, "var o = { m() { return super.x; } }; Object.setPrototypeOf(o, null); o.m()",
        "throws TypeError: super has no prototype to reach");
    CHECK_SCRIPT(s, "var a = { p: 1 }, b = { p: -1 }; var key = { toString() { Object.setPrototypeOf(o, b); return 'p'; } };"
        " var o = { __proto__: a, m() { return super[key] += 1; } }; o.m()", "2");
    // A sloppy write that fails is silent, and a strict one throws.
    CHECK_SCRIPT(s, "var o = { m() { Object.freeze(o); super.y = 1; return 'quiet'; } }; o.m()", "quiet");
    CHECK_SCRIPT(s, "var o = { m() { 'use strict'; Object.freeze(o); super.y = 1; } }; o.m()",
        "throws TypeError: cannot assign to the property 'y'");
    CHECK_SCRIPT(s, "var o = { m() { delete super[{ toString() { throw 1; } }]; } }; o.m()",
        "throws ReferenceError: a super property cannot be deleted");
}

TEST_CASE("a pattern may name __proto__ twice, and a literal may not set it twice") {
    Scripts s;
    CHECK_SCRIPT(s, "var a, b; ({ __proto__: a, __proto__: b } = { __proto__: null }); [a, b].join()", ",");
    CHECK_SCRIPT(s, "({ __proto__: null, __proto__: null })", "throws SyntaxError: __proto__ is set twice (line 1)");
}

TEST_CASE("new takes its constructor's value before its arguments") {
    Scripts s;
    CHECK_SCRIPT(s, "(function () { var x = function () { this.foo = 42; }; var r = new x(x = 1); return [x, r.foo].join(); })()",
        "1,42");
}

TEST_CASE("a finally left by a break completes with its own value") {
    Scripts s;
    CHECK_SCRIPT(s, "eval('99; do { -99; try { 39 } finally { break; } } while (false);')", "undefined");
    CHECK_SCRIPT(s, "eval('99; do { -99; try { 39 } finally { 42; break; } } while (false);')", "42");
    CHECK_SCRIPT(s, "eval('99; do { -99; try { 39 } finally { 42; } } while (false);')", "39");
}

TEST_CASE("a var's name resolves before its initializer") {
    Scripts s;
    CHECK_SCRIPT(s, "var obj = { id: 1 }; with (obj) { var id = delete obj.id; } [obj.id, id].join()", "true,");
}

TEST_CASE("a sloppy function's arguments map to its parameters") {
    Scripts s;
    CHECK_SCRIPT(s, "(function (a, b) { a = 1; arguments[1] = 2; return [arguments[0], b].join(); })(9, 9)", "1,2");
    // A parameter that the call does not pass maps nothing.
    CHECK_SCRIPT(s, "(function (a, b) { b = 2; return arguments[1]; })(9)", "undefined");
    // Deleting, or defining as an accessor or as read only, ends an element's mapping.
    CHECK_SCRIPT(s, "(function (a) { delete arguments[0]; arguments[0] = 2; return a; })(9)", "9");
    CHECK_SCRIPT(s, "(function (a) { Object.defineProperty(arguments, '0', { value: 3, writable: false }); a = 4;"
        " return arguments[0]; })(9)", "3");
    CHECK_SCRIPT(s, "(function (a) { Object.freeze(arguments); a = 5; return arguments[0]; })(9)", "9");
    // A later parameter of a name hides an earlier one's mapping, and a closure's write reaches the element.
    CHECK_SCRIPT(s, "(function (a, a) { a = 7; return [arguments[0], arguments[1]].join(); })(1, 2)", "1,7");
    CHECK_SCRIPT(s, "(function (a) { (function () { a = 8; })(); return arguments[0]; })(9)", "8");
    // Strict code and parameters that are not simple map nothing.
    CHECK_SCRIPT(s, "(function (a) { 'use strict'; a = 1; return arguments[0]; })(9)", "9");
    CHECK_SCRIPT(s, "(function (a, b = 0) { a = 1; return arguments[0]; })(9)", "9");
    CHECK_SCRIPT(s, "(function (a) { return Object.prototype.toString.call(arguments); })()", "[object Arguments]");
}

TEST_CASE("push runs a setter that the prototype chain has for an index") {
    Scripts s;
    CHECK_SCRIPT(s, "var a = []; var calls = 0; Object.defineProperty(Array.prototype, '0', { set(v) { ++calls;"
        " Object.freeze(a); }, configurable: true }); var r; try { a.push(1); r = 'pushed'; } catch (e) {"
        " r = e.constructor.name; } delete Array.prototype[0]; [r, calls, a.length].join()", "TypeError,1,0");
}

TEST_CASE("a String object's indices cannot be deleted") {
    Scripts s;
    CHECK_SCRIPT(s, "Reflect.deleteProperty(new String('str'), 0) + ',' + Reflect.deleteProperty(new String('str'), 3)",
        "false,true");
    CHECK_SCRIPT(s, "'use strict'; delete new String('str')[0]", "throws TypeError: cannot delete a non-configurable property");
}

TEST_CASE("Promise.try does not wrap a promise of its receiver") {
    Scripts s;
    CHECK_SCRIPT(s, "var p = Promise.resolve(); Promise.try(() => p) === p", "true");
}

TEST_CASE("Number operations round each, without fusing") {
    Scripts s;
    CHECK_SCRIPT(s, "Date.UTC(1970, 0, 213503982336, 0, 0, 0, -18446744073709552000)", "34447360");
}

TEST_CASE("a with's object is asked again for a name that it held") {
    Scripts s;
    CHECK_SCRIPT(s, "var env = { binding: 0, get [Symbol.unscopables]() { delete env.binding; return null; } }; var r;"
        " with (env) { r = (function () { 'use strict'; try { return binding; } catch (e) { return e.name; } })(); } r",
        "ReferenceError");
    CHECK_SCRIPT(s, "var env = { binding: 0, get [Symbol.unscopables]() { delete env.binding; return null; } };"
        " with (env) { typeof binding; }", "undefined");
}

TEST_CASE("a for loop's first iteration copies the bindings that its initializers' closures keep") {
    Scripts s;
    CHECK_SCRIPT(s, "var before, run = true; for (let x = 'outside', _ = before = () => x; run; run = false) x = 'inside';"
        " before()", "outside");
}

TEST_CASE("a pattern's name that a with's object may hold resolves before the value is read") {
    Scripts s;
    CHECK_SCRIPT(s, "var log = []; var env = new Proxy({}, { has(t, k) { log.push(k); return false; } });"
        " var source = { get p() { log.push('get'); } }; var target; with (env) { var { p: target } = source; } log.join()",
        "source,target,get");
}

TEST_CASE("JSON works through any object, and keeps the source of what it parses") {
    Scripts s;
    CHECK_SCRIPT(s, "JSON.stringify(new Proxy([1, { a: 2 }], {}))", "[1,{\"a\":2}]");
    CHECK_SCRIPT(s, "JSON.stringify({ a: 1, b: 2 }, new Proxy(['b'], {}))", "{\"b\":2}");
    CHECK_SCRIPT(s, "JSON.stringify({ n: JSON.rawJSON('1e1000') })", "{\"n\":1e1000}");
    CHECK_SCRIPT(s, "var r = JSON.rawJSON('\"x\"'); [JSON.isRawJSON(r), Object.isFrozen(r), Object.getPrototypeOf(r)].join()",
        "true,true,");
    CHECK_SCRIPT(s, "try { JSON.rawJSON('{}'); } catch (e) { e.name }", "SyntaxError");
    CHECK_SCRIPT(s, "var seen = []; JSON.parse('[1.50, \"a\", {\"k\": -0}]', (k, v, c) => (seen.push(c.source), v));"
        " seen.join('|')", "1.50|\"a\"|-0||");
    // A value that a reviver replaced has no source.
    CHECK_SCRIPT(s, "var seen = []; JSON.parse('[1, 2]', function (k, v, c) { if (k === '0') this[1] = 3;"
        " seen.push(c.source); return v; }); seen.join('|')", "1||");
}

TEST_CASE("a strict assignment to a name that does not resolve throws, even once its value makes the name") {
    Scripts s;
    CHECK_SCRIPT(s, "'use strict'; madeLater = (globalThis.madeLater = 5);", "throws ReferenceError: madeLater is not defined");
    CHECK_SCRIPT(s, "'use strict'; globalThis.madeBefore = 1; madeBefore = 2; madeBefore", "2");
}

TEST_CASE("control flow") {
    Scripts s;
    CHECK_SCRIPT(s, "var t = 0; for (var i = 0; i < 10; i++) { if (i == 5) continue; if (i == 8) break; t += i; } t", "23");
    CHECK_SCRIPT(s, "var w = 0; while (w < 5) w++; w", "5");
    CHECK_SCRIPT(s, "var d = 0; do { d++; } while (d < 0); d", "1");
    CHECK_SCRIPT(s, "var k = []; for (var p in { a: 1, b: 2 }) k.push(p); k.join()", "a,b");
    CHECK_SCRIPT(s, "var v = []; for (const x of [1, 2, 3]) v.push(x * 2); v.join()", "2,4,6");
    CHECK_SCRIPT(s, "var cs = ''; for (const c of 'abc') cs = c + cs; cs", "cba");
    CHECK_SCRIPT(s, "outer: for (var a = 0; a < 3; a++) { for (var b = 0; b < 3; b++) { if (b == 1) continue outer;"
        " if (a == 2) break outer; } } a + ',' + b", "2,0");
    CHECK_SCRIPT(s, "function sw(x) { switch (x) { case 1: return 'one'; case 2: case 3: return 'few';"
        " default: return 'many'; } } [sw(1), sw(3), sw(9)].join()", "one,few,many");
    CHECK_SCRIPT(s, "var fall = ''; switch (2) { case 1: fall += 1; case 2: fall += 2; case 3: fall += 3; break;"
        " case 4: fall += 4; } fall", "23");
    CHECK_SCRIPT(s, "try { throw 1; } catch (e) { e + 1 }", "2");
    CHECK_SCRIPT(s, "var log = ''; function tf() { try { return 'try'; } finally { log += 'finally'; } }"
        " tf() + log", "tryfinally");
    CHECK_SCRIPT(s, "function tf2() { try { throw new Error('x'); } catch (e) { return e.message; } finally {"
        " log = 'done'; } } tf2() + log", "xdone");
    CHECK_SCRIPT(s, "var n = 0; for (var q = 0; q < 3; q++) { try { if (q == 1) continue; n += 10; } finally {"
        " n += 1; } } n", "23");
    CHECK_SCRIPT(s, "null.x", "throws TypeError: cannot read property 'x' of null");
    CHECK_SCRIPT(s, "undefined()", "throws TypeError: undefined is not a function");
    CHECK_SCRIPT(s, "function deep() { return deep(); } deep()", "throws RangeError: Maximum call stack size exceeded");
}

// Running out of stack throws a RangeError that unwinds like any exception, through native frames and the script they
// call alike: what the frames made stays as reachable as script left it, and the heap goes on collecting and running.
TEST_CASE("a RangeError from stack exhaustion unwinds through native calls and leaves the heap sound") {
    Scripts s;
    CHECK_SCRIPT(s, "var kept = []; function viaMap(n) { kept.push({ n }); return [n].map(m => viaMap(m + 1)); }"
        " try { viaMap(0); } catch (e) { e instanceof RangeError && kept.length > 100 }", "true");
    CHECK_SCRIPT(s, "function viaToJson(n) { return JSON.stringify({ toJSON() { return viaToJson(n + 1); } }); }"
        " try { viaToJson(0); } catch (e) { e.name }", "RangeError");
    CHECK_SCRIPT(s, "class Deep { constructor(n) { this.child = new Deep(n + 1); } }"
        " try { new Deep(0); } catch (e) { e.name }", "RangeError");
    CHECK_SCRIPT(s, "function* nest(n) { yield* nest(n + 1); } try { nest(0).next(); } catch (e) { e.name }",
        "RangeError");
    CHECK_SCRIPT(s, "var getter = { get v() { return [this].map(o => o.v)[0]; } }; try { getter.v; } catch (e) {"
        " e.name }", "RangeError");
    prJsHeapCollect(s.heap);
    CHECK_SCRIPT(s, "kept.every((o, i) => o.n === i) && kept.length > 100", "true");
    CHECK_SCRIPT(s, "kept = null; [1, 2, 3].map(x => x * 2).join()", "2,4,6");
    prJsHeapCollect(s.heap);
    CHECK_SCRIPT(s, "function again(n) { return n === 0 ? 'done' : again(n - 1); } again(1000)", "done");
}

TEST_CASE("objects, prototypes and accessors") {
    Scripts s;
    CHECK_SCRIPT(s, "var o = { a: 1, 'b': 2, [1 + 2]: 3 }; o.a + o.b + o[3]", "6");
    CHECK_SCRIPT(s, "var p = { get x() { return this._x * 2; }, set x(v) { this._x = v; } }; p.x = 4; p.x", "8");
    CHECK_SCRIPT(s, "function P(n) { this.n = n; } P.prototype.twice = function () { return this.n * 2; };"
        " new P(21).twice()", "42");
    CHECK_SCRIPT(s, "new P(1) instanceof P && !({} instanceof P)", "true");
    CHECK_SCRIPT(s, "var c = Object.create({ inherited: 1 }); c.own = 2; [c.inherited, c.hasOwnProperty('inherited'),"
        " 'inherited' in c].join()", "1,false,true");
    CHECK_SCRIPT(s, "var d = {}; Object.defineProperty(d, 'ro', { value: 1 }); d.ro = 2;"
        " [d.ro, Object.keys(d).length].join()", "1,0");
    CHECK_SCRIPT(s, "'use strict'; var e = Object.freeze({ a: 1 }); e.a = 2",
        "throws TypeError: cannot assign to the property 'a'");
    CHECK_SCRIPT(s, "var f = { x: 1, y: 2 }; delete f.x; Object.keys(f).join()", "y");
    CHECK_SCRIPT(s, "Object.getPrototypeOf([]) === Array.prototype", "true");
    CHECK_SCRIPT(s, "var g = {}; Object.setPrototypeOf(g, { hi: 'hi' }); g.hi", "hi");
    CHECK_SCRIPT(s, "String({})", "[object Object]");
    CHECK_SCRIPT(s, "({ valueOf() { return 41; } }) + 1", "42");
    CHECK_SCRIPT(s, "({ toString() { return 'ts'; } }) + ''", "ts");
    CHECK_SCRIPT(s, "var h = {}; for (var i = 0; i < 100; i++) h['k' + i] = i; h.k99 + Object.keys(h).length", "199");
    CHECK_SCRIPT(s, "var n = { 2: 'b', 1: 'a', z: 'z' }; Object.keys(n).join()", "1,2,z");
    CHECK_SCRIPT(s, "Object.entries({ a: 1, b: 2 }).join(';')", "a,1;b,2");
    CHECK_SCRIPT(s, "Object.assign({ a: 1 }, { b: 2 }, { a: 3 }).a", "3");
    CHECK_SCRIPT(s, "var desc = Object.getOwnPropertyDescriptor({ get q() { return 1; } }, 'q');"
        " typeof desc.get + desc.enumerable", "functiontrue");
    CHECK_SCRIPT(s, "var w = { a: 1 }; with (w) { a = 2; var b = a + 1; } w.a + ',' + b", "2,3");
}

TEST_CASE("functions") {
    Scripts s;
    CHECK_SCRIPT(s, "function f(a, b) { return this.base + a + b; } f.call({ base: 1 }, 2, 3)", "6");
    CHECK_SCRIPT(s, "f.apply({ base: 1 }, [2, 3])", "6");
    CHECK_SCRIPT(s, "var g = f.bind({ base: 10 }, 1); g(2) + ',' + g.length + ',' + g.name", "13,1,bound f");
    CHECK_SCRIPT(s, "f.length + f.name", "2f");
    CHECK_SCRIPT(s, "new Function('a', 'b', 'return a * b')(6, 7)", "42");
    CHECK_SCRIPT(s, "var Bound = function (x) { this.x = x; }.bind(null, 5); new Bound().x", "5");
    CHECK_SCRIPT(s, "(() => 1).prototype", "undefined");
    CHECK_SCRIPT(s, "new (() => 1)()", "throws TypeError: value is not a constructor");
}

TEST_CASE("arrays") {
    Scripts s;
    CHECK_SCRIPT(s, "[1, 2, 3].length", "3");
    CHECK_SCRIPT(s, "var a = [1, , 3]; a.length + ',' + (1 in a)", "3,false");
    CHECK_SCRIPT(s, "var b = []; b[5] = 1; b.length", "6");
    CHECK_SCRIPT(s, "var c = [1, 2, 3, 4]; c.length = 2; c.join()", "1,2");
    CHECK_SCRIPT(s, "[3, 1, 2].sort().join()", "1,2,3");
    CHECK_SCRIPT(s, "[10, 9, 1].sort().join()", "1,10,9");
    CHECK_SCRIPT(s, "[10, 9, 1].sort((x, y) => x - y).join()", "1,9,10");
    CHECK_SCRIPT(s, "[1, 2, 3, 4].filter(x => x % 2).map(x => x * 10).join()", "10,30");
    CHECK_SCRIPT(s, "[1, 2, 3].reduce((x, y) => x + y, 10)", "16");
    CHECK_SCRIPT(s, "[[1, 2, 3].indexOf(2), [1, 2, 3].lastIndexOf(9), [NaN].includes(NaN), [NaN].indexOf(NaN)].join()",
        "1,-1,true,-1");
    CHECK_SCRIPT(s, "[1, 2, 3, 4, 5].slice(1, -1).join()", "2,3,4");
    CHECK_SCRIPT(s, "var d = [1, 2, 3, 4, 5]; var r = d.splice(1, 2, 'a', 'b', 'c'); d.join() + ';' + r.join()",
        "1,a,b,c,4,5;2,3");
    CHECK_SCRIPT(s, "var e = [1]; e.push(2, 3); e.unshift(0); e.pop() + e.shift() + e.join()", "31,2");
    CHECK_SCRIPT(s, "[1, [2, 3]].concat([4], 5).length", "4");
    CHECK_SCRIPT(s, "[1, 2, 3].reverse().join('-')", "3-2-1");
    CHECK_SCRIPT(s, "Array.isArray([]) && !Array.isArray({})", "true");
    CHECK_SCRIPT(s, "new Array(3).length + new Array(1, 2).join()", "31,2");
    CHECK_SCRIPT(s, "[1, 2, 3].find(x => x > 1) + [1, 2, 3].findIndex(x => x > 5)", "1");
    CHECK_SCRIPT(s, "[1, 2].some(x => x > 1) + ',' + [1, 2].every(x => x > 1)", "true,false");
    CHECK_SCRIPT(s, "Array.prototype.map.call({ length: 2, 0: 'a', 1: 'b' }, x => x + x).join()", "aa,bb");
    CHECK_SCRIPT(s, "[1, [2, null]].toString()", "1,2,");
    CHECK_SCRIPT(s, "var f = []; for (var i = 0; i < 5000; i++) f.push(i); f.reduce((x, y) => x + y)", "12497500");
}

TEST_CASE("strings") {
    Scripts s;
    CHECK_SCRIPT(s, "'hello'.length + 'hello'[1] + 'hello'.charAt(4)", "5eo");
    CHECK_SCRIPT(s, "'abc'.charCodeAt(1)", "98");
    CHECK_SCRIPT(s, "'a,b,,c'.split(',').length", "4");
    CHECK_SCRIPT(s, "'abc'.split('').join('-')", "a-b-c");
    CHECK_SCRIPT(s, "'Hello'.toUpperCase() + 'Hello'.toLowerCase()", "HELLOhello");
    CHECK_SCRIPT(s, "'  x  '.trim() + '|'", "x|");
    CHECK_SCRIPT(s, "'abcdef'.slice(-3) + 'abcdef'.substring(4, 1) + 'abcdef'.substr(1, 2)", "defbcdbc");
    CHECK_SCRIPT(s, "['banana'.indexOf('an'), 'banana'.lastIndexOf('an'), 'banana'.includes('nan')].join()",
        "1,3,true");
    CHECK_SCRIPT(s, "'ab'.repeat(3) + '5'.padStart(3, '0') + 'x'.padEnd(3, '.')", "ababab005x..");
    CHECK_SCRIPT(s, "'a-b-c'.replace('-', '+')", "a+b-c");
    CHECK_SCRIPT(s, "String.fromCharCode(72, 105)", "Hi");
    CHECK_SCRIPT(s, "'abc' < 'abd' && 'B' < 'a'", "true");
    CHECK_SCRIPT(s, "new String('ab').length + typeof new String('ab')", "2object");
    CHECK_SCRIPT(s, "'\\u00e9t\\u00e9'.length", "3");
    CHECK_SCRIPT(s, "'é'.toUpperCase()", "É");
}

TEST_CASE("a string built by appending reads as the same text, however deep its appends") {
    const bool stresses[] = {false, true};
    for (bool stress : stresses) {
        Scripts s(stress);
        CHECK_SCRIPT(s, "{ let t = ''; for (let i = 0; i < 2000; ++i) t += 'item ' + i + ';';"
            " [t.length, t.slice(0, 14), t.slice(-9), t.charAt(7000), t.indexOf('item 1999')].join('|') }",
            "18890|item 0;item 1;|tem 1999;|i|18880");
        // A string built by appends equals one made at once, as a value and as a property's key.
        CHECK_SCRIPT(s, "{ let t = ''; for (let i = 0; i < 100; ++i) t += 'abcdefgh'; const o = {};"
            " o['abcdefgh'.repeat(100)] = 1; [t === 'abcdefgh'.repeat(100), o[t], t < t + 'a'].join() }",
            "true,1,true");
        // Strings that share the halves of a rope keep their own text.
        CHECK_SCRIPT(s, "{ const base = 'x'.repeat(100); const a = base + 'A'.repeat(64); const b = base + 'B'.repeat(64);"
            " [a.slice(98, 102), b.slice(98, 102), (a + b).length].join() }", "xxAA,xxBB,328");
    }
    // A high surrogate that a rope ends with joins a low surrogate that the next string starts with into their pair.
    Scripts s;
    CHECK_SCRIPT(s, "{ const t = 'a'.repeat(100) + '\\uD83D'; const u = t + '\\uDE00'; [u.length, u.codePointAt(100),"
        " u === 'a'.repeat(100) + '\\u{1F600}'].join() }", "102,128512,true");
}

TEST_CASE("a string's units, where a code point above U+FFFF is two") {
    Scripts s;
    // U+1F600 is the pair D83D DE00.
    CHECK_SCRIPT(s, "{ const f = '\\u{1f600}'; [f.length, f.charCodeAt(0), f.charCodeAt(1), f.codePointAt(0),"
        " f.codePointAt(1)].join() }", "2,55357,56832,128512,56832");
    // Halves that meet become their pair again, and the pair equals itself written either way.
    CHECK_SCRIPT(s, "{ const f = '\\u{1f600}'; const h = f[0] + f[1]; [h === f, h.length, f.slice(0, 1) + f.slice(1)"
        " === f, '\\ud83d' + '\\ude00' === f, [...f].length].join() }", "true,2,true,true,1");
    CHECK_SCRIPT(s, "{ const f = 'a\\u{1f600}b'; [f.slice(1, 2).charCodeAt(0), f.slice(2).length,"
        " f.substring(2, 3).charCodeAt(0), f.split('').length].join() }", "55357,2,56832,4");
    // A search can find either half of a pair.
    CHECK_SCRIPT(s, "{ const f = 'a\\u{1f600}b'; [f.indexOf('\\ud83d'), f.indexOf('\\ude00'), f.lastIndexOf('\\ude00b'),"
        " f.includes('\\u{1f600}'), f.startsWith('\\ude00', 2), f.endsWith('a\\ud83d', 2)].join() }",
        "1,2,2,true,true,true");
    // Units order a pair before U+E000 and above, which code points would order after.
    CHECK_SCRIPT(s, "['\\u{1f600}' < '\\uffff', '\\uffff' < '\\u{1f600}', ['\\uffff', '\\u{1f600}', 'z'].sort().join('')"
        " === 'z\\u{1f600}\\uffff'].join()", "true,false,true");
    // A string past the stride of its index reads its units through it. Each repeat here is three units.
    CHECK_SCRIPT(s, "{ const t = '\\u00e9\\u{1f600}'.repeat(100); [t.length, t.charCodeAt(250), t.charCodeAt(251),"
        " t.indexOf('\\u{1f600}', 250), t.lastIndexOf('\\u00e9', 250), t.slice(149, 152).length].join() }",
        "300,55357,56832,250,249,3");
    CHECK_SCRIPT(s, "/\\ude00/.exec('x\\u{1f600}').index + ',' + /\\u{1f600}/u.exec('\\u00e9\\u{1f600}').index + ','"
        " + 'a\\u{1f600}b'.replace(/./gu, '[$&]').length + ',' + '\\u00e9\\u00e9x'.search(/x/)", "2,1,10,2");
    CHECK_SCRIPT(s, "'\\u03a3A\\u03a3'.toLowerCase() + ' ' + 'stra\\u00dfe'.toUpperCase()", "σaς STRASSE");
}

TEST_CASE("an array's element writes reach a setter that its prototype chain holds for the index") {
    Scripts s;
    CHECK_SCRIPT(s, "{ let seen = 0; Object.defineProperty(Array.prototype, '1', { set(v) { seen = v; },"
        " configurable: true }); const a = [0]; a[1] = 7; delete Array.prototype[1]; a[1] = 8;"
        " [seen, a.length, a[1]].join() }", "7,2,8");
    CHECK_SCRIPT(s, "{ const a = Object.freeze([1]); a[0] = 2; a[1] = 3; [a.length, a[0]].join() }", "1,1");
    CHECK_SCRIPT(s, "{ const a = [1, , 3]; Object.prototype[1] = 'p'; const read = a[1]; delete Object.prototype[1];"
        " read + a.length }", "p3");
}

TEST_CASE("shift, unshift, splice and pop move an array's elements as the generic steps do") {
    Scripts s;
    // Holes move as holes, and a hole that leaves reads as undefined.
    CHECK_SCRIPT(s, "{ const a = [, 1, , 3]; const f = a.shift(); [f, a.length, 0 in a, 1 in a, 2 in a].join() }",
        ",3,true,false,true");
    CHECK_SCRIPT(s, "{ const a = [1, , 3]; a.unshift(-1, 0); [a.length, 3 in a, a.join()].join(';') }",
        "5;false;-1,0,1,,3");
    CHECK_SCRIPT(s, "{ const a = [0, 1, , 3, 4]; const r = a.splice(1, 1, 'x', 'y'); [r.join(), a.length, 3 in a,"
        " a.join()].join(';') }", "1;6;false;0,x,y,,3,4");
    CHECK_SCRIPT(s, "{ const a = [0, 1, 2, 3]; a.splice(1, 2); a.join() + ';' + a.length }", "0,3;2");
    CHECK_SCRIPT(s, "{ const a = [1, , ]; const p = a.pop(); [p, a.length].join() }", ",1");
    // An index that the prototype chain answers is read through it, so the generic steps run.
    CHECK_SCRIPT(s, "{ const a = [, 1]; Array.prototype[0] = 'p'; const f = a.shift(); delete Array.prototype[0];"
        " [f, a.length, a[0]].join() }", "p,1,1");
    // A species constructor can change the array before splice moves its elements.
    CHECK_SCRIPT(s, "{ const a = [0, 1, 2, 3]; a.constructor = { [Symbol.species]: function(n) { a.length = 1;"
        " return []; } }; a.splice(0, 1); [a.length, a.join()].join(';') }", "3;,,");
    // A frozen array refuses, as the generic steps do.
    CHECK_SCRIPT(s, "{ const a = Object.freeze([1, 2]); try { a.shift(); } catch (e) { e.name }}", "TypeError");
}

TEST_CASE("typed arrays: elements by numeric keys, conversion to the element type, and views that share a buffer") {
    Scripts s;
    CHECK_SCRIPT(s, "{ const a = new Uint8Array([1, 256, -1, 1.5]); [a.length, a.join()].join(' ') }", "4 1,0,255,1");
    CHECK_SCRIPT(s, "new Uint8ClampedArray([300, -5, 1.5, 2.5, 0.5]).join()", "255,0,2,2,0");
    CHECK_SCRIPT(s, "new Int16Array([40000, -40000]).join() + ' ' + new Float32Array([0.1])[0]",
        "-25536,25536 0.10000000149011612");
    // A numeric key that is no valid index reads nothing and writes nothing, and never reaches the prototype.
    CHECK_SCRIPT(s, "{ const a = new Int8Array(2); Int8Array.prototype['-0'] = 'p'; a['-0'] = 1; a[2] = 1; a['1.5'] = 1;"
        " a.x = 1; [a['-0'], a[2], a['1.5'], a.x, '2' in a, '1' in a, Object.keys(a).join()].join() }",
        ",,,1,false,true,0,1,x");
    // Views of one buffer see each other's writes, in the host's byte order, and a DataView picks its own.
    CHECK_SCRIPT(s, "{ const b = new ArrayBuffer(4); const u = new Uint8Array(b); new Uint32Array(b)[0] = 0x01020304;"
        " const v = new DataView(b); [u.join(), v.getUint16(0), v.getUint16(0, true), u.subarray(1, 3).join()].join(' ') }",
        "4,3,2,1 1027 772 3,2");
    CHECK_SCRIPT(s, "{ const a = new Float64Array([3, NaN, -0, 0, -1]); a.sort(); [...a].map(String).join() + ' ' +"
        " Object.is(a[1], -0) }", "-1,0,0,3,NaN true");
    CHECK_SCRIPT(s, "{ const a = new Uint8Array([1, 2, 3, 4]); a.set(a.subarray(0, 3), 1); a.join() }", "1,1,2,3");
    CHECK_SCRIPT(s, "{ const a = new Int8Array(4); Object.defineProperty(a, '0', { value: 5 }); try {"
        " Object.defineProperty(a, '1', { value: 1, writable: false }); } catch (e) { a[3] = 9; } a.join() }", "5,0,0,9");
    CHECK_SCRIPT(s, "Object.prototype.toString.call(new Uint16Array(1)) + ' ' + ArrayBuffer.isView(new DataView("
        "new ArrayBuffer(1))) + ' ' + Object.getPrototypeOf(Int8Array).name", "[object Uint16Array] true TypedArray");
}

TEST_CASE("numbers, booleans and Math") {
    Scripts s;
    CHECK_SCRIPT(s, "Number('42') + Number('') + Number(' 0x10 ')", "58");
    CHECK_SCRIPT(s, "Number('12px')", "NaN");
    CHECK_SCRIPT(s, "parseInt('12px') + parseFloat('3.5e1x')", "47");
    CHECK_SCRIPT(s, "parseInt('ff', 16) + parseInt('0x10')", "271");
    CHECK_SCRIPT(s, "(255).toString(16) + (0.5).toString(2)", "ff0.1");
    CHECK_SCRIPT(s, "(1.005).toFixed(2) + ' ' + (1234.5678).toFixed(1) + ' ' + (0).toFixed(2) + ' ' +"
        " (-1.5).toFixed(0)", "1.00 1234.6 0.00 -2");
    CHECK_SCRIPT(s, "(0.000123).toFixed(5)", "0.00012");
    CHECK_SCRIPT(s, "Number.isInteger(5) && !Number.isInteger(5.5) && Number.isNaN(NaN) && !isNaN(1)", "true");
    CHECK_SCRIPT(s, "[Math.max(1, 3, 2), Math.min(4, -1), Math.abs(-5), Math.floor(2.7), Math.ceil(2.1)].join()",
        "3,-1,5,2,3");
    CHECK_SCRIPT(s, "Math.round(2.5) + Math.round(-2.5) + Math.round(0.49)", "1");
    CHECK_SCRIPT(s, "Math.sqrt(16) + Math.pow(2, 8) + Math.imul(0x7fffffff, 2)", "258");
    CHECK_SCRIPT(s, "Math.PI.toFixed(4)", "3.1416");
    CHECK_SCRIPT(s, "var r = Math.random(); r >= 0 && r < 1", "true");
    CHECK_SCRIPT(s, "new Number(5) + 1", "6");
    CHECK_SCRIPT(s, "new Boolean(false) ? 'truthy' : 'falsy'", "truthy");
    CHECK_SCRIPT(s, "Boolean('') + ',' + !!'0'", "false,true");
}

TEST_CASE("the builtins of later editions: copies of arrays, grouping, and numbers to a precision") {
    Scripts s;
    CHECK_SCRIPT(s, "[[1, [2, [3]]].flat().length, [1, [2, [3]]].flat(Infinity).join(), [1, 2].flatMap(x => [x, x * 10])"
        ".join(), [1, 2, 3].at(-1), [1, 2, 3].findLast(x => x < 3), [1, 2, 3].findLastIndex(x => x > 5)].join(' ')",
        "3 1,2,3 1,10,2,20 3 2 -1");
    CHECK_SCRIPT(s, "var a = [3, 1, , 2]; [a.toSorted().join(), a.toReversed().join(), a.toSpliced(1, 2, 9).join(),"
        " a.with(-1, 7).join(), a.join()].join(' ')", "1,2,3, 2,,1,3 3,9,2 3,1,,7 3,1,,2");
    CHECK_SCRIPT(s, "try { [1].with(5, 0); } catch (e) { e.name }", "RangeError");
    CHECK_SCRIPT(s, "[1, 2, 3, 4, 5].copyWithin(0, 3).join() + ' ' + [1, 2, 3, 4, 5].copyWithin(1, 0, 3).join()",
        "4,5,3,4,5 1,1,2,3,5");
    CHECK_SCRIPT(s, "var g = Object.groupBy([1, 2, 3, 4], x => x % 2 ? 'odd' : 'even'); Object.getPrototypeOf(g) + ' '"
        " + g.odd + ' ' + g.even + ' ' + [...Map.groupBy([1, -0, 0], x => x).keys()].map(k => Object.is(k, -0)).join()",
        "null 1,3 2,4 false,false");
    CHECK_SCRIPT(s, "JSON.stringify(Object.fromEntries([['a', 1], ['b', 2]]))", "{\"a\":1,\"b\":2}");
    // A tie rounds away from zero.
    CHECK_SCRIPT(s, "[(2.5).toFixed(0), (0.125).toFixed(2), (1.25).toPrecision(2), (123.456).toPrecision(2),"
        " (0.00000123).toPrecision(2), (12345).toExponential(), (1.5).toExponential(0), (0).toPrecision(3)].join(' ')",
        "3 0.13 1.3 1.2e+2 0.0000012 1.2345e+4 2e+0 0.00");
    CHECK_SCRIPT(s, "[String.fromCodePoint(0x1f600).length, 'abc'.at(-1), '\\uD800x'.isWellFormed(),"
        " '\\uD800x'.toWellFormed().charCodeAt(0).toString(16), 'e\\u0301'.localeCompare('\\u00e9')].join(' ')",
        "2 c false fffd 0");
    CHECK_SCRIPT(s, "[...'a1b22'.matchAll(/\\d+/g)].map(m => m[0] + '@' + m.index).join()", "1@1,22@3");
    CHECK_SCRIPT(s, "try { 'a'.matchAll(/a/); } catch (e) { e.name }", "TypeError");
    CHECK_SCRIPT(s, "new Error('m', { cause: 'c' }).cause + ' ' + ('cause' in new Error('m', {})) + ' ' +"
        " Error.isError(new TypeError()) + ' ' + Error.isError({})", "c false true false");
}

TEST_CASE("a tagged template calls its tag with the site's strings, the same object at each evaluation") {
    Scripts s;
    CHECK_SCRIPT(s, "String.raw`a\\nb${1}c\\u{41}` + ' ' + String.raw`\\r\n`.length", "a\\nb1c\\u{41} 3");
    CHECK_SCRIPT(s, "function tag(strings, ...values) { return strings; } var t = tag`x\\xgy${1}z`;"
        " [t[0], t.raw[0], t[1], t.length, Object.isFrozen(t), Object.isFrozen(t.raw),"
        " Object.getOwnPropertyDescriptor(t, 'raw').enumerable].join()", ",x\\xgy,z,2,true,true,false");
    CHECK_SCRIPT(s, "var sites = []; for (var i = 0; i < 2; ++i) sites.push(tag`same`); sites[0] === sites[1] &&"
        " tag`same` !== sites[0]", "true");
    CHECK_SCRIPT(s, "var o = { v: 3, f(s, x) { return this.v + x; } }; o.f`${4}`", "7");
    CHECK_SCRIPT(s, "`\\xg`", "throws SyntaxError: a template's escape is malformed (line 1)");
}

TEST_CASE("a numeric separator joins digits, and a hashbang comment starts a script") {
    Scripts s;
    CHECK_SCRIPT(s, "[1_000, 0x_f, 0xf_f, 0b1_0, 0o1_7, 1_0.2_5, 1e1_0, .5_5].join()",
        "throws SyntaxError: a numeric separator stands only between digits (line 1)");
    CHECK_SCRIPT(s, "[1_000, 0xf_f, 0b1_0, 0o1_7, 1_0.2_5, 1e1_0, .5_5, Number('1_0')].join()",
        "1000,255,2,15,10.25,10000000000,0.55,NaN");
    const char* misplaced[] = {"1_", "1__0", "1_.5", "1e_5", "0x_1"};
    for (const char* source : misplaced)
        CHECK_SCRIPT(s, source, "throws SyntaxError: a numeric separator stands only between digits (line 1)");
    // An integer part of 0 and a legacy octal literal take no separator, and none follows a decimal point, so a
    // separator there begins a name.
    const char* unjoined[] = {"0_1", "01_0", "1._5"};
    for (const char* source : unjoined)
        CHECK_SCRIPT(s, source, "throws SyntaxError: an identifier starts immediately after a number (line 1)");
    CHECK_SCRIPT(s, "#!/usr/bin/env node\n'after'", "after");
    CHECK_SCRIPT(s, "eval('#!comment\\n1 + 1')", "2");
    CHECK_SCRIPT(s, "try { Function('#!x', ''); 'parsed' } catch (e) { e.name }", "SyntaxError");
    CHECK_SCRIPT(s, "' '; #!x", "throws SyntaxError: unexpected character (line 1)");
}

TEST_CASE("errors") {
    Scripts s;
    CHECK_SCRIPT(s, "new Error('boom').message", "boom");
    CHECK_SCRIPT(s, "String(new TypeError('bad'))", "TypeError: bad");
    CHECK_SCRIPT(s, "new RangeError('r') instanceof Error", "true");
    CHECK_SCRIPT(s, "try { null.f(); } catch (e) { e instanceof TypeError }", "true");
    CHECK_SCRIPT(s, "throw new Error('up')", "throws Error: up");
    CHECK_SCRIPT(s, "1 +", "throws SyntaxError: unexpected token (line 1)");
}

TEST_CASE("JSON") {
    Scripts s;
    CHECK_SCRIPT(s, "var o = JSON.parse('{\"a\": [1, 2.5, \"x\", null, true], \"b\": {\"c\": \"\\\\ud800\"}}');"
        " [o.a.length, o.a[1], o.a[2], o.a[3], o.a[4], o.b.c.length, o.b.c.charCodeAt(0)].join()",
        "5,2.5,x,,true,1,55296");
    CHECK_SCRIPT(s, "JSON.parse('{\"a\": 1, \"b\": 2, \"a\": 3}', function (k, v) { return k == 'b' ? undefined :"
        " v; }).a", "3");
    CHECK_SCRIPT(s, "JSON.parse('[1,]')", "throws SyntaxError: JSON.parse found text that is not JSON");
    CHECK_SCRIPT(s, "JSON.stringify({ a: [1, 'x', null, undefined, function () {}], b: undefined, c: new Number(2),"
        " d: { toJSON() { return 'D'; } }, e: 1e21, f: -0 })", "{\"a\":[1,\"x\",null,null,null],\"c\":2,\"d\":\"D\","
        "\"e\":1e+21,\"f\":0}");
    CHECK_SCRIPT(s, "JSON.stringify({ a: 1, b: [2] }, null, 2)", "{\n  \"a\": 1,\n  \"b\": [\n    2\n  ]\n}");
    CHECK_SCRIPT(s, "JSON.stringify({ a: 1, b: 2, c: 3 }, ['c', 'a'])", "{\"c\":3,\"a\":1}");
    CHECK_SCRIPT(s, "JSON.stringify({ a: 1, b: 'x' }, function (k, v) { return typeof v == 'number' ? v * 10 : v; })",
        "{\"a\":10,\"b\":\"x\"}");
    CHECK_SCRIPT(s, "JSON.stringify('\\ud800') + typeof JSON.stringify(undefined)", "\"\\ud800\"undefined");
    CHECK_SCRIPT(s, "var cyclic = {}; cyclic.self = cyclic; JSON.stringify(cyclic)",
        "throws TypeError: JSON.stringify cannot write a cyclic structure");
}

TEST_CASE("RegExp") {
    Scripts s;
    CHECK_SCRIPT(s, "/(\\d+)-(?<b>\\d+)/.exec('a 12-34 b').join() + ',' + /(\\d+)-(?<b>\\d+)/.exec('12-34').groups.b",
        "12-34,12,34,34");
    CHECK_SCRIPT(s, "var re = /o/g; [re.test('foo'), re.lastIndex, re.test('foo'), re.lastIndex, re.test('foo')].join()",
        "true,2,true,3,false");
    CHECK_SCRIPT(s, "'a1b22c333'.match(/\\d+/g).join()", "1,22,333");
    CHECK_SCRIPT(s, "'John Smith'.replace(/(\\w+)\\s(\\w+)/, '$2, $1')", "Smith, John");
    CHECK_SCRIPT(s, "'aaa'.replace(/a/g, function (m, i) { return i; })", "012");
    CHECK_SCRIPT(s, "'x-y_z'.split(/[-_]/).join()", "x,y,z");
    CHECK_SCRIPT(s, "'abc'.split(/(b)/).join()", "a,b,c");
    CHECK_SCRIPT(s, "'Hello'.search(/l+/) + ',' + 'abc'.replaceAll('b', '[$&]')", "2,a[b]c");
    CHECK_SCRIPT(s, "String(/a\\/b/gi) + new RegExp('x', 'y').flags + RegExp('a/b').source", "/a\\/b/giya\\/b");
    CHECK_SCRIPT(s, "/ABC/i.test('xabcx') && !/^b/m.test('ab') && /^b/m.test('a\\nb')", "true");
    CHECK_SCRIPT(s, "new RegExp('(')", "throws SyntaxError: invalid regular expression");
    CHECK_SCRIPT(s, "/a/gg", "throws SyntaxError: invalid flags of a regular expression (line 1)");
    CHECK_SCRIPT(s, "var n = 10 / 2 / 5; n", "1");
}

TEST_CASE("Date") {
    Scripts s;
    CHECK_SCRIPT(s, "new Date(Date.UTC(2024, 1, 29, 12, 30, 45, 6)).toISOString()", "2024-02-29T12:30:45.006Z");
    CHECK_SCRIPT(s, "new Date(0).toUTCString()", "Thu, 01 Jan 1970 00:00:00 GMT");
    CHECK_SCRIPT(s, "Date.parse('2024-02-29') + ',' + Date.parse('1970-01-01T00:00:01Z') + ',' +"
        " Date.parse('Thu, 01 Jan 1970 00:00:00 GMT')", "1709164800000,1000,0");
    CHECK_SCRIPT(s, "var d = new Date(2020, 0, 31); d.setMonth(1); [d.getMonth(), d.getDate()].join()", "2,2");
    CHECK_SCRIPT(s, "var e = new Date(2000, 5, 15, 10, 20); Date.parse(e.toString()) == e.getTime() &&"
        " Date.parse(e.toUTCString()) == e.getTime()", "true");
    CHECK_SCRIPT(s, "new Date(NaN) + '|' + new Date(8.64e15 + 1).getTime()", "Invalid Date|NaN");
    CHECK_SCRIPT(s, "new Date(Date.UTC(-1, 0)).toISOString() + ' ' + new Date(8.64e15).toISOString()",
        "-000001-01-01T00:00:00.000Z +275760-09-13T00:00:00.000Z");
    CHECK_SCRIPT(s, "typeof (new Date(0) + 1) + ',' + (new Date(5) - 0)", "string,5");
    CHECK_SCRIPT(s, "JSON.stringify({ d: new Date(0) })", "{\"d\":\"1970-01-01T00:00:00.000Z\"}");
    CHECK_SCRIPT(s, "Object.prototype.toString.call(new Date())", "[object Date]");
    CHECK_SCRIPT(s, "new Date(99, 0).getFullYear() + ',' + new Date(Date.UTC(2021, 3, 4)).getUTCDay()", "1999,0");
}

TEST_CASE("classes") {
    Scripts s;
    CHECK_SCRIPT(s, "class A { constructor(x) { this.x = x; } get double() { return this.x * 2; } static make() {"
        " return new A(5); } } A.make().double + ',' + typeof A + ',' + Object.keys(A.prototype).length", "10,function,0");
    CHECK_SCRIPT(s, "class B extends A { constructor() { super(7); this.y = 1; } get double() { return super.double + 1;"
        " } } var b = new B(); [b.x, b.y, b.double, b instanceof A, Object.getPrototypeOf(B) === A].join()",
        "7,1,15,true,true");
    CHECK_SCRIPT(s, "class C { a = 1; b = this.a + 1; static s = 'S'; static { this.t = this.s + 'T'; } } var c = new C();"
        " [c.a, c.b, C.s, C.t].join()", "1,2,S,ST");
    CHECK_SCRIPT(s, "class D extends C { c = this.b + 1; } var d = new D(); [d.a, d.b, d.c].join()", "1,2,3");
    CHECK_SCRIPT(s, "A()", "throws TypeError: a class's constructor is called without new");
    CHECK_SCRIPT(s, "class E extends A { constructor() { this.z = 1; } } new E()",
        "throws ReferenceError: this is not initialized");
    CHECK_SCRIPT(s, "class F extends Error { constructor(m) { super(m); this.name = 'F'; } } var f = new F('oops');"
        " [f instanceof F, f instanceof Error, String(f)].join()", "true,true,F: oops");
    CHECK_SCRIPT(s, "class G extends Array {} var g = new G(); g.push(1, 2); [g.length, g instanceof G,"
        " Array.isArray(g)].join()", "2,true,true");
    CHECK_SCRIPT(s, "var H = class { m() { return 'm'; } }; H.name + new H().m()", "Hm");
    CHECK_SCRIPT(s, "function N() { this.v = new.target === N; } function O() { return new.target; } [new N().v, O()].join()",
        "true,");
    CHECK_SCRIPT(s, "class K { ['x' + 1]() { return 1; } }; typeof new K().x1", "function");
    CHECK_SCRIPT(s, "var o = { m() { return super.toString === Object.prototype.toString; } }; o.m()", "true");
    CHECK_SCRIPT(s, "class L extends A { constructor() { var f = () => super(3); f(); } } new L().x", "3");
    CHECK_SCRIPT(s, "class M { constructor() {} constructor() {} }",
        "throws SyntaxError: a class has more than one constructor (line 1)");
    CHECK_SCRIPT(s, "function P() { super.x; }", "throws SyntaxError: super's property outside a method (line 1)");
}

TEST_CASE("symbols") {
    Scripts s;
    CHECK_SCRIPT(s, "var a = Symbol('a'); var o = { [a]: 1, b: 2 }; [typeof a, o[a], Object.keys(o).length,"
        " Object.getOwnPropertySymbols(o).length, String(a), a.description].join()", "symbol,1,1,1,Symbol(a),a");
    CHECK_SCRIPT(s, "Symbol.for('k') === Symbol.for('k') && Symbol.keyFor(Symbol.for('k')) == 'k' && Symbol('k') !== Symbol('k')",
        "true");
    CHECK_SCRIPT(s, "'' + Symbol()", "throws TypeError: cannot convert a symbol to a string");
    CHECK_SCRIPT(s, "var p = { [Symbol.toPrimitive](hint) { return hint; } }; [p + '', `${p}`, +{ [Symbol.toPrimitive]()"
        " { return 7; } }].join()", "default,string,7");
    CHECK_SCRIPT(s, "var Even = { [Symbol.hasInstance](n) { return n % 2 == 0; } }; [2 instanceof Even, 3 instanceof Even].join()",
        "true,false");
    CHECK_SCRIPT(s, "Object.prototype.toString.call({ [Symbol.toStringTag]: 'Thing' })", "[object Thing]");
    CHECK_SCRIPT(s, "[1].concat({ length: 2, 0: 'a', 1: 'b', [Symbol.isConcatSpreadable]: true }).join()", "1,a,b");
    CHECK_SCRIPT(s, "class MyArray extends Array {} var m = new MyArray(1, 2, 3).map(x => x); m instanceof MyArray", "true");
    CHECK_SCRIPT(s, "'abc'.replace({ [Symbol.replace](str, r) { return str + r; } }, '!')", "abc!");
    CHECK_SCRIPT(s, "var gs = Object.getOwnPropertyDescriptor(Symbol.prototype, 'description').get;"
        " gs.call(Object(Symbol('x')))", "x");
    CHECK_SCRIPT(s, "var key = Symbol('m'); class S { [key]() {} } S.prototype[key].name", "[m]");
}

TEST_CASE("iteration") {
    Scripts s;
    CHECK_SCRIPT(s, "var log = []; function counter(n) { var i = 0; return { [Symbol.iterator]() { return this; },"
        " next() { return i < n ? { value: i++, done: false } : { value: 'end', done: true }; },"
        " return() { log.push('closed'); return {}; } }; } for (var x of counter(3)) log.push(x); log.join()", "0,1,2");
    CHECK_SCRIPT(s, "log = []; for (var y of counter(5)) { if (y == 1) break; log.push(y); } log.join()", "0,closed");
    CHECK_SCRIPT(s, "log = []; (function () { for (var z of counter(5)) return z; })(); log.join()", "closed");
    CHECK_SCRIPT(s, "log = []; try { for (var w of counter(5)) throw 'up'; } catch (e) { log.push(e); } log.join()",
        "closed,up");
    CHECK_SCRIPT(s, "log = []; outer: for (var a of [1, 2]) { for (var b of counter(3)) continue outer; } log.join()",
        "closed,closed");
    CHECK_SCRIPT(s, "var m2 = new Map([[1, 'a'], [2, 'b']]); var out2 = []; for (var e of m2) out2.push(e[0] + e[1]);"
        " for (var k of m2.keys()) out2.push(k); out2.join() + ',' + m2.size", "1a,2b,1,2,2");
    CHECK_SCRIPT(s, "var st = new Set([3, 1, 3, 2]); var vs = []; for (var v of st) vs.push(v); st.delete(1);"
        " vs.join() + ':' + st.size + ':' + st.has(1)", "3,1,2:2:false");
    CHECK_SCRIPT(s, "var added = []; var grow = new Set([1]); for (var g of grow) { added.push(g); if (g < 3) grow.add(g + 1); }"
        " added.join()", "1,2,3");
    CHECK_SCRIPT(s, "(function () { var t = []; for (var q of arguments) t.push(q); return t.join(); })(4, 5)", "4,5");
    CHECK_SCRIPT(s, "var cs = []; for (var c of 'a\\ud83d\\ude00b') cs.push(c.length); cs.join()", "1,2,1");
    CHECK_SCRIPT(s, "var it = [1, 2].entries(); var n1 = it.next(); [n1.value.join(), n1.done, String(it)].join('|')",
        "0,1|false|[object Array Iterator]");
    CHECK_SCRIPT(s, "for (var bad of 5) {}", "throws TypeError: the value is not iterable");
    CHECK_SCRIPT(s, "Array.from(new Set([1, 2, 2])).join() + ';' + Array.from({ length: 2, 0: 'a' }, x => x + '!').join()"
        " + ';' + Array.of(7, 8).join()", "1,2;a!,undefined!;7,8");
}

TEST_CASE("destructuring") {
    Scripts s;
    CHECK_SCRIPT(s, "var [a, , b = 5, ...rest] = [1, 2, undefined, 4, 5]; [a, b, rest.join('-')].join()", "1,5,4-5");
    CHECK_SCRIPT(s, "let { x, y: { z = 3 } = {}, ['k' + 1]: k, ...others } = { x: 1, k1: 'K', p: 1, q: 2 };"
        " [x, z, k, Object.keys(others).join('')].join()", "1,3,K,pq");
    CHECK_SCRIPT(s, "var p = 1, q = 2; [p, q] = [q, p]; p + ',' + q", "2,1");
    CHECK_SCRIPT(s, "var o = {}; ({ a: o.first, b: o['second'] = 'd' } = { a: 'A' }); o.first + o.second", "Ad");
    CHECK_SCRIPT(s, "function f([m, n] = [7, 8], { w } = { w: 9 }, ...[r1, r2]) { return [m, n, w, r1, r2].join(); }"
        " f(undefined, undefined, 'r', 's') + ';' + f([1, 2], { w: 3 }) + ';' + f.length", "7,8,9,r,s;1,2,3,,;0");
    CHECK_SCRIPT(s, "var arrow = ({ v }, [u]) => v + u; arrow({ v: 'v' }, 'u!')", "vu");
    CHECK_SCRIPT(s, "var pairs = []; for (var [key, val] of new Map([[1, 'a'], [2, 'b']])) pairs.push(key + val);"
        " for (const { length } of ['xy']) pairs.push(length); pairs.join()", "1a,2b,2");
    CHECK_SCRIPT(s, "try { throw { message: 'm', code: 4 }; } catch ({ message, code }) { message + code }", "m4");
    CHECK_SCRIPT(s, "var { length } = 'four'; length", "4");
    CHECK_SCRIPT(s, "var { nothing } = null", "throws TypeError: cannot destructure null");
    CHECK_SCRIPT(s, "var [ { inner } ] = [undefined]", "throws TypeError: cannot destructure undefined");
    CHECK_SCRIPT(s, "var { fn = function () {} } = {}; fn.name", "fn");
    CHECK_SCRIPT(s, "({ a = 1 })", "throws SyntaxError: a shorthand property's initializer is a pattern's, not a literal's"
        " (line 1)");
    CHECK_SCRIPT(s, "[...a, b] = [1, 2]", "throws SyntaxError: a rest element must be last (line 1)");
    CHECK_SCRIPT(s, "var [nope];", "throws SyntaxError: a destructuring declaration needs a value (line 1)");
    // The iterator closes when the pattern leaves it unfinished, or when a target throws, and not when it is done or
    // its own next throws.
    CHECK_SCRIPT(s, "var log = []; function it(n, failNext) { var i = 0; return { [Symbol.iterator]() { return this; },"
        " next() { if (failNext) throw 'next'; return i < n ? { value: i++, done: false } : { done: true }; },"
        " return() { log.push('closed'); return {}; } }; } var [c1] = it(3); var [d1, d2, d3, d4] = it(2); log.join()", "closed");
    CHECK_SCRIPT(s, "log = []; var bad = {}; try { [bad.missing.y] = it(3); } catch (e) { log.push(e.name); }"
        " try { var [g1] = it(3, true); } catch (e) { log.push(e); } log.join()", "closed,TypeError,next");
    CHECK_SCRIPT(s, "log = []; var target = { set t(v) { log.push('set ' + v); } }; var order = [];"
        " [ (order.push('ref'), target).t ] = { [Symbol.iterator]() { order.push('iter'); return [5][Symbol.iterator](); } };"
        " order.join() + ';' + log.join()", "iter,ref;set 5");
}

TEST_CASE("spread") {
    Scripts s;
    CHECK_SCRIPT(s, "[0, ...[1, 2], ...'ab', , ...new Set([3])].join()", "0,1,2,a,b,,3");
    CHECK_SCRIPT(s, "Math.max(...[1, 9, 3], 4) + ',' + [].concat(...[[1], [2]]).length", "9,2");
    CHECK_SCRIPT(s, "function three(a, b, c) { return a + b + c + arguments.length; } three(...'xy', 'z')", "xyz3");
    CHECK_SCRIPT(s, "new Date(...[2020, 0, 2]).getDate()", "2");
    CHECK_SCRIPT(s, "class P { constructor(...xs) { this.xs = xs; } } class Q extends P { constructor(...ys) { super(0, ...ys); } }"
        " new Q(1, 2).xs.join()", "0,1,2");
    CHECK_SCRIPT(s, "var merged = { a: 1, ...{ b: 2, a: 3 }, ...null, ...'hi', c: 4 }; JSON.stringify(merged)",
        "{\"0\":\"h\",\"1\":\"i\",\"a\":3,\"b\":2,\"c\":4}");
    CHECK_SCRIPT(s, "f(...5); function f() {}", "throws TypeError: the value is not iterable");
}

TEST_CASE("generators") {
    Scripts s;
    CHECK_SCRIPT(s, "function* count(n) { for (let i = 0; i < n; ++i) yield i; return 'end'; }"
        " var g = count(2); [JSON.stringify(g.next()), JSON.stringify(g.next()), JSON.stringify(g.next()),"
        " JSON.stringify(g.next())].join()", "{\"value\":0,\"done\":false},{\"value\":1,\"done\":false},"
        "{\"value\":\"end\",\"done\":true},{\"done\":true}");
    CHECK_SCRIPT(s, "[...count(3)].join() + ';' + Array.from(count(2)).length", "0,1,2;2");
    CHECK_SCRIPT(s, "function* echo() { var got = []; while (true) { var v = yield got.length; if (v === 'stop') return got;"
        " got.push(v); } } var e = echo(); e.next('ignored'); e.next('a'); e.next('b'); e.next('stop').value.join()", "a,b");
    // return runs the finally blocks that enclose the yield, and throw throws at the yield.
    CHECK_SCRIPT(s, "var log = []; function* guarded() { try { yield 1; yield 2; } finally { log.push('finally'); } }"
        " var r = guarded(); r.next(); var res = r.return(9); [res.value, res.done, log.join(), r.next().done].join()",
        "9,true,finally,true");
    CHECK_SCRIPT(s, "function* catcher() { try { yield 1; } catch (e) { yield 'caught ' + e; } }"
        " var c = catcher(); c.next(); c.throw('x').value", "caught x");
    CHECK_SCRIPT(s, "var fresh = count(5); fresh.return(1).done + ',' + fresh.next().done", "true,true");
    CHECK_SCRIPT(s, "var log2 = []; function* inner() { try { yield 'a'; yield 'b'; } finally { log2.push('inner closed'); } return 'r'; }"
        " function* outer() { var result = yield* inner(); yield result; } var o = outer();"
        " [o.next().value, o.next().value, o.next().value, log2.join()].join()", "a,b,r,inner closed");
    CHECK_SCRIPT(s, "function* delegate() { yield* [1, 2]; yield* 'xy'; } [...delegate()].join()", "1,2,x,y");
    CHECK_SCRIPT(s, "var closed = 0; function* loop() { try { yield 1; yield 2; } finally { closed++; } }"
        " for (var v of loop()) break; closed", "1");
    CHECK_SCRIPT(s, "var obj = { *gen() { yield this.x; }, x: 'self' }; class K { static *keys() { yield* Object.keys(this); } }"
        " K.a = 1; obj.gen().next().value + ',' + [...K.keys()].join()", "self,a");
    CHECK_SCRIPT(s, "function* running() { gen.next(); } var gen = running(); gen.next()",
        "throws TypeError: the generator is already running");
    CHECK_SCRIPT(s, "function* plain() {} [Object.prototype.toString.call(plain()), typeof plain.prototype,"
        " Object.getPrototypeOf(plain).constructor.name].join()", "[object Generator],object,GeneratorFunction");
    CHECK_SCRIPT(s, "var G = Object.getPrototypeOf(function* () {}).constructor; [...new G('a', 'yield a; yield a * 2')(3)].join()",
        "3,6");
    CHECK_SCRIPT(s, "new count(1)", "throws TypeError: count is not a constructor");
    CHECK_SCRIPT(s, "function* noYieldName() { var yield; }", "throws SyntaxError: expected a name to bind (line 1)");
}

TEST_CASE("private names") {
    Scripts s;
    CHECK_SCRIPT(s, "class Counter { #count = 0; static #made = 0; constructor() { Counter.#made++; }"
        " #step() { return 1; } get #value() { return this.#count; } set #value(v) { this.#count = v; }"
        " increment() { this.#value += this.#step(); return this.#value; } static made() { return Counter.#made; } }"
        " var c = new Counter(); c.increment(); [c.increment(), Counter.made(), Object.keys(c).length,"
        " Object.getOwnPropertySymbols(c).length, JSON.stringify(c)].join()", "2,1,0,0,{}");
    // A private element is found on the object itself, never through its prototype.
    CHECK_SCRIPT(s, "class P { #x = 1; static read(o) { return o.#x; } } P.read(Object.create(new P()))",
        "throws TypeError: the object has no such private element");
    CHECK_SCRIPT(s, "class M { #m() {} assign() { this.#m = 1; } } new M().assign()",
        "throws TypeError: a private method cannot be assigned");
    // A class can stamp its private elements on any extensible object that its parent's constructor returns.
    CHECK_SCRIPT(s, "class Base { constructor(o) { return o; } } class Stamp extends Base { #mark = 'm'; #brand() {}"
        " static has(o) { return #mark in o && #brand in o; } static mark(o) { return o.#mark; } }"
        " var plain = {}; new Stamp(plain); [Stamp.has(plain), Stamp.mark(plain), Stamp.has({})].join()",
        "true,m,false");
    CHECK_SCRIPT(s, "class Sealed extends Base { #mark; } new Sealed(Object.preventExtensions({}))",
        "throws TypeError: the object is not extensible");
    CHECK_SCRIPT(s, "class SealedMethod extends Base { #m() {} } new SealedMethod(Object.freeze({}))",
        "throws TypeError: the object is not extensible");
    CHECK_SCRIPT(s, "class Twice extends Base { #f; } var o = {}; new Twice(o); new Twice(o)",
        "throws TypeError: the object has the private field already");
    // Each evaluation of a class makes its own names, and nested classes see the outer's.
    CHECK_SCRIPT(s, "function make() { return class { #v = 1; static get(o) { return o.#v; } }; }"
        " var A = make(), B = make(); try { A.get(new B()); 'shared' } catch (e) { 'distinct' }", "distinct");
    CHECK_SCRIPT(s, "class Outer { #secret = 's'; static peek(o) { return new (class { read() { return o.#secret; } })().read(); } }"
        " Outer.peek(new Outer())", "s");
    CHECK_SCRIPT(s, "class N { #m() {} static name() { return new N().#m.name; } } N.name()", "#m");
    CHECK_SCRIPT(s, "class U { f() { return this.#missing; } }", "throws SyntaxError: a private name that no class declares (line 1)");
    CHECK_SCRIPT(s, "class D { #a; #a; }", "throws SyntaxError: a private name is declared twice (line 1)");
    CHECK_SCRIPT(s, "class X { #a; f() { delete this.#a; } }", "throws SyntaxError: cannot delete a private element (line 1)");
    // A static getter and setter of one name are one element of the constructor.
    CHECK_SCRIPT(s, "class Pair { static get #v() { return Pair.stored; } static set #v(x) { Pair.stored = x * 2; }"
        " static run() { Pair.#v = 4; return Pair.#v; } } Pair.run()", "8");
    // A direct eval in a class reaches the class's private names, and no others.
    CHECK_SCRIPT(s, "class Seen { #x = 9; read() { return eval('this.#x'); } } new Seen().read()", "9");
    CHECK_SCRIPT(s, "class Unseen { #x; read() { return eval('this.#y'); } } new Unseen().read()",
        "throws SyntaxError: a private name that no class declares (line 1)");
    // A static method cannot replace the class's prototype, whose key a computed name hides from the parser.
    CHECK_SCRIPT(s, "try { class C { static ['proto' + 'type']() {} } 'defined' } catch (e) { e.constructor.name }",
        "TypeError");
    // A direct eval in a field's initializer cannot name arguments, as the initializer cannot.
    CHECK_SCRIPT(s, "class F { x = eval('arguments'); } new F()",
        "throws SyntaxError: a class's field initializer cannot read arguments (line 1)");
    // Before a star, get and set are fields' names.
    CHECK_SCRIPT(s, "class G { get\n *a() {} } [new G().hasOwnProperty('get'), G.prototype.hasOwnProperty('a')].join()",
        "true,true");
}

TEST_CASE("promises") {
    Scripts s;
    // Reactions run as jobs after the script, in the order the promises settle.
    CHECK_SCRIPT(s, "globalThis.log = []; Promise.resolve(1).then(v => log.push('a' + v)).then(() => log.push('c'));"
        " Promise.resolve(2).then(v => log.push('b' + v)); log.push('sync'); log.join()", "sync");
    CHECK_SCRIPT(s, "log.join()", "sync,a1,b2,c");
    CHECK_SCRIPT(s, "log = []; new Promise((resolve, reject) => reject(new Error('x')))"
        ".catch(e => { log.push(e.message); return 'next'; }).finally(() => log.push('f')).then(v => log.push(v)); 0", "0");
    CHECK_SCRIPT(s, "log.join()", "x,f,next");
    // A thenable is followed in a job, an executor that throws rejects, and a promise cannot resolve with itself.
    CHECK_SCRIPT(s, "log = []; Promise.resolve({ then(r) { r(5); } }).then(v => log.push(v));"
        " new Promise(() => { throw 'thrown'; }).catch(e => log.push(e));"
        " const self = new Promise(r => Promise.resolve().then(() => r(self))); self.catch(e => log.push(e.name)); 0", "0");
    CHECK_SCRIPT(s, "log.sort().join()", "5,TypeError,thrown");
    CHECK_SCRIPT(s, "log = []; Promise.all([1, Promise.resolve(2), { then(r) { r(3); } }]).then(v => log.push(v.join()));"
        " Promise.allSettled([1, Promise.reject('no')]).then(v => log.push(v.map(o => o.status).join()));"
        " Promise.any([Promise.reject(1), Promise.reject(2)]).catch(e => log.push(e.name + e.errors.join()));"
        " Promise.race([new Promise(() => {}), Promise.resolve('fast')]).then(v => log.push(v)); 0", "0");
    CHECK_SCRIPT(s, "log.sort().join(';')", "1,2,3;AggregateError1,2;fast;fulfilled,rejected");
    CHECK_SCRIPT(s, "log = []; const { promise, resolve } = Promise.withResolvers(); promise.then(v => log.push(v));"
        " resolve('w'); Promise.try(() => { throw 't'; }).catch(e => log.push(e)); 0", "0");
    CHECK_SCRIPT(s, "log.join() + ',' + Object.prototype.toString.call(Promise.resolve())", "w,t,[object Promise]");
    CHECK_SCRIPT(s, "class Sub extends Promise {} const sub = Sub.resolve(1).then(x => x); [sub instanceof Sub,"
        " Promise.resolve(sub) === sub].join()", "true,false");
}

TEST_CASE("async functions") {
    Scripts s;
    // A call runs until its first await and returns a promise; each await resumes in a job.
    CHECK_SCRIPT(s, "globalThis.log = []; async function f(x) { log.push('start'); const y = await x; log.push('got ' + y);"
        " return y * 2; } const p = f(Promise.resolve(3)); p.then(v => log.push('done ' + v)); log.push('after');"
        " [p instanceof Promise, log.join()].join()", "true,start,after");
    CHECK_SCRIPT(s, "log.join()", "start,after,got 3,done 6");
    // What the body throws, before or after an await, rejects; try and finally see what an await throws.
    CHECK_SCRIPT(s, "log = []; async function g() { try { await Promise.reject(new Error('boom')); }"
        " catch (e) { log.push('caught ' + e.message); } finally { log.push('finally'); } throw 'late'; }"
        " g().catch(e => log.push('rejected ' + e)); async function early() { throw 'early'; }"
        " early().catch(e => log.push(e)); async function args(a = (() => { throw 'param'; })()) {}"
        " args().catch(e => log.push(e)); 0", "0");
    CHECK_SCRIPT(s, "log.join()", "caught boom,finally,early,param,rejected late");
    // The first await, as each after it, resolves its value once, and resumes with what it settles with.
    CHECK_SCRIPT(s, "log = []; const thenable = { then(f) { log.push('then'); f('t'); } };"
        " (async () => log.push(await thenable))(); 0", "0");
    CHECK_SCRIPT(s, "log.join()", "then,t");
    // Async arrows keep their this, and methods and loops await as they run.
    CHECK_SCRIPT(s, "log = []; const o = { n: 1, async m() { const step = async () => this.n++;"
        " for (let i = 0; i < 3; ++i) await step(); return this.n; } }; class K { static async k() { return 'k'; } }"
        " o.m().then(v => log.push(v)); K.k().then(v => log.push(v)); (async x => log.push(await x))(Promise.resolve('x'));"
        " 0", "0");
    CHECK_SCRIPT(s, "log.sort().join()", "4,k,x");
    CHECK_SCRIPT(s, "async function af() {} [typeof af.prototype, Object.getPrototypeOf(af).constructor.name,"
        " Object.prototype.toString.call(af)].join()", "undefined,AsyncFunction,[object AsyncFunction]");
    CHECK_SCRIPT(s, "async function nc() {} new nc()", "throws TypeError: nc is not a constructor");
    CHECK_SCRIPT(s, "async function bad() { var await; }", "throws SyntaxError: expected a name to bind (line 1)");
    // await is a name outside async code.
    CHECK_SCRIPT(s, "var await = 5; await + 1", "6");
}

TEST_CASE("async generators queue their requests, and for await iterates async and sync iterables") {
    const bool stresses[] = {false, true};
    for (bool stress : stresses) {
        Scripts s(stress);
        // Requests queue while the generator awaits, and each settles in order with what the generator yields.
        CHECK_SCRIPT(s, "globalThis.log = []; async function* g() { const x = yield await Promise.resolve(1);"
            " log.push('got ' + x); yield 2; return 3; } const it = g();"
            " Promise.all([it.next('a'), it.next('b'), it.next('c'), it.next('d')])"
            ".then(rs => log.push(rs.map(r => r.value + ':' + r.done).join(' '))); 0", "0");
        CHECK_SCRIPT(s, "log.join()", "got b,1:false 2:false 3:true undefined:true");
        // for await takes an async iterable, and a sync iterable's promises settle before the loop sees them. A break
        // closes the iterator, whose finally runs.
        CHECK_SCRIPT(s, "log = []; async function* h() { try { yield 'h1'; yield 'h2'; } finally { log.push('closed'); } }"
            " (async () => { for await (const v of h()) { log.push(v); break; }"
            " for await (const v of [Promise.resolve('s1'), 's2']) log.push(v); })(); 0", "0");
        CHECK_SCRIPT(s, "log.join()", "h1,closed,s1,s2");
        // yield* delegates to an async iterator, and return settles its value before the generator completes.
        CHECK_SCRIPT(s, "log = []; async function* inner() { yield 'i'; return 'r'; }"
            " async function* outer() { log.push(yield* inner()); return Promise.resolve('o'); }"
            " (async () => { for await (const v of outer()) log.push(v); const it = outer(); await it.next();"
            " log.push((await it.return(Promise.resolve('early'))).value); })(); 0", "0");
        CHECK_SCRIPT(s, "log.join()", "i,r,early");
        CHECK_SCRIPT(s, "async function* ag() {} [Object.prototype.toString.call(ag()),"
            " Object.getPrototypeOf(ag).constructor.name, typeof ag().next, ag()[Symbol.asyncIterator]() !== undefined]"
            ".join()", "[object AsyncGenerator],AsyncGeneratorFunction,function,true");
        CHECK_SCRIPT(s, "async function* bad(x = yield) {}",
            "throws SyntaxError: a generator's parameters cannot yield (line 1)");
    }
}

TEST_CASE("BigInt arithmetic is exact at any size, and a BigInt never mixes with a number") {
    const bool stresses[] = {false, true};
    for (bool stress : stresses) {
        Scripts s(stress);
        CHECK_SCRIPT(s, "[1n + 2n, typeof 1n, 2n ** 100n, (2n ** 100n) / 3n, (2n ** 100n) % 7n].join()",
            "3,bigint,1267650600228229401496703205376,422550200076076467165567735125,2");
        // Division truncates toward zero, a remainder takes the dividend's sign, and >> rounds toward -Infinity.
        CHECK_SCRIPT(s, "[-7n / 2n, -7n % 2n, -7n >> 1n, 1n << 70n, ~5n].join()", "-3,-1,-4,1180591620717411303424,-6");
        // Bitwise operators act on two's complement of unbounded width.
        CHECK_SCRIPT(s, "[-5n & 3n, -5n | 3n, -5n ^ 3n, -(2n ** 64n) & (2n ** 65n - 1n)].join()",
            "3,-5,-8,18446744073709551616");
        // A divisor of two limbs or more takes the long division.
        CHECK_SCRIPT(s, "[(10n ** 40n) / (10n ** 20n + 1n), (10n ** 40n) % (10n ** 20n + 1n), "
            "(2n ** 200n - 1n) / (2n ** 100n - 1n)].join()", "99999999999999999999,1,1267650600228229401496703205377");
        CHECK_SCRIPT(s, "[0xffffffffffffffffn, BigInt.asIntN(64, 0xffffffffffffffffn), BigInt.asUintN(64, -1n), "
            "BigInt.asIntN(8, 255n)].join()", "18446744073709551615,-1,18446744073709551615,-1");
        CHECK_SCRIPT(s, "[BigInt(Number.MAX_SAFE_INTEGER) + 2n, BigInt('0x1f'), BigInt(' -42 '), Number(2n ** 64n), "
            "(255n).toString(16), (-(2n ** 80n)).toString(36)].join()",
            "9007199254740993,31,-42,18446744073709552000,ff,-5gv2rma270x9hhj4");
        // Comparisons and loose equality are exact across BigInts, numbers and strings.
        CHECK_SCRIPT(s, "[1n < 2, 2n > 1.5, 1n == 1, 1n == '1', 1n === 1, 2n ** 64n === 2n ** 64n, "
            "2n ** 53n + 1n > 2 ** 53, 1n < NaN, 1n == 'x'].join()", "true,true,true,true,false,true,true,false,false");
        CHECK_SCRIPT(s, "new Map([[2n ** 64n, 'found']]).get(2n ** 64n) + ' ' + new Set([2n ** 70n, 2n ** 70n]).size",
            "found 1");
        CHECK_SCRIPT(s, "['a' + 1n, 0n ? 1 : 2, ({1n: 'k'})[1], ({0x10n: 'h'})[16], `${-3n}`].join()", "a1,2,k,h,-3");
        CHECK_SCRIPT(s, "{ let x = 5n; x++; x *= 3n; x }", "18");
        // A hexadecimal number literal past 2^53 rounds as a whole.
        CHECK_SCRIPT(s, "0x20000000000001 === 9007199254740992 && 0x20000000000003 === 9007199254740996", "true");
        CHECK_SCRIPT(s, "1n + 1", "throws TypeError: cannot mix BigInt and other types, use explicit conversions");
        CHECK_SCRIPT(s, "+1n", "throws TypeError: cannot convert a BigInt to a number, use Number() instead");
        CHECK_SCRIPT(s, "1n / 0n", "throws RangeError: division by zero");
        CHECK_SCRIPT(s, "1n >>> 0n", "throws TypeError: BigInts have no unsigned right shift, use >> instead");
        CHECK_SCRIPT(s, "BigInt(1.5)", "throws RangeError: the number is not an integer, which a BigInt must be");
        CHECK_SCRIPT(s, "new BigInt(1)", "throws TypeError: BigInt is not a constructor");
        CHECK_SCRIPT(s, "JSON.stringify({a: 1n})", "throws TypeError: JSON.stringify cannot write a BigInt");
    }
}

TEST_CASE("BigInt typed arrays hold 64-bit integers, and their content type never mixes with a number's") {
    Scripts s(true);
    CHECK_SCRIPT(s, "[...BigInt64Array.of(-1n, 2n ** 63n), ...BigUint64Array.of(-1n)].join()",
        "-1,-9223372036854775808,18446744073709551615");
    CHECK_SCRIPT(s, "new BigInt64Array(new BigUint64Array([2n ** 64n - 1n]))[0]", "-1");
    CHECK_SCRIPT(s, "BigInt64Array.of(3n, -5n, 2n ** 62n, 0n).sort().join()", "-5,0,3,4611686018427387904");
    CHECK_SCRIPT(s, "{ const v = new DataView(new ArrayBuffer(8)); v.setBigInt64(0, -2n); "
        "[v.getBigUint64(0), v.getUint8(7)].join() }", "18446744073709551614,254");
    CHECK_SCRIPT(s, "new BigInt64Array([1])", "throws TypeError: cannot convert a number to a BigInt, use BigInt() instead");
    CHECK_SCRIPT(s, "new Int8Array(new BigInt64Array(1))", "throws TypeError: cannot mix BigInt and other typed arrays");
}

// Under stress, the heap collects at every safepoint, so the state that fromAsync keeps between its awaits must be
// reachable from the reactions that resume it.
TEST_CASE("Array.fromAsync awaits each value of an async iterable, an iterable or an array-like object") {
    Scripts s(true);
    CHECK_SCRIPT(s, "globalThis.log = []; async function* gen() { yield 1; yield Promise.resolve(2); }"
        " Array.fromAsync(gen(), v => v * 10).then(a => log.push(a.join()));"
        " Array.fromAsync([Promise.resolve('a'), 'b']).then(a => log.push(a.join()));"
        " Array.fromAsync({ length: 2, 0: 'x', 1: Promise.resolve('y') }).then(a => log.push(a.join())); 0", "0");
    CHECK_SCRIPT(s, "log.sort().join(';')", "10,20;a,b;x,y");
    // A mapping function that throws closes the iterator, and the promise rejects with what it threw.
    CHECK_SCRIPT(s, "log = []; const it = { [Symbol.asyncIterator]() { return this; }, next() {"
        " return Promise.resolve({ value: 1, done: false }); }, return() { log.push('closed'); return {}; } };"
        " Array.fromAsync(it, () => { throw new Error('mapped'); }).catch(e => log.push(e.message)); 0", "0");
    CHECK_SCRIPT(s, "log.join()", "closed,mapped");
    CHECK_SCRIPT(s, "log = []; Array.fromAsync([], 5).catch(e => log.push(e.name)); 0", "0");
    CHECK_SCRIPT(s, "log.join()", "TypeError");
}

TEST_CASE("Map") {
    Scripts s;
    CHECK_SCRIPT(s, "var m = new Map(); m.set('a', 1).set(2, 'two'); m.get('a') + m.get(2) + m.size", "1two2");
    CHECK_SCRIPT(s, "m.has('a') + ',' + m.delete('a') + ',' + m.has('a') + ',' + m.size", "true,true,false,1");
    CHECK_SCRIPT(s, "var k = {}; m.set(k, 'obj'); m.get(k) + m.get({})", "objundefined");
    CHECK_SCRIPT(s, "var seen = []; m.forEach((v, key) => seen.push(key)); seen.length", "2");
}

TEST_CASE("a Map and a Set find their keys by SameValueZero among many, through deletes and clears") {
    const bool stresses[] = {false, true};
    for (bool stress : stresses) {
        Scripts s(stress);
        // Every key of many is found, and keys that the deletes left out are not.
        CHECK_SCRIPT(s, "{ const m = new Map(); for (let i = 0; i < 500; ++i) m.set('k' + i, i);"
            " for (let i = 0; i < 500; i += 3) m.delete('k' + i); let found = 0, missing = 0;"
            " for (let i = 0; i < 500; ++i) m.has('k' + i) ? ++found : ++missing;"
            " [m.size, found, missing, m.get('k499'), m.get('k498')].join() }", "333,333,167,499,");
        // -0 is +0, NaN is NaN, and objects and symbols are themselves.
        CHECK_SCRIPT(s, "{ const o = {}, p = {}, y = Symbol(); const s = new Set([-0, NaN, o, y]);"
            " [s.has(0), s.has(NaN), s.has(o), s.has(p), s.has(y), s.has(Symbol()), Object.is([...s][0], 0)].join() }",
            "true,true,true,false,true,false,true");
        // A key built by appends is the key made at once.
        CHECK_SCRIPT(s, "{ let t = ''; for (let i = 0; i < 50; ++i) t += 'xyz'; const m = new Map([['xyz'.repeat(50), 1]]);"
            " m.get(t) }", "1");
        // Entries added after a clear are found, and an iterator that is running goes on to them in order.
        CHECK_SCRIPT(s, "{ const m = new Map([[1, 'a'], [2, 'b']]); const it = m.keys(); it.next(); m.clear();"
            " m.set(2, 'c'); m.set(3, 'd'); m.delete(2); [m.get(3), m.has(2), [...it].join()].join(';') }", "d;false;3");
    }
    // Enough keys that some share a hash: an entry leaves its hash's chain wherever it is in it, and the others stay.
    Scripts s;
    CHECK_SCRIPT(s, "{ const n = 3000; const s = new Set(); for (let i = 0; i < n; ++i) s.add(i * 1.37);"
        " for (let i = 1; i < n; i += 2) s.delete(i * 1.37); let ok = true;"
        " for (let i = 0; i < n; ++i) ok = ok && s.has(i * 1.37) === (i % 2 === 0); [ok, s.size].join() }",
        "true,1500");
}

TEST_CASE("a native function that script calls") {
    Scripts s;
    uint32_t scope = prJsScopeBegin(s.heap);
    PrJsObject* function = prJsObjectCreateFunction(s.realm, "add", 2, add, nullptr);
    CHECK(prJsValueSetProperty(s.realm, prJsObjectValue(prJsRealmGlobal(s.realm)), "add", prJsObjectValue(function), true));
    prJsScopeEnd(s.heap, scope);
    CHECK_SCRIPT(s, "add(1, 2, 3)", "6");
    CHECK_SCRIPT(s, "add('x')", "throws TypeError: add takes numbers");
    CHECK_SCRIPT(s, "[1, 2].map(x => add(x, 10)).join()", "11,12");
}

TEST_CASE("a lottie expression, as the player compiles it") {
    Scripts s;
    CHECK_SCRIPT(s, "var expression = new Function('$scope', 'with ($scope) {\\n' + 'var $bm_rt = time * 2 + value;'"
        " + '\\n}\\n' + 'return typeof $bm_rt === \"undefined\" ? undefined : $bm_rt;');"
        " expression({ time: 1.5, value: 10 })", "13");
}

TEST_CASE("garbage that script makes is collected as it runs") {
    Scripts s;
    CHECK_SCRIPT(s, "var keep = []; for (var i = 0; i < 300000; i++) { var o = { i: i, s: 'x' + i };"
        " if (i % 1000 == 0) keep.push(o); } keep.length + ',' + keep[299].s", "300,x299000");
    CHECK(prJsHeapStats(s.heap).collections > 0);
}

TEST_CASE("scripts that churn the heap survive a collection at every safepoint") {
    Scripts s(true);
    CHECK_SCRIPT(s, "var parts = []; for (var i = 0; i < 50; i++) parts.push({ n: i, s: 'p' + i });"
        " parts.map(p => p.s + p.n).filter((x, i) => i % 7 == 0).join()", "p00,p77,p1414,p2121,p2828,p3535,p4242,p4949");
    CHECK_SCRIPT(s, "function make(n) { return n == 0 ? [] : make(n - 1).concat([{ v: 'x' + n }]); }"
        " make(30).map(o => o.v).join('').length", "81");
    CHECK_SCRIPT(s, "var g = { get v() { return { w: 'got' + 1 }; } }; var acc = ''; for (var k = 0; k < 20; k++)"
        " acc += g.v.w; acc.length", "80");
    CHECK_SCRIPT(s, "[5, 3, 9, 1].sort((a, b) => { var t = [a, b]; return t[0] - t[1]; }).join()", "1,3,5,9");
    CHECK_SCRIPT(s, "var m = new Map(); for (var j = 0; j < 30; j++) m.set('k' + j, { j: j }); m.get('k29').j", "29");
    CHECK_SCRIPT(s, "({ valueOf() { return { toString() { return 'nested'; } }; }, toString() { return 's' + 1; } })"
        " + ''", "s1");
    CHECK_SCRIPT(s, "var b = function (a, c) { return [a, c, this.t].join(); }.bind({ t: 'T' + 1 }, 'A' + 1);"
        " var out = ''; for (var q = 0; q < 10; q++) out = b('C' + q); out", "A1,C9,T1");
    CHECK_SCRIPT(s, "try { (function f(n) { if (n == 0) throw new Error('e' + n); f(n - 1); })(20); } catch (e) {"
        " e.message }", "e0");
    CHECK_SCRIPT(s, "var str = ''; for (var c of 'abcdefghij') str = c + str; str", "jihgfedcba");
    CHECK_SCRIPT(s, "var keys = []; var o = { a: 1, b: 2, c: 3 }; for (var p in o) { keys.push(p + '!'); } keys.join()",
        "a!,b!,c!");
    // A block's environment, whose binding a closure that is gone captured, is held by the call that runs the block
    // across a loop's safepoints, where nothing else reaches it.
    CHECK_SCRIPT(s, "var out; { let a = 'kept' + 1; (() => a); var r = ''; for (var i = 0; i < 5; i++)"
        " r = [i, { i }].join(); out = r + a; } out", "4,[object Object]kept1");
    // An async function's state, which only its call holds until it first awaits, lives across the safepoints before
    // that await, where the Maps would take its cell.
    CHECK_SCRIPT(s, "var log = []; async function f() { var maps = []; for (var i = 0; i < 20; i++) maps.push(new Map());"
        " await 0; log.push('resumed ' + maps.length); } f().then(() => log.push('done')); 0", "0");
    CHECK_SCRIPT(s, "log.join()", "resumed 20,done");
    CHECK(prJsHeapStats(s.heap).collections > 100);
}

TEST_CASE("an interrupt stops script past its catch and finally blocks") {
    Scripts s;
    uint32_t remaining = 3;
    prJsHeapSetInterrupt(s.heap, interruptAfter, &remaining);
    CHECK_SCRIPT(s, "var caught = false; try { while (true) {} } catch (e) { caught = true; } finally { caught = true; }",
        "throws Error: the script was interrupted");
    prJsHeapSetInterrupt(s.heap, nullptr, nullptr);
    CHECK_SCRIPT(s, "caught", "false");
}

TEST_CASE("a host's Map and Set iterate what the host changes as they iterate what script changes") {
    Scripts s(true);
    uint32_t scope = prJsScopeBegin(s.heap);
    PrJsObject* global = prJsRealmGlobal(s.realm);
    PrJsObject* set = prJsObjectCreateSet(s.realm);
    PrJsObject* map = prJsObjectCreateMap(s.realm);
    prJsObjectDefine(s.heap, global, "set", prJsObjectValue(set), PrJsAttribute_All);
    prJsObjectDefine(s.heap, global, "map", prJsObjectValue(map), PrJsAttribute_All);
    const PrJsValue first[] = {prJsNumber(1), prJsNumber(2), prJsNumber(3)};
    prJsCollectionAssign(set, first, nullptr, 3);
    prJsScopeEnd(s.heap, scope);
    CHECK_SCRIPT(s, "var it = set.values(); it.next().value + ',' + (set instanceof Set) + ',' + set.size", "1,true,3");

    // An entry that the host keeps keeps its place, one that it drops is not visited, and one that it adds is.
    const PrJsValue second[] = {prJsNumber(-0.0), prJsNumber(3), prJsNumber(1)};
    prJsCollectionAssign(set, second, nullptr, 3);
    CHECK_SCRIPT(s, "[...it].join() + ';' + [...set].join() + ';' + Object.is([...set][2], 0)", "3,0;1,3,0;true");

    scope = prJsScopeBegin(s.heap);
    const PrJsValue keys[] = {prJsString(s.heap, "a"), prJsString(s.heap, "b")};
    const PrJsValue values[] = {prJsNumber(1), prJsNumber(2)};
    prJsCollectionAssign(map, keys, values, 2);
    prJsCollectionSet(map, prJsString(s.heap, "a"), prJsNumber(5));
    PrJsValue got = prJsUndefined();
    CHECK(prJsCollectionHas(map, prJsString(s.heap, "a"), &got));
    CHECK(prJsValueNumber(got) == 5);
    CHECK(prJsCollectionDelete(map, prJsString(s.heap, "b")));
    CHECK(!prJsCollectionDelete(map, prJsString(s.heap, "b")));
    CHECK(prJsCollectionSize(map) == 1);
    PrJsValue log = prJsUndefined();
    REQUIRE(prJsEvaluate(s.realm, "var seen = []; (value, key, owner) => seen.push(key + '=' + value + ':' + (owner === "
        "globalThis))", "test", 1, &log));
    CHECK(prJsCollectionForEach(s.realm, map, log, prJsUndefined(), prJsObjectValue(global)));
    CHECK(!prJsCollectionForEach(s.realm, map, prJsNumber(1), prJsUndefined(), prJsUndefined()));
    prJsExceptionTake(s.heap);
    prJsCollectionClear(set);
    prJsScopeEnd(s.heap, scope);
    CHECK_SCRIPT(s, "seen.join() + ';' + [...map.entries()].join() + ';' + set.size", "a=5:true;a,5;0");
}

TEST_CASE("a value serializes to bytes that another realm reads back as a copy, cycles and sharing included") {
    Scripts s(true);
    PrJsRealm* other = prJsRealmCreate(s.heap, nullptr);
    CHECK_SCRIPT(s, "var buffer = new ArrayBuffer(8); var value = { a: [1, , 'x'], m: new Map([[1, { k: 2 }]]),"
        " s: new Set(['y']), d: new Date(5), r: /a+/gi, u8: new Uint8Array(buffer, 2, 3), view: new DataView(buffer),"
        " e: new RangeError('bad'), n: new Number(3), str: new String('q'), big: -(2n ** 70n), bigObject: Object(5n) };"
        " value.self = value; value.u8[0] = 7; value.a.extra = 'e'; 'made'", "made");
    uint32_t scope = prJsScopeBegin(s.heap);
    PrJsValue value = prJsUndefined();
    PrJsObject* global = prJsRealmGlobal(s.realm);
    REQUIRE(prJsValueProperty(s.realm, prJsObjectValue(global), "value", &value));
    PrRawString bytes = prRawStringNull();
    REQUIRE(prJsSerialize(s.realm, value, nullptr, 0, &bytes) == PrJsSerializeStatus_Ok);
    PrJsValue copy = prJsUndefined();
    REQUIRE(prJsDeserialize(other, prRawStringView(&bytes), nullptr, 0, &copy));
    prRawStringReset(&bytes);
    prJsObjectDefine(s.heap, prJsRealmGlobal(other), "copy", copy, PrJsAttribute_All);
    prJsScopeEnd(s.heap, scope);

    scope = prJsScopeBegin(s.heap);
    PrJsValue out = prJsUndefined();
    REQUIRE(prJsEvaluate(other, "[copy.self === copy, copy.a.length, 1 in copy.a, copy.a[2], copy.a.extra,"
        " copy.m.get(1).k, copy.s.has('y'), copy.d.getTime(), copy.r.source + copy.r.flags, copy.u8[0],"
        " copy.u8.buffer === copy.view.buffer, copy.view.getUint8(2), copy.e instanceof RangeError, copy.e.message,"
        " copy.n + 1, copy.str.length, Object.getPrototypeOf(copy) === Object.prototype, copy.big === -(2n ** 70n),"
        " typeof copy.bigObject, copy.bigObject.valueOf()].join()", "test", 1, &out));
    PrStringView text = {};
    REQUIRE(prJsValueToString(other, out, &text));
    CHECK(String(text) == "true,3,false,x,e,2,true,5,a+gi,7,true,7,true,bad,4,1,true,true,object,5");
    prJsScopeEnd(s.heap, scope);

    // A function is not serializable, a getter's exception propagates, and a transfer detaches the buffer.
    scope = prJsScopeBegin(s.heap);
    PrJsValue function = prJsUndefined();
    PrJsValue thrower = prJsUndefined();
    PrJsValue buffer = prJsUndefined();
    REQUIRE(prJsEvaluate(s.realm, "({ f() {} }).f", "test", 1, &function));
    REQUIRE(prJsEvaluate(s.realm, "({ get x() { throw 1; } })", "test", 1, &thrower));
    REQUIRE(prJsValueProperty(s.realm, prJsObjectValue(global), "buffer", &buffer));
    CHECK(prJsSerialize(s.realm, function, nullptr, 0, &bytes) == PrJsSerializeStatus_NotSerializable);
    CHECK(prJsSerialize(s.realm, thrower, nullptr, 0, &bytes) == PrJsSerializeStatus_Threw);
    prJsExceptionTake(s.heap);
    REQUIRE(prJsSerialize(s.realm, buffer, &buffer, 1, &bytes) == PrJsSerializeStatus_Ok);
    REQUIRE(prJsDeserialize(other, prRawStringView(&bytes), nullptr, 0, &copy));
    prRawStringReset(&bytes);
    CHECK(prJsSerialize(s.realm, buffer, &buffer, 1, &bytes) == PrJsSerializeStatus_NotSerializable);
    prJsScopeEnd(s.heap, scope);
    CHECK_SCRIPT(s, "buffer.byteLength", "0");
}

TEST_CASE("an observable array is an array whose indices pass through its owner's hooks") {
    Scripts s(true);
    CHECK_SCRIPT(s, "var owner = { removed: [], steps: [] }; Proxy = null; Reflect = null; 'ready'", "ready");
    uint32_t scope = prJsScopeBegin(s.heap);
    PrJsValue owner = prJsUndefined();
    PrJsObject* global = prJsRealmGlobal(s.realm);
    REQUIRE(prJsValueProperty(s.realm, prJsObjectValue(global), "owner", &owner));
    PrJsObject* array = prJsObjectCreateObservableArray(s.realm, owner, &kPositiveHooks);
    prJsObjectDefine(s.heap, global, "array", prJsObjectValue(array), PrJsAttribute_All);
    prJsScopeEnd(s.heap, scope);

    CHECK_SCRIPT(s, "Array.isArray(array) + ',' + array.length + ',' + Object.prototype.toString.call(array)",
        "true,0,[object Array]");
    CHECK_SCRIPT(s, "array.push(1, '2'); array[2] = 3; array.length + ',' + array[1] + ',' + array.join()", "3,2,1,2,3");
    CHECK_SCRIPT(s, "try { array[1] = -1; } catch (e) { e.name + ',' + array[1] }", "RangeError,2");
    CHECK_SCRIPT(s, "array[5] = 6; array.length + ',' + (5 in array) + ',' + Object.keys(array).join()",
        "3,false,0,1,2");
    CHECK_SCRIPT(s, "var d = Object.getOwnPropertyDescriptor(array, 0); [d.configurable, d.writable, d.value].join()",
        "true,true,1");
    CHECK_SCRIPT(s, "var l = Object.getOwnPropertyDescriptor(array, 'length'); [l.configurable, l.enumerable, l.value]"
        ".join()", "false,false,3");
    CHECK_SCRIPT(s, "JSON.stringify(owner.removed)", "[]");
    CHECK_SCRIPT(s, "Object.isExtensible(array) + ',' + Reflect", "true,null");
    CHECK_SCRIPT(s, "try { Object.preventExtensions(array); } catch (e) { e.name }", "TypeError");
    CHECK_SCRIPT(s, "try { Object.defineProperty(array, 0, { get() {} }); } catch (e) { e.name }", "TypeError");
    CHECK_SCRIPT(s, "Object.defineProperty(array, 0, { value: 9 }); array[0]", "9");
    CHECK_SCRIPT(s, "array.extra = 'kept'; array.extra + ',' + Object.keys(array).join()", "kept,0,1,2,extra");

    // Only the last value deletes, and a shorter length deletes from the end.
    CHECK_SCRIPT(s, "owner.removed.length = 0; array[0] = 4; (delete array[0]) + ',' + array.pop() + ',' +"
        " (array.length = 1) + ',' + array[0] + ',' + JSON.stringify(owner.removed)", "false,3,1,4,[[9,0],[3,2],[2,1]]");
    CHECK_SCRIPT(s, "try { array.length = 1.5; } catch (e) { e.name }", "RangeError");
    CHECK_SCRIPT(s, "'use strict'; try { array.length = 4; } catch (e) { e.name }", "TypeError");

    // A set at an index that holds a value runs the delete steps for that value first. A value that does not convert
    // runs neither.
    CHECK_SCRIPT(s, "owner.steps.length = 0; array[0] = 5; try { array[0] = 0; } catch (e) {} JSON.stringify(owner.steps)",
        "[[-4,0],[5,0]]");

    scope = prJsScopeBegin(s.heap);
    PrJsValue values = prJsUndefined();
    REQUIRE(prJsEvaluate(s.realm, "[7, 8]", "values", 1, &values));
    CHECK(prJsObservableArraySet(s.realm, array, values));
    CHECK(prJsObservableArrayLength(array) == 2);
    CHECK(prJsValueNumber(prJsObservableArrayItem(array, 1)) == 8);
    CHECK(prJsValueIsObservableArray(prJsObjectValue(array)));
    CHECK_FALSE(prJsValueIsObservableArray(values));
    prJsScopeEnd(s.heap, scope);
    CHECK_SCRIPT(s, "array.join() + ' ' + JSON.stringify(owner.removed[owner.removed.length - 1])", "7,8 [5,0]");
}

TEST_CASE("an opaque object has no properties, refuses every change, and keeps its host's cell") {
    Scripts s(true);
    static constexpr char kKind = 0;
    static constexpr char kOtherKind = 0;
    uint32_t scope = prJsScopeBegin(s.heap);
    TestCell* cell = createTestCell(s.heap);
    PrJsObject* opaque = prJsObjectCreateOpaque(s.realm, &kKind, cell);
    prJsObjectDefine(s.heap, prJsRealmGlobal(s.realm), "opaque", prJsObjectValue(opaque), PrJsAttribute_All);
    CHECK(prJsOpaqueCell(prJsObjectValue(opaque), &kKind) == cell);
    CHECK(prJsOpaqueCell(prJsObjectValue(opaque), &kOtherKind) == nullptr);
    CHECK(prJsOpaqueCell(prJsObjectValue(prJsRealmGlobal(s.realm)), &kKind) == nullptr);
    prJsScopeEnd(s.heap, scope);
    prJsHeapCollect(s.heap);
    CHECK(prJsOpaqueCell(prJsObjectValue(opaque), &kKind) == cell);

    CHECK_SCRIPT(s, "[typeof opaque, Object.getPrototypeOf(opaque), Object.isExtensible(opaque), opaque.x, 'x' in opaque,"
        " Reflect.ownKeys(opaque).length, Array.isArray(opaque), Object.prototype.toString.call(opaque)].join()",
        "object,,false,,false,0,false,[object Object]");
    CHECK_SCRIPT(s, "try { opaque.x = 1; 'set' } catch (e) { e.name }", "TypeError");
    CHECK_SCRIPT(s, "try { opaque[0] = 1; 'set' } catch (e) { e.name }", "TypeError");
    CHECK_SCRIPT(s, "try { delete opaque.x; 'deleted' } catch (e) { e.name }", "TypeError");
    CHECK_SCRIPT(s, "try { Object.defineProperty(opaque, 'x', {}); 'defined' } catch (e) { e.name }", "TypeError");
    CHECK_SCRIPT(s, "try { Object.setPrototypeOf(opaque, {}); 'set' } catch (e) { e.name }", "TypeError");
    CHECK_SCRIPT(s, "try { Object.preventExtensions(opaque); 'prevented' } catch (e) { e.name }", "TypeError");
    CHECK_SCRIPT(s, "try { opaque.toString(); 'called' } catch (e) { e.name }", "TypeError");
    CHECK_SCRIPT(s, "var m = new WeakMap(); m.set(opaque, 1); m.get(opaque) + ',' + (opaque === opaque)", "1,true");
}

TEST_CASE("a cell lives while what the heap traces reaches it, and keeps what it reaches") {
    Scripts s;
    JsHeap* heap = reinterpret_cast<JsHeap*>(s.heap);
    static constexpr char kKey = 0;
    TestData data = {};
    prJsHeapSetData(s.heap, &kKey, &data, destroyTestData, traceTestData);

    // A chain of two cells that only the data reaches, and a cell that nothing reaches. What setting up left to die
    // goes first.
    prJsHeapCollect(s.heap);
    uint32_t before = prJsHeapStats(s.heap).cells;
    TestCell* first = createTestCell(s.heap);
    TestCell* second = createTestCell(s.heap);
    createTestCell(s.heap);
    CHECK((uintptr_t(first) & 15) == 0);
    data.cell = first;
    first->next = second;
    prJsHeapCollect(s.heap);
    CHECK(prJsHeapStats(s.heap).cells == before + 2);

    // An object stored into an old cell lives by the cell, which the write barrier tells a minor collection. In a build
    // with assertions, a missing barrier fails the minor collection's check.
    uint32_t scope = prJsScopeBegin(s.heap);
    PrJsObject* object = prJsObjectCreate(s.heap);
    prJsObjectDefine(s.heap, object, "n", prJsNumber(5), PrJsAttribute_All);
    second->value = prJsObjectValue(object);
    prJsCellWritten(second);
    prJsScopeEnd(s.heap, scope);
    for (int i = 0; i < 3; ++i)
        jsCollect(heap);
    CHECK(prJsValueNumber(prJsObjectOwnProperty(s.heap, prJsValueObject(second->value), "n")) == 5);

    // A scope keeps a cell that nothing else reaches until it ends.
    scope = prJsScopeBegin(s.heap);
    prJsScopeKeepCell(s.heap, createTestCell(s.heap));
    prJsHeapCollect(s.heap);
    uint32_t live = prJsHeapStats(s.heap).cells;
    prJsScopeEnd(s.heap, scope);
    prJsHeapCollect(s.heap);
    CHECK(prJsHeapStats(s.heap).cells == live - 1);

    // Without the data's edge, the cells and the object go, with the object's layout, which nothing else has.
    data.cell = nullptr;
    prJsHeapCollect(s.heap);
    CHECK(prJsHeapStats(s.heap).cells == live - 5);
}
