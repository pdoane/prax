// Arrays: pushes and pops, a sort with a comparator, and searches.
function run() {
    const values = [];
    let seed = 7;
    for (let i = 0; i < 3000; ++i) {
        seed = (seed * 1103515245 + 12345) % 2147483648;
        values.push(seed % 10000);
    }
    const sorted = values.slice().sort((a, b) => a - b);
    let total = sorted[0] + sorted[sorted.length - 1];
    const queue = [];
    for (let i = 0; i < 1000; ++i) {
        queue.push(i);
        if (i % 3 === 0)
            total += queue.shift();
    }
    total += values.indexOf(sorted[1500]) + values.concat(queue).length;
    return total;
}

// What run() returns, which js_bench checks before it measures.
var checksum = 69292;
