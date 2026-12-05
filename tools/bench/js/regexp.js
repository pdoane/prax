// Regular expressions: tests, global matches and replacements over text.
const line = 'The quick brown fox jumps over the lazy dog 42 times, at 3.14 past 10:30. ';
const text = line.repeat(20);

function run() {
    let total = 0;
    const words = text.match(/\b[a-z]+\b/g);
    total += words.length;
    total += text.replace(/\d+/g, n => String(n.length)).length;
    const time = /(\d+):(\d+)/;
    for (let i = 0; i < 200; ++i) {
        const m = time.exec(line);
        total += Number(m[1]) + Number(m[2]);
        if (/fox|cat/.test(line))
            ++total;
    }
    return total;
}

// What run() returns, which js_bench checks before it measures.
var checksum = 9820;
