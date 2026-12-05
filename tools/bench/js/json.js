// JSON: a nested value written to text and read back.
const value = {
    name: 'catalog',
    items: Array.from({ length: 100 }, (_, i) => ({ id: i, label: 'item ' + i, tags: ['a', 'b', String(i % 7)],
        price: i * 1.5, available: i % 2 === 0 })),
};

function run() {
    let total = 0;
    for (let i = 0; i < 5; ++i) {
        const text = JSON.stringify(value);
        const back = JSON.parse(text);
        total += text.length + back.items.length + back.items[i].id;
    }
    return total;
}

// What run() returns, which js_bench checks before it measures.
var checksum = 39930;
