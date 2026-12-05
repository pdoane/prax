#!/usr/bin/env python3
"""Runs test262's tests through a test262 harness, and scores them by part.

A suite is a harness and the directories under test262's test/ that it runs (SUITES). A case is a test file, keyed by
its path under test/. It runs as test262's INTERPRETING.md says: in sloppy and in strict mode unless its flags choose
one, after assert.js, sta.js and the harness files that it includes, or alone if it is raw. It passes if every run does
what the test expects: completes, or throws the error that its negative metadata names. An async test also includes
doneprintHandle.js, and passes once its jobs have run if it printed that it completed. Its agent may block in
Atomics.wait unless its flags say CanBlockIsFalse. A part of the suite is the
directory two levels under test/, as built-ins/Array, or the directory that the suite runs if it has no subdirectories.

A plain run leaves out the cases that need a feature that the suite's features.txt lists, in the errata's form, each
feature with what it waits on. A case that runs agents ($262.agent) needs the feature "$262.agent". Failures count in
the scoreboard, as in WPT, and the errata record only where test262 is wrong.

--gc-stress makes each case's heap collect at every safepoint, which finds a value that nothing roots, and in a build
with assertions a write barrier that is missing. It leaves the scoreboard alone, since cases may run past their time.

--engine quickjs runs the cases in QuickJS (quickjs_test262.cpp) rather than lib/js, so that lib/js's conformance can
be read against the engine that it replaces, and --every-feature runs the cases that features.txt leaves out too. Each
leaves the scoreboard alone.

Usage: python3 -m tools.suite.test262.test262 <suite> [--match GLOB] [--verbose] [--failures] [--list] [--gc-stress]
                                              [--engine js|quickjs] [--every-feature]
"""

import concurrent.futures
import json
import os
import re
import subprocess
import sys

from tools.suite import corpus

TEST262 = os.path.join(corpus.ROOT, "third_party", "test262-ecma262")


class Config:
    """A suite: its harness, and the directories under test/ that it runs."""

    def __init__(self, harness, roots):
        self.harness = harness
        self.roots = roots


SUITES = {
    # ECMA-262 in lib/js.
    "test262": Config("js_test262", ("built-ins", "language", "annexB", "harness")),
}

# The harness of each engine that a suite runs in, by --engine.
HARNESSES = {"js": "js_test262", "quickjs": "quickjs_test262"}

# The seconds that one run of a case may take in the default build, which the harness enforces. A conformance case
# takes milliseconds, so one that takes longer fails as slow, and its speed is a benchmark's to measure.
SECONDS = 1

# The cases that one process of the harness runs.
BATCH = 64

# The flags that choose a case's modes. A module runs once, as a module.
MODES = {"onlyStrict": ("strict",), "noStrict": ("sloppy",), "raw": ("raw",), "module": ("module",)}


class Case:
    """A test file: its key, its source, and the modes, includes, features and expected error that its metadata
    names."""

    def __init__(self, key, path):
        self.key = key
        self.path = os.path.abspath(path)
        self.label = ""
        # The source keeps its line terminators, which a function's source text holds as they are.
        with open(path, encoding="utf-8", newline="") as f:
            self.source = f.read()
        meta = metadata(self.source.replace("\r\n", "\n").replace("\r", "\n"))
        self.includes = meta.get("includes", [])
        flags = meta.get("flags", [])
        self.features = meta.get("features", [])
        # A case that runs agents (INTERPRETING.md's $262.agent), which no metadata names, needs them as a feature.
        if "$262.agent" in self.source:
            self.features = self.features + ["$262.agent"]
        self.can_block = "CanBlockIsFalse" not in flags
        self.negative = meta.get("negative")
        self.asynchronous = "async" in flags
        if self.asynchronous:
            self.includes = self.includes + ["doneprintHandle.js"]
        self.modes = ("sloppy", "strict")
        for flag in flags:
            self.modes = MODES.get(flag, self.modes)


