// Numbers in loops: a sieve over an array, and integer arithmetic.
function run() {
    const limit = 20000;
    const composite = new Array(limit + 1).fill(false);
    let count = 0;
    for (let i = 2; i <= limit; ++i) {
        if (composite[i])
            continue;
        ++count;
        for (let j = i * i; j <= limit; j += i)
            composite[j] = true;
    }
    let hash = 0;
    for (let i = 0; i < 20000; ++i)
        hash = (hash * 31 + i) % 1000003;
    return count + hash;
}

// What run() returns, which js_bench checks before it measures.
var checksum = 669734;
