// Measures the garbage collector under the heaps that pages build, the same way on every engine.
//
// Nothing here is engine specific. tools/bench/measure.js describes the loader, which runs this file the same way in
// pr_shell and in a browser.
//
// Each scenario builds a heap that it keeps, then takes steps that allocate and drop objects against it. A step's cost
// includes the collections that its allocation brings on, so a collector whose work grows with what is kept, rather
// than with what is dropped, shows here. Each scenario reports two cases: its throughput, the time of one step as
// measure() takes it, and its worst step, the longest single step of a run, which is the longest pause that a page
// would see from the collector. The scenarios:
//
//   temporaries      short-lived objects over a heap that keeps almost nothing
//   object graph     a large graph of records, a fraction of which each step replaces, so that old objects come to
//                    point at new ones
//   large DOM        short-lived objects over a document of many elements, a quarter of which hold a listener and an
//                    expando property, whose wrappers a collector cannot drop
//   subtrees         subtrees with listeners attached to the document and later removed, so that detached trees with
//                    state become garbage
//   wrapper walk     a walk over the large document's nodes, whose wrappers are made and dropped

// The steps of one run of a worst-step case, and the runs of which the median is the case's time.
const kWorstSteps = 400;
const kWorstRuns = 5;

// The nodes of each temporary tree.
const kTreeDepth = 9;

// The records that the object graph keeps, and the records that each step replaces.
const kRecords = 200000;
const kReplaced = 2000;

// The elements of the large document, in groups of kGroup under one div each.
const kElements = 40000;
const kGroup = 40;

// The subtrees that the document holds at once, and the elements of each.
const kSubtrees = 200;
const kSubtreeElements = 50;

// Returns a binary tree of `depth` levels of small objects, as code that builds and drops intermediate values does.
function temporaryTree(depth) {
    if (depth === 0)
        return {value: 0};
    return {left: temporaryTree(depth - 1), right: temporaryTree(depth - 1), label: "n" + depth};
}

// A record of the object graph: a few properties, an array, a string and a link to another record.
function record(i, link) {
    return {id: i, name: "record " + i, tags: [i & 7, i & 15, i & 31], payload: {x: i, y: -i}, link};
}

// The object graph: kRecords records in a ring, which each step replaces kReplaced of, in turn. The record half the
// ring away comes to link to each new record, so that old records point at new ones. A link always points forward in
// time, from a record to one made later, so what the graph keeps stays bounded however many steps run: a record that
// the ring dropped lives only until the link to it is replaced, within one turn of the ring.
function objectGraph() {
    const records = new Array(kRecords);
    for (let i = 0; i < kRecords; ++i)
        records[i] = record(i, null);
    let next = 0;
    return {
        records,
        step() {
            for (let i = 0; i < kReplaced; ++i) {
                const at = next;
                next = (next + 1) % kRecords;
                const fresh = record(at, null);
                records[at] = fresh;
                records[(at + kRecords / 2) % kRecords].link = fresh;
            }
        },
    };
}

// The large document: kElements elements in groups, every fourth with a listener and an expando property.
function largeDocument() {
    const host = document.body.appendChild(document.createElement("div"));
    let markup = "";
    for (let i = 0; i < kElements / kGroup; ++i) {
        markup += '<div class="group">';
        for (let j = 0; j < kGroup; ++j)
            markup += '<span class="item">' + j + "</span>";
        markup += "</div>";
    }
    host.innerHTML = markup;
    let count = 0;
    const items = host.getElementsByTagName("span");
    for (let i = 0; i < items.length; i += 4) {
        const item = items[i];
        item.addEventListener("click", () => { ++count; });
        item.expando = {index: i};
    }
    return host;
}

// A subtree of kSubtreeElements elements, each with a listener and an expando property.
function subtree(index) {
    const root = document.createElement("section");
    for (let i = 0; i < kSubtreeElements; ++i) {
        const child = root.appendChild(document.createElement("p"));
        child.addEventListener("click", () => child.expando.clicks++);
        child.expando = {index, clicks: 0};
    }
    return root;
}

// The subtrees: kSubtrees in the document, of which each step removes the oldest and attaches a new one.
function subtrees() {
    const host = document.body.appendChild(document.createElement("div"));
    for (let i = 0; i < kSubtrees; ++i)
        host.appendChild(subtree(i));
    let next = kSubtrees;
    return {
        host,
        step() {
            host.firstChild.remove();
            host.appendChild(subtree(next++));
        },
    };
}

// Returns the nodes under `root`, visited through their wrappers, which the walk drops as it goes.
function walk(root) {
    let nodes = 0;
    for (let group = root.firstChild; group !== null; group = group.nextSibling) {
        for (let item = group.firstChild; item !== null; item = item.nextSibling)
            ++nodes;
    }
    return nodes;
}

// The scenarios. Each has a name, a setup that builds what it keeps and returns its step, and a teardown that lets it
// go.
const kScenarios = [
    {
        name: "temporaries",
        setup: () => ({step: () => temporaryTree(kTreeDepth)}),
    },
    {
        name: "object graph",
        setup: objectGraph,
    },
    {
        name: "large DOM",
        setup() {
            const host = largeDocument();
            return {host, step: () => temporaryTree(kTreeDepth)};
        },
    },
    {
        name: "subtrees",
        setup: subtrees,
    },
    {
        name: "wrapper walk",
        setup() {
            const host = largeDocument();
            return {host, step: () => walk(host)};
        },
    },
];

// Returns the longest of `steps` calls of `step`, in milliseconds.
function worstStep(step, steps) {
    let worst = 0;
    for (let i = 0; i < steps; ++i) {
        const started = measureClock();
        step();
        worst = Math.max(worst, measureClock() - started);
    }
    return worst;
}

// Measures a worst-step case: the median of kWorstRuns runs' worst steps, and the least and greatest of them.
function measureWorst(step) {
    const worsts = [];
    for (let i = 0; i < kWorstRuns; ++i)
        worsts.push(worstStep(step, kWorstSteps));
    worsts.sort((a, b) => a - b);
    return {time: worsts[worsts.length >> 1], range: [worsts[0], worsts[worsts.length - 1]]};
}

function benchmark(only) {
    const rows = [];
    for (const scenario of kScenarios) {
        const throughput = scenario.name;
        const worst = scenario.name + " worst step";
        if (only !== undefined && only.name !== throughput && only.name !== worst)
            continue;
        const state = scenario.setup();
        if (only !== undefined) {
            const row = {name: only.name, runs: only.runs};
            row.time = only.runs === 0 ? 0 : only.name === worst ? worstStep(state.step, only.runs)
                                                                 : elapsed(state.step, only.runs) / only.runs;
            rows.push(row);
        } else {
            rows.push(Object.assign({name: throughput}, measuredFields({time: measure(state.step)})));
            rows.push(Object.assign({name: worst}, measuredFields({time: measureWorst(state.step)})));
        }
        if (state.host)
            state.host.remove();
    }
    return rows;
}

globalThis.__REPORT__(benchmark(globalThis.__ONLY__));
