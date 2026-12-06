#!/usr/bin/env python3
"""Runs lib/intl's collator against CLDR's conformance files of its root collation, CollationTest_CLDR_NON_IGNORABLE
and CollationTest_CLDR_SHIFTED (UTS #35, "Root Collation").

Each line of a file is a string that orders after the line before it, or with it and then by its code points. The
intl_collation harness compares each with the line before it at the identical strength, with variable characters
weighed as the part's name says, and answers with the lines that order before the line above them, as
tools/suite/unicode.py reads them. A case's key is <file>:<index>, its index the line's among the file's strings.
"""

import os
import sys

from tools.suite import corpus
from tools.suite import unicode

PARTS = ("CollationTest_CLDR_NON_IGNORABLE", "CollationTest_CLDR_SHIFTED")


def main():
    tests = os.path.join(corpus.ROOT, "third_party", "cldr", "common", "uca")
    return unicode.run("intl-collation", "intl_collation", tests, PARTS, "cldr")


if __name__ == "__main__":
    sys.exit(main())
