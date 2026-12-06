#!/usr/bin/env python3
"""Runs lib/intl's collator against ICU's order of the words of every collation of CLDR's collation data, as the intl
comparison recorded it (./dev.sh compare intl, compare/intl.py).

A part of the suite is a collation that ICU's data also has: a locale's standard order, as <tag>; its order of
searching, as <tag>-search; and its other collations, as <tag>-u-co-<type>. Its words are the strings that its rules
name, a sample of them where they are many, in both cases, before and after a letter, and in pairs, among the letters
of the Latin alphabet. The record holds them as ICU sorts them, and each word after the first is a case, keyed
<part>:<index>, that agrees where lib/intl orders it after the word before it as ICU does, or with it. The
intl_tailoring harness reads the sorted words of a part from its file of the record, and answers as
tools/suite/unicode.py reads it.
"""

import os
import sys

from tools.fetch import checkouts
from tools.suite import corpus
from tools.suite import unicode

# The record: a file of each part, <part>.txt, and the stamp, the commit of the CLDR whose collations it holds.
RECORD = os.path.join(corpus.ROOT, "third_party", "intl-references", "tailorings")
STAMP = "cldr-commit"


def recorded():
    """Returns true if the record holds the collations of the CLDR that the build reads."""
    try:
        with open(os.path.join(RECORD, STAMP), encoding="utf-8") as f:
            return f.read().strip() == checkouts.CLDR_COMMIT
    except OSError:
        return False


def main():
    if not recorded():
        sys.exit("ICU's order of CLDR's collations is not recorded for this CLDR; ./dev.sh compare intl records it")
    parts = sorted(name[:-len(".txt")] for name in os.listdir(RECORD) if name.endswith(".txt"))
    return unicode.run("intl-tailorings", "intl_tailoring", RECORD, parts, "cldr")


if __name__ == "__main__":
    sys.exit(main())
