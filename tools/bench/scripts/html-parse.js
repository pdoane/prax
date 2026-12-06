// Measures parsing a page with DOMParser, over the pages that `__INPUT__` holds by name, and over markup nested
// hundreds of thousands deep, whose parse must cost in proportion to its length.
//
// Nothing here is engine specific. tools/bench/measure.js describes the loader, which runs this file the same way in
// pr_shell and in a browser. lib/html/tests/html_bench.cpp parses the same pages through the C API.

// Returns the number of nodes in the tree, which shows that the two sides built the same tree. It is counted outside
// the timed region, because only the parse is being measured. It walks the tree without recursion, as a tree may be
// deeper than a call stack.
function countNodes(root) {
    let count = 0;
    for (let node = root; node !== null;) {
        ++count;
        if (node.firstChild !== null) {
            node = node.firstChild;
            continue;
        }
        while (node !== root && node.nextSibling === null)
            node = node.parentNode;
        node = node === root ? null : node.nextSibling;
    }
    return count;
}

function row(name, text, type = "text/html") {
    const parser = new DOMParser();
    const parse = measure(() => parser.parseFromString(text, type));
    return Object.assign({name, nodes: countNodes(parser.parseFromString(text, type))}, measuredFields({parse}));
}

// The depth of the nested markup: formatting elements, which HTML's tree builder keeps a list of as it nests them, and
// XML.
const kDeep = 200000;

function benchmark(pages) {
    const rows = [];
    for (const [name, text] of Object.entries(pages))
        rows.push(row(name, text));
    rows.push(row("deep formatting", "<div><p><span><b><i>".repeat(kDeep / 5)));
    rows.push(row("deep xml", "<a>".repeat(kDeep) + "</a>".repeat(kDeep), "application/xml"));
    return rows;
}

globalThis.__REPORT__(benchmark(globalThis.__INPUT__));
