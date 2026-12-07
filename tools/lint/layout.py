#!/usr/bin/env python3
"""Lays out C, C++ and Objective-C code as lint's layout checks require (tools/style/layout.py): four spaces a level,
each line that continues another one level past it, and lines that reach toward the column limit before they break.
Generated files are left alone: their generators lay them out.

Usage: python3 -m tools.lint.layout [path...]
"""

import argparse
import os
import sys

import tools
from tools.lint import rewrap
from tools.style import layout
from tools.style import source

# The files whose code lint lays out.
CODE_EXTENSIONS = (".c", ".cpp", ".h", ".mm", ".m")


def fix(path):
    """Lays out `path`, and returns true if the file changed."""
    if not path.endswith(CODE_EXTENSIONS):
        return False
    with open(path, encoding="utf-8") as f:
        text = f.read()
    if source.is_generated(text):
        return False
    result = layout.laid_out_text(text)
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
