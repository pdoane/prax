#!/usr/bin/env python3
"""Orders includes as lint's include-order check requires (tools/style/includes.py). Generated files are left alone:
their generators order theirs as they write them.

Usage: python3 -m tools.lint.includes [path...]
"""

import argparse
import os
import sys

import tools
from tools.lint import lint
from tools.lint import rewrap
from tools.style import includes
from tools.style import source


def fix(path):
    """Orders the includes of `path`, and returns true if the file changed. A generated file is left to its generator,
    which orders its includes as it writes it."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    if source.is_generated(text):
        return False
    result = includes.ordered_text(os.path.relpath(path, tools.ROOT).replace(os.sep, "/"), text, lint.THIRD_PARTY)
    if result == text:
        return False
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(result)
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("paths", nargs="*", help="files to fix, or every source that lint reads")
    args = parser.parse_args()
    paths = rewrap.sources()
    if args.paths:
        named = [os.path.abspath(p) for p in args.paths]
        paths = [p for p in paths if any(p == n or p.startswith(n + os.sep) for n in named)]
    for path in paths:
        if fix(path):
            print(os.path.relpath(path, tools.ROOT))
    return 0


if __name__ == "__main__":
    sys.exit(main())
