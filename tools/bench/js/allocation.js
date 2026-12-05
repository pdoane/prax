// Allocation: binary trees made, walked and dropped, which the collector frees.
function make(depth) {
    return depth === 0 ? { left: null, right: null } : { left: make(depth - 1), right: make(depth - 1) };
}

function check(node) {
    return node.left === null ? 1 : 1 + check(node.left) + check(node.right);
}

function run() {
    let total = 0;
    for (let i = 0; i < 8; ++i)
        total += check(make(10));
    return total;
}

// What run() returns, which js_bench checks before it measures.
var checksum = 16376;
