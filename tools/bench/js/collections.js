// Map and Set: insertions, lookups, deletions and iteration.
function run() {
    const map = new Map();
    const set = new Set();
    for (let i = 0; i < 2000; ++i) {
        map.set('key' + (i % 500), i);
        set.add(i % 300);
    }
    let total = map.size + set.size;
    for (let i = 0; i < 2000; ++i) {
        total += map.get('key' + (i % 700)) || 0;
        if (set.has(i))
            ++total;
    }
    for (let i = 0; i < 100; ++i)
        set.delete(i);
    for (const [key, v] of map)
        total += v + key.length;
    return total + set.size;
}

// What run() returns, which js_bench checks before it measures.
var checksum = 3503190;