def metadata(source):
    """Returns a test's frontmatter (/*--- ---*/) by key: its includes, flags and features, each written as a flow
    list or a block list of YAML, and the type of error that a negative test expects."""
    match = re.search(r"/\*---(.*?)---\*/", source, re.S)
    meta = {}
    if not match:
        return meta
    key = None
    for line in match.group(1).splitlines():
        head = re.match(r"^(\w+):\s*(.*)$", line)
        if head:
            key, value = head.group(1), head.group(2).strip()
            if value.startswith("["):
                meta[key] = [item.strip() for item in value.strip("[]").split(",") if item.strip()]
                key = None
            elif value:
                key = None
            else:
                meta[key] = []
            continue
        if key == "negative":
            field = re.match(r"^\s+type:\s*(\S+)", line)
            if field:
                meta["negative"] = field.group(1)
            continue
        item = re.match(r"^\s+-\s+(.*)$", line)
        if item and key is not None:
            meta[key].append(item.group(1).strip())
    if meta.get("negative") == []:
        del meta["negative"]
    return meta


def part_of(key):
    """Returns the part of the suite that a key is in: its first two directories, or its first if it has one."""
    directories = key.split("/")[:-1]
    return "/".join(directories[:2]) if directories else key


def parts(tests, roots):
    """Returns the suite's parts, a list of (name, cases), each part's cases in the order of their keys."""
    grouped = {}
    for root in roots:
        for directory, _, names in os.walk(os.path.join(tests, root)):
            for name in names:
                if not name.endswith(".js") or name.endswith("_FIXTURE.js"):
                    continue
                path = os.path.join(directory, name)
                key = os.path.relpath(path, tests).replace(os.sep, "/")
                grouped.setdefault(part_of(key), []).append(Case(key, path))
    return [(name, sorted(cases, key=lambda case: case.key)) for name, cases in sorted(grouped.items())]


def frames(case):
    """Returns the frames of a case's runs, one for each mode, each with the test's path, which a module's imports
    resolve against."""
    includes = ",".join(case.includes) if case.includes else "-"
    negative = case.negative or "-"
    data = case.source.encode("utf-8")
    completion = b"async" if case.asynchronous else b"sync"
    path = case.path.encode("utf-8")
    block = b"block" if case.can_block else b"noblock"
    return [corpus.frame(data, mode.encode(), includes.encode(), negative.encode(), completion, path, block)
            for mode in case.modes]


def run_batch(command, cases):
    """Returns the harness's answer to each case of `cases`: every run of a case must do what it expects. A harness that
    dies takes its batch again one case to a process, so that the case that killed it fails alone."""
    framed = b"".join(frame for case in cases for frame in frames(case))
    runs = sum(len(case.modes) for case in cases)
    deadline = SECONDS * corpus.SLOWDOWN * runs + 10
    try:
        done = subprocess.run(command, input=framed, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=deadline)
        # A line ends at a line feed alone: a message may hold U+2028 or U+2029, which splitlines() also breaks at.
        lines = done.stdout.decode("utf-8", "replace").removesuffix("\n").split("\n")
        died = done.returncode != 0 or len(lines) != runs
        # What the harness wrote first as it died, as an assertion's message, follows the exit.
        said = done.stderr.decode("utf-8", "replace").strip().splitlines()
        detail = "the harness exited %d" % done.returncode + ("" if not said else ": " + " / ".join(said[:2]))
    except subprocess.TimeoutExpired:
        died = True
        detail = "the harness ran past its deadline"
    if died:
        if len(cases) > 1:
            return [got for case in cases for got in run_batch(command, [case])]
        return [{"ok": False, "detail": detail}]
    answers = [json.loads(line) for line in lines]
    results = []
    at = 0
    for case in cases:
        mine = answers[at:at + len(case.modes)]
        at += len(case.modes)
        failed = [(mode, got) for mode, got in zip(case.modes, mine) if not got["ok"]]
        if failed:
            # The first failing run says what went wrong. The other modes of a case fail alike, as a rule.
            mode, got = failed[0]
            where = "every mode" if len(failed) == len(case.modes) and len(failed) > 1 else mode
            results.append({"ok": False, "detail": "%s: %s" % (where, got.get("detail", ""))})
        else:
            results.append({"ok": True})
    return results


