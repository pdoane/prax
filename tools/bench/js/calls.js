// Calls: recursion, and methods called through an object.
function fib(n) {
    return n < 2 ? n : fib(n - 1) + fib(n - 2);
}

const counter = {
    total: 0,
    add(n) { this.total += n; return this; },
};

function run() {
    counter.total = 0;
    for (let i = 0; i < 2000; ++i)
        counter.add(i).add(1);
    return fib(20) + counter.total;
}

// What run() returns, which js_bench checks before it measures.
var checksum = 2007765;
