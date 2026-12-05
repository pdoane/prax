// Measures WebAssembly as pages run it: modules that this script encodes, compiled and run through the WebAssembly
// namespace, the same way on every engine.
//
// Nothing here is engine specific. tools/bench/measure.js describes the loader, which runs this file the same way in
// pr_shell and in a browser.
//
// Each case is one module whose exported function runs a kernel over `n` steps, and checks its answer once before it
// is measured, so that an engine that runs it wrongly fails instead of reporting a time. The cases:
//
//   integer loop     sums i * i & 255: i32 arithmetic, locals and a loop's branch
//   float loop       a running f64 sum of products, as a filter's inner loop runs
//   memory loop      stores bytes and loads them back at a stride, through one page of memory
//   recursive calls  fib(n), whose cost is the calls and returns
//   indirect calls   call_indirect over a table of four functions, as a virtual call is
//   gc structs       builds a linked list of structs and walks it
//   gc arrays        fills an i32 array and sums it
//   exceptions       throws a tagged exception and catches it, each step
//   simd             a dot product of f32x4 vectors over a page of memory
//   calls into wasm  script calls an exported function, each step
//   calls into js    a module calls an imported script function, each step

// ---------------------------------------------------------------------------------------------------------------------
// Encoding

function uleb(n) {
    const out = [];
    do {
        let byte = n & 0x7f;
        n = Math.floor(n / 128);
        if (n !== 0)
            byte |= 0x80;
        out.push(byte);
    } while (n !== 0);
    return out;
}

function sleb(n) {
    const out = [];
    for (;;) {
        const byte = n & 0x7f;
        n >>= 7;
        if ((n === 0 && (byte & 0x40) === 0) || (n === -1 && (byte & 0x40) !== 0)) {
            out.push(byte);
            return out;
        }
        out.push(byte | 0x80);
    }
}

function f64(value) {
    return [...new Uint8Array(new Float64Array([value]).buffer)];
}

function vec(items) {
    return [...uleb(items.length), ...items.flat()];
}

function name(text) {
    return [...uleb(text.length), ...[...text].map(c => c.charCodeAt(0))];
}

function section(id, body) {
    return body.length === 0 ? [] : [id, ...uleb(body.length), ...body];
}

// The value types and the type forms that the modules use.
const I32 = 0x7f;
const F32 = 0x7d;
const F64 = 0x7c;
const V128 = 0x7b;
const FUNCREF = 0x70;
function func(params, results) {
    return [0x60, ...vec(params.map(t => [t].flat())), ...vec(results.map(t => [t].flat()))];
}

// A module of `parts`: its types, imports of functions ({module, name, type}), functions ({type, locals, body}), a
// table of `table` functions, one page of memory if `memory`, tags by type, and exports of functions by name, of the
// memory as `memory`. A function's locals are [count, type] pairs, and its body leaves out its `end`.
function encode(parts) {
    const imports = (parts.imports || []).map(i => [...name(i.module), ...name(i.name), 0, ...uleb(i.type)]);
    const base = imports.length;
    const functions = parts.functions.map(f => uleb(f.type));
    const table = parts.table ? [[FUNCREF, 0, ...uleb(parts.table.length)]] : [];
    const memory = parts.memory ? [[0, 1]] : [];
    const tags = (parts.tags || []).map(type => [0, ...uleb(type)]);
    const exports = Object.entries(parts.exports || {}).map(([exported, index]) =>
        [...name(exported), 0, ...uleb(base + index)]);
    if (parts.memory)
        exports.push([...name("memory"), 2, 0]);
    const elements = parts.table ? [[0, 0x41, 0, 0x0b, ...vec(parts.table.map(i => uleb(base + i)))]] : [];
    const codes = parts.functions.map(f => {
        const entry = [...vec((f.locals || []).map(([count, type]) => [...uleb(count), ...[type].flat()])), ...f.body,
            0x0b];
        return [...uleb(entry.length), ...entry];
    });
    return new Uint8Array([0x00, 0x61, 0x73, 0x6d, 1, 0, 0, 0,
        ...section(1, vec(parts.types)), ...section(2, vec(imports)), ...section(3, vec(functions)),
        ...section(4, vec(table)), ...section(5, vec(memory)), ...section(13, vec(tags)),
        ...section(7, vec(exports)), ...section(9, vec(elements)), ...section(10, vec(codes))]);
}

// The tail of a loop over local 1 from its value up to local 0: i += 1, and again while i < n.
const kNext = [0x20, 1, 0x41, 1, 0x6a, 0x22, 1, 0x20, 0, 0x48, 0x0d, 0, 0x0b];

// ---------------------------------------------------------------------------------------------------------------------
// Cases

