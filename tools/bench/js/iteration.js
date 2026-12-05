// Iteration: generators, for-of, spread and destructuring.
function* range(from, to) {
    for (let i = from; i < to; ++i)
        yield i;
}

function run() {
    let total = 0;
    for (const i of range(0, 2000))
        total += i;
    const spread = [...range(0, 500)];
    total += Math.max(...spread);
    for (let i = 0; i < 1000; ++i) {
        const [a, b, ...rest] = [i, i + 1, i + 2, i + 3];
        const { x, y = 2 } = { x: a + b };
        total += x + y + rest.length;
    }
    return total;
}

// What run() returns, which js_bench checks before it measures.
var checksum = 3003499;
