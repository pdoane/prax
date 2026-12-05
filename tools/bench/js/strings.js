// Strings: building, slicing, searching, splitting and joining.
function run() {
    let text = '';
    for (let i = 0; i < 500; ++i)
        text += `item${i},`;
    const parts = text.split(',');
    let total = parts.length;
    for (const part of parts)
        total += part.length + (part.indexOf('9') >= 0 ? 1 : 0);
    const joined = parts.join('-');
    total += joined.slice(100, 200).charCodeAt(5) + joined.toUpperCase().length;
    total += joined.replace('item1', 'x').length + joined.lastIndexOf('item2');
    return total;
}

// What run() returns, which js_bench checks before it measures.
var checksum = 14153;