const kCases = [
    {
        name: "integer loop", n: 100000,
        module: {
            types: [func([I32], [I32])],
            functions: [{type: 0, locals: [[2, I32]], body: [
                0x03, 0x40, 0x20, 2, 0x20, 1, 0x20, 1, 0x6c, 0x41, ...sleb(255), 0x71, 0x6a, 0x21, 2, ...kNext,
                0x20, 2]}],
            exports: {run: 0},
        },
        expected(n) {
            let sum = 0;
            for (let i = 0; i < n; ++i)
                sum = (sum + (Math.imul(i, i) & 255)) | 0;
            return sum;
        },
    },
    {
        name: "float loop", n: 100000,
        module: {
            types: [func([I32], [F64])],
            functions: [{type: 0, locals: [[1, I32], [1, F64]], body: [
                0x03, 0x40, 0x20, 2, 0x44, ...f64(0.999), 0xa2, 0x20, 1, 0xb7, 0x44, ...f64(0.5), 0xa2, 0xa0, 0x21, 2,
                ...kNext, 0x20, 2]}],
            exports: {run: 0},
        },
        expected(n) {
            let sum = 0;
            for (let i = 0; i < n; ++i)
                sum = sum * 0.999 + i * 0.5;
            return sum;
        },
    },
    {
        name: "memory loop", n: 100000,
        module: {
            types: [func([I32], [I32])],
            memory: true,
            functions: [{type: 0, locals: [[2, I32]], body: [
                0x03, 0x40, 0x20, 1, 0x41, ...sleb(0xffff), 0x71, 0x20, 1, 0x3a, 0, 0,
                0x20, 2, 0x20, 1, 0x41, 7, 0x6c, 0x41, ...sleb(0xffff), 0x71, 0x2d, 0, 0, 0x6a, 0x21, 2, ...kNext,
                0x20, 2]}],
            exports: {run: 0},
        },
        expected(n) {
            const bytes = new Uint8Array(65536);
            let sum = 0;
            for (let i = 0; i < n; ++i) {
                bytes[i & 0xffff] = i;
                sum = (sum + bytes[Math.imul(i, 7) & 0xffff]) | 0;
            }
            return sum;
        },
    },
    {
        name: "recursive calls", n: 20,
        module: {
            types: [func([I32], [I32])],
            functions: [{type: 0, body: [
                0x20, 0, 0x41, 2, 0x48, 0x04, I32, 0x20, 0, 0x05, 0x20, 0, 0x41, 1, 0x6b, 0x10, 0,
                0x20, 0, 0x41, 2, 0x6b, 0x10, 0, 0x6a, 0x0b]}],
            exports: {run: 0},
        },
        expected(n) {
            const fib = k => k < 2 ? k : fib(k - 1) + fib(k - 2);
            return fib(n);
        },
    },
    {
        name: "indirect calls", n: 20000,
        module: {
            types: [func([I32], [I32])],
            functions: [
                {type: 0, locals: [[2, I32]], body: [
                    0x03, 0x40, 0x20, 2, 0x20, 1, 0x41, 3, 0x71, 0x11, 0, 0, 0x21, 2, ...kNext, 0x20, 2]},
                {type: 0, body: [0x20, 0, 0x41, 1, 0x6a]},
                {type: 0, body: [0x20, 0, 0x41, 2, 0x6a]},
                {type: 0, body: [0x20, 0, 0x41, 3, 0x6c]},
                {type: 0, body: [0x20, 0, 0x41, 5, 0x73]},
            ],
            table: [1, 2, 3, 4],
            exports: {run: 0},
        },
        expected(n) {
            const steps = [s => s + 1, s => s + 2, s => Math.imul(s, 3), s => s ^ 5];
            let sum = 0;
            for (let i = 0; i < n; ++i)
                sum = steps[i & 3](sum) | 0;
            return sum;
        },
    },
    {
        // (type $node (struct (field i32) (field (ref null $node))))
        name: "gc structs", n: 1000,
        module: {
            types: [[0x5f, 2, I32, 0, 0x63, 0, 0], func([I32], [I32])],
            functions: [{type: 1, locals: [[1, I32], [1, [0x63, 0]], [1, I32]], body: [
                0x03, 0x40, 0x20, 1, 0x20, 2, 0xfb, 0, 0, 0x21, 2, ...kNext,
                0x02, 0x40, 0x03, 0x40, 0x20, 2, 0xd1, 0x0d, 1,
                0x20, 3, 0x20, 2, 0xfb, 2, 0, 0, 0x6a, 0x21, 3, 0x20, 2, 0xfb, 2, 0, 1, 0x21, 2, 0x0c, 0, 0x0b, 0x0b,
                0x20, 3]}],
            exports: {run: 0},
        },
        expected(n) {
            return n * (n - 1) / 2;
        },
    },
    {
        // (type $array (array (mut i32)))
        name: "gc arrays", n: 1000,
        module: {
            types: [[0x5e, I32, 1], func([I32], [I32])],
            functions: [{type: 1, locals: [[1, I32], [1, [0x63, 0]], [1, I32]], body: [
                0x20, 0, 0xfb, 7, 0, 0x21, 2,
                0x03, 0x40, 0x20, 2, 0x20, 1, 0x20, 1, 0x41, 3, 0x6c, 0xfb, 14, 0, ...kNext,
                0x41, 0, 0x21, 1,
                0x03, 0x40, 0x20, 3, 0x20, 2, 0x20, 1, 0xfb, 11, 0, 0x6a, 0x21, 3, ...kNext, 0x20, 3]}],
            exports: {run: 0},
        },
        expected(n) {
            return 3 * n * (n - 1) / 2;
        },
    },
    {
        // (tag $e (param i32)), caught by try_table's catch into a block's result
        name: "exceptions", n: 1000,
        module: {
            types: [func([I32], [I32]), func([I32], [])],
            tags: [1],
            functions: [{type: 0, locals: [[2, I32]], body: [
                0x03, 0x40, 0x02, I32, 0x1f, I32, 1, 0, 0, 0, 0x20, 1, 0x08, 0, 0x0b, 0x0b, 0x20, 2, 0x6a, 0x21, 2,
                ...kNext, 0x20, 2]}],
            exports: {run: 0},
        },
        expected(n) {
            return n * (n - 1) / 2;
        },
    },
    {
        // The dot product of the memory's floats with themselves, four lanes at a time, over n bytes.
        name: "simd", n: 65536,
        module: {
            types: [func([I32], [F32])],
            memory: true,
            functions: [{type: 0, locals: [[1, I32], [1, V128]], body: [
                0x03, 0x40, 0x20, 2, 0x20, 1, 0xfd, 0, 4, 0, 0x20, 1, 0xfd, 0, 4, 0, 0xfd, ...uleb(0xe6),
                0xfd, ...uleb(0xe4), 0x21, 2, 0x20, 1, 0x41, 16, 0x6a, 0x22, 1, 0x20, 0, 0x48, 0x0d, 0, 0x0b,
                0x20, 2, 0xfd, 0x1f, 0, 0x20, 2, 0xfd, 0x1f, 1, 0x92, 0x20, 2, 0xfd, 0x1f, 2, 0x92,
                0x20, 2, 0xfd, 0x1f, 3, 0x92]}],
            exports: {run: 0},
        },
        setup(exports) {
            const floats = new Float32Array(exports.memory.buffer);
            for (let i = 0; i < floats.length; ++i)
                floats[i] = (i % 7) * 0.25;
        },
        expected(n) {
            const lanes = [0, 0, 0, 0];
            for (let i = 0; i < n / 4; ++i) {
                const value = Math.fround((i % 7) * 0.25);
                lanes[i & 3] = Math.fround(lanes[i & 3] + Math.fround(value * value));
            }
            return Math.fround(Math.fround(Math.fround(lanes[0] + lanes[1]) + lanes[2]) + lanes[3]);
        },
    },
    {
        name: "calls into wasm", n: 1000,
        module: {
            types: [func([I32, I32], [I32])],
            functions: [{type: 0, body: [0x20, 0, 0x20, 1, 0x6a]}],
            exports: {add: 0},
        },
        // Script runs the loop, calling the module's add.
        run(exports, n) {
            let sum = 0;
            for (let i = 0; i < n; ++i)
                sum = exports.add(sum, i);
            return sum;
        },
        expected(n) {
            return n * (n - 1) / 2;
        },
    },
    {
        name: "calls into js", n: 1000,
        module: {
            types: [func([I32], [I32])],
            imports: [{module: "js", name: "step", type: 0}],
            functions: [{type: 0, locals: [[2, I32]], body: [0x03, 0x40, 0x20, 2, 0x10, 0, 0x21, 2, ...kNext, 0x20, 2]}],
            exports: {run: 0},
        },
        imports: {js: {step: sum => sum + 3}},
        expected(n) {
            return 3 * n;
        },
    },
];

