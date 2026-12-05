// Closures: functions made in loops, and the array methods that call them.
function makeCounter(step) {
    let value = 0;
    return () => (value += step);
}

function run() {
    const counters = [];
    for (let i = 0; i < 200; ++i)
        counters.push(makeCounter(i % 7));
    let total = 0;
    for (let round = 0; round < 10; ++round) {
        for (const next of counters)
            total += next();
    }
    const values = Array.from({ length: 2000 }, (_, i) => i);
    total += values.map(v => v * 2).filter(v => v % 3 === 0).reduce((a, b) => a + b, 0);
    return total;
}

// What run() returns, which js_bench checks before it measures.
var checksum = 1365336;
