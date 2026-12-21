#!/usr/bin/env python3
"""Rewraps comment paragraphs so that lines break where they reach the line limit, as lint's comment-wrap check
requires, and aligns the comments beside runs of code, as its comment-align check requires (tools/style/rewrap.py).
Generated files are left alone, and so is a file that is not C, C++, Objective-C or Slang, whose `//` may be a URL's.

Usage: python3 -m tools.lint.rewrap [path...]
"""

import argparse
import glob
import os
import sys

import tools
from tools.style import rewrap
from tools.style import source


def sources():
    """Returns every hand-written C, C++, Objective-C and Slang file that lint reads."""
    patterns = ["lib/**/*.[ch]", "lib/**/*.cpp", "lib/**/*.mm", "lib/**/*.slang", "examples/**/*.[ch]",
                "examples/**/*.cpp", "examples/**/*.mm", "examples/**/*.slang", "apps/**/*.[ch]", "apps/**/*.cpp",
                "apps/**/*.mm", "tools/**/*.[ch]", "tools/**/*.cpp", "tools/**/*.mm", "compare/**/*.[ch]",
                "compare/**/*.cpp", "compare/**/*.mm"]
    return sorted({p for pattern in patterns for p in glob.glob(os.path.join(tools.ROOT, pattern), recursive=True)})


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("paths", nargs="*", help="files to rewrap; every source lint reads by default")
    paths = [os.path.abspath(p) for p in parser.parse_args().paths] or sources()
    for path in paths:
        if not path.endswith(rewrap.EXTENSIONS):
            print("%s: not C, C++, Objective-C or Slang, left alone" % os.path.relpath(path, tools.ROOT),
                  file=sys.stderr)
            continue
        with open(path, encoding="utf-8") as f:
            text = f.read()
        if source.is_generated(text):
            continue
        wrapped = rewrap.rewrap(rewrap.align(text))
        if wrapped != text:
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write(wrapped)
            print(os.path.relpath(path, tools.ROOT))
    return 0


if __name__ == "__main__":
    sys.exit(main())