// Compiles and instantiates a case's module, checks its answer, and returns the function that runs it once.
function prepare(c) {
    const instance = new WebAssembly.Instance(new WebAssembly.Module(encode(c.module)), c.imports || {});
    const exports = instance.exports;
    if (c.setup)
        c.setup(exports);
    const run = c.run ? () => c.run(exports, c.n) : () => exports.run(c.n);
    const answer = run();
    const expected = c.expected(c.n);
    if (answer !== expected)
        throw new Error(c.name + " answered " + answer + ", not " + expected);
    return run;
}

function benchmark(only) {
    const rows = [];
    for (const c of kCases) {
        if (only !== undefined && only.name !== c.name)
            continue;
        // A case of a feature that the engine does not compile, as an older build lacks SIMD, is left out.
        let run = null;
        try {
            run = prepare(c);
        } catch (e) {
            if (e instanceof WebAssembly.CompileError)
                continue;
            throw e;
        }
        const row = {name: c.name, steps: c.n};
        if (only !== undefined) {
            row.time = only.runs !== 0 ? elapsed(run, only.runs) / only.runs : 0;
            row.runs = only.runs;
        } else {
            Object.assign(row, measuredFields({time: measure(run)}));
        }
        rows.push(row);
    }
    return rows;
}

globalThis.__REPORT__(benchmark(globalThis.__ONLY__));
