#!/usr/bin/env python3
"""Compares lib/markdown's HTML with the examples of the CommonMark and GFM specifications.

`commonmark` runs the examples of CommonMark's spec.txt with no extension. `gfm` runs the examples of GFM's spec.txt,
each with the extensions that its example line names, the examples of cmark-gfm's extensions.txt and regression.txt,
and the examples of its smart_punct.txt with smart punctuation. A case's key is the file and the example's number, as
spec:12. A case passes if its HTML is the example's, byte for byte, and if a parse that takes the source a byte at a
time gives the same HTML. An example whose HTML is <IGNORE> passes if the parse finishes. The parts of the scoreboard
are the sections that the examples are in.
"""

import collections
import os
import sys

from tools.suite import corpus

# The example files of each suite, with the extensions that every example of the file parses.
SUITES = {
    "commonmark": [("spec", os.path.join("commonmark-spec", "spec.txt"), [])],
    "gfm": [("spec", os.path.join("cmark-gfm", "test", "spec.txt"), []),
            ("extensions", os.path.join("cmark-gfm", "test", "extensions.txt"),
             ["table", "strikethrough", "autolink", "tagfilter", "footnotes", "tasklist"]),
            ("regression", os.path.join("cmark-gfm", "test", "regression.txt"), []),
            ("smart", os.path.join("cmark-gfm", "test", "smart_punct.txt"), ["smart"])],
}

FENCE = "`" * 32

# A case: its key, the part of the scoreboard that it counts in, the extensions that it parses, its source, and the HTML
# of its example.
Case = collections.namedtuple("Case", "key part names markdown html")

# The HTML of an example that checks only that a parse finishes.
IGNORE = "<IGNORE>\n"


def examples(path):
    """Returns each example of the spec file at `path`, as (number, section, extensions, markdown, html). Examples are
    numbered from 1, and a disabled example keeps its number."""
    found = []
    section = ""
    number = 0
    state = None
    markdown, html, names = [], [], []
    with open(path, encoding="utf-8") as f:
        for line in f:
            if state is None:
                if line.startswith(FENCE + " example"):
                    names = line[len(FENCE + " example"):].split()
                    state, markdown, html = "markdown", [], []
                elif line.startswith("#"):
                    section = line.lstrip("#").strip()
                continue
            if line.rstrip("\n") == FENCE:
                number += 1
                if "disabled" not in names:
                    found.append((number, section, names, "".join(markdown).replace("→", "\t"),
                                  "".join(html).replace("→", "\t")))
                state = None
            elif state == "markdown" and line.rstrip("\n") == ".":
                state = "html"
            else:
                (markdown if state == "markdown" else html).append(line)
    return found


def main():
    if len(sys.argv) < 2 or sys.argv[1] not in SUITES:
        sys.exit("usage: markdown_spec.py commonmark|gfm [args...]")
    name = sys.argv.pop(1)
    third_party = os.path.join(corpus.ROOT, "third_party")
    args = corpus.arguments(corpus.binary("markdown_spec"), third_party).parse_args()
    suite = corpus.Data(name)

    cases = []
    keys = set()
    for file, relative, extensions in SUITES[name]:
        path = os.path.join(args.tests, relative)
        if not os.path.isfile(path):
            sys.exit("%s missing; run ./dev.sh fetch %s" % (path, "commonmark" if name == "commonmark" else "cmark_gfm"))
        for number, section, names, markdown, html in examples(path):
            key = "%s:%d" % (file, number)
            keys.add(key)
            if suite.runs(key, args.match):
                cases.append(Case(key, "%s: %s" % (file, section), sorted(set(names + extensions)), markdown, html))
    if not cases:
        sys.exit("no Markdown cases selected")
    if args.list:
        print("%d Markdown cases" % len(cases))
        return 0
    corpus.require(args.binary, name)

    frames = b"".join(corpus.frame(case.markdown.encode("utf-8"), (",".join(case.names) or "commonmark").encode())
                      for case in cases)
    results = corpus.answers([args.binary], frames, len(cases))

    outcome = corpus.Results(args, suite, keys=keys)
    for case, result in zip(cases, results):
        streamed = result["streamed"]
        # An example whose HTML is <IGNORE> tests only that the parse finishes.
        agrees = (case.html == IGNORE or result["html"] == case.html) and streamed
        detail = case.part + ("" if streamed else ", which streams differently")
        lines = ["markdown %r" % case.markdown, "expected %r" % case.html, "got      %r" % result["html"]]
        outcome.case(case.key, int(agrees), detail=detail, lines=lines, part=case.part)
    return outcome.finish()


if __name__ == "__main__":
    sys.exit(main())
