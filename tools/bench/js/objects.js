// Objects: many of one shape, made, read and written.
function run() {
    const points = [];
    for (let i = 0; i < 2000; ++i)
        points.push({ x: i % 97, y: i % 89, weight: 1 });
    let sum = 0;
    for (const p of points) {
        p.weight = p.x * p.y;
        sum += p.weight + p.x - p.y;
    }
    const bag = {};
    for (let i = 0; i < 500; ++i)
        bag['k' + (i % 50)] = i;
    for (const key in bag)
        sum += bag[key];
    return sum;
}

// What run() returns, which js_bench checks before it measures.
var checksum = 4093790;
