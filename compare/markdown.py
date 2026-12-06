"""The markdown domain: lib/markdown's HTML beside cmark-gfm's on Markdown files, beyond what the specifications'
examples cover.

Each file named, or each .md file under a directory named, is parsed with GFM's extensions and footnotes by both. With
no paths, the files are the repository's own Markdown and that of the checkouts under third_party. A file whose HTML
differs is a case that differs, shown with the start of the difference, and the errata record the files in which
lib/markdown is right (markdown/errata.txt), as where CommonMark 0.31.2 changed what GFM 0.29 says.
"""

import argparse
import difflib
import os
import sys

from compare import build, errata
from tools.suite import corpus

# The extensions that both parse, as cmark-gfm names them.
EXTENSIONS = b"table,strikethrough,autolink,tagfilter,tasklist,footnotes"


def markdown_files(paths):
    """Returns the Markdown files that `paths` name: each file, and each .md file under each directory."""
    files = []
    for path in paths:
        if os.path.isdir(path):
            for directory, _, names in os.walk(path):
                files += [os.path.join(directory, name) for name in sorted(names) if name.endswith(".md")]
        elif os.path.isfile(path):
            files.append(path)
    return sorted(set(files))


def run(argv, measure):
    ap = argparse.ArgumentParser(prog="./dev.sh compare markdown", description=__doc__.split("\n")[0])
    ap.add_argument("paths", nargs="*", help="Markdown files, or directories to find them in")
    ap.add_argument("--shown", type=int, default=10, help="how many files that differ without an entry to show")
    ap.add_argument("--lines", type=int, default=12, help="how many lines of each difference to show")
    args = ap.parse_args(argv)
    paths = args.paths or [os.path.join(corpus.ROOT, name) for name in ("README.md", "docs", "third_party")]
    files = markdown_files(paths)
    if not files:
        sys.exit("no Markdown files")
    engine = build.program("markdown_spec")
    reference = build.program("cmark_gfm_reference")

    sources = []
    for path in files:
        with open(path, "rb") as f:
            sources.append(f.read())
    ours = corpus.answers([engine], b"".join(corpus.frame(s, EXTENSIONS, b"whole") for s in sources), len(sources))
    theirs = corpus.answers([reference], b"".join(corpus.frame(s, EXTENSIONS) for s in sources), len(sources))

    account = errata.Account("markdown", "markdown")
    shown = 0
    for path, a, b in zip(files, ours, theirs):
        key = os.path.relpath(path, corpus.ROOT).replace(os.sep, "/")
        agrees = a["html"] == b["html"]
        if not agrees and key not in account.errata and shown < args.shown:
            shown += 1
            print(key)
            diff = difflib.unified_diff(b["html"].splitlines(), a["html"].splitlines(), "cmark-gfm", "lib/markdown",
                                        lineterm="", n=1)
            for line in list(diff)[:args.lines]:
                print("  " + line)
        account.add(key, agrees, "the HTML differs")
    return account.report()