def main():
    if len(sys.argv) < 2 or sys.argv[1] not in SUITES:
        sys.exit("usage: test262.py <%s> [options]" % "|".join(SUITES))
    suite = sys.argv.pop(1)
    config = SUITES[suite]
    ap = corpus.arguments(corpus.binary(config.harness), os.path.join(TEST262, "test"))
    ap.add_argument("--gc-stress", action="store_true",
                    help="collect at every safepoint of each case; leaves the scoreboard alone")
    ap.add_argument("--engine", choices=sorted(HARNESSES), default="js",
                    help="the engine that runs the cases; another than js leaves the scoreboard alone")
    ap.add_argument("--every-feature", action="store_true",
                    help="run the cases that features.txt leaves out too; leaves the scoreboard alone")
    args = ap.parse_args()
    if args.engine != "js":
        if args.gc_stress:
            sys.exit("--gc-stress needs --engine js")
        args.binary = corpus.binary(HARNESSES[args.engine])
    args.diagnostic = args.gc_stress or args.engine != "js" or args.every_feature
    if not all(os.path.isdir(os.path.join(args.tests, root)) for root in config.roots):
        sys.exit("test262 corpus missing; run ./dev.sh fetch test262")
    data = corpus.Data(suite)
    features = corpus.read_errata(data.path("features.txt"))
    files = parts(args.tests, config.roots)
    needed = {feature for _, cases in files for case in cases for feature in case.features}
    if args.list:
        return corpus.listing(files)

    # A plain run leaves out the cases of a feature that waits; a narrowed run runs them.
    waiting = {}
    if args.match is None and not args.every_feature:
        for name, cases in files:
            kept = []
            for case in cases:
                listed = [feature for feature in case.features if feature in features]
                if listed:
                    waiting[listed[0]] = waiting.get(listed[0], 0) + 1
                else:
                    kept.append(case)
            cases[:] = kept
        files = [(name, cases) for name, cases in files if cases]
    corpus.require(args.binary, suite)
    command = [args.binary, os.path.join(TEST262, "harness"), str(SECONDS * corpus.SLOWDOWN)]
    if args.gc_stress:
        command.append("--gc-stress")
    width = max(len(case.key) for _, cases in files for case in cases)

    # Every part's cases go to the harness together, so that the batches keep every core busy.
    runnable = [case for _, cases in files for case in cases if data.runs(case.key, args.match)]
    batches = [runnable[i:i + BATCH] for i in range(0, len(runnable), BATCH)]
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        got = [result for batch in pool.map(lambda b: run_batch(command, b), batches) for result in batch]
    answers = {case.key: result for case, result in zip(runnable, got)}

    def show(case, got, cut):
        """Returns what a case that fails did: its first line in a plain run, and the whole of it in a narrowed one."""
        detail = got["detail"] if got else ""
        if cut is not None:
            detail = detail.split("\n")[0]
            if len(detail) > cut:
                detail = detail[:cut] + "..."
        return detail.split("\n") if detail else []

    results = corpus.Results(args, data, keys={case.key for _, cases in files for case in cases},
                             requires_errata=False, width=width)
    cut = corpus.clip(args.match)
    for name, cases in files:
        batch = [case for case in cases if data.runs(case.key, args.match)]
        results.left += sum(1 for case in cases if corpus.selected(case.key, args.match)) - len(batch)
        if not batch:
            continue
        for case in batch:
            got = answers[case.key]
            results.case(case.key, int(got["ok"]), lines=() if got["ok"] else show(case, got, cut), part=name)
    if not results.parts:
        sys.exit("no cases matched %s" % corpus.described(args.match))
    notes = ["%d cases left out for %s: %s" % (count, feature, features[feature])
             for feature, count in sorted(waiting.items())]
    status = results.finish(notes=notes)
    stale = sorted(feature for feature in features if feature not in needed)
    for feature in stale:
        print("features.txt names %s, which no case needs" % feature)
    return status or int(bool(stale))


if __name__ == "__main__":
    sys.exit(main())
