#!/usr/bin/env python3
"""Decodes SerenityOS's JBIG2 test files with lib/image, each beside the image that it codes.

The corpus is the `serenity_jbig2` checkout. Each of its bitmap files codes one image, bmp/bitmap.bmp, with a kind of
segment, a coding or an option of T.88: generic regions of each template, with adaptive pixels and typical prediction,
coded arithmetically and with MMR; refinements; symbol dictionaries and text regions, with Huffman tables standard and
custom, refinements and aggregates; pattern dictionaries and halftone regions; stripes, pages of unknown height, and
the random-access organization. A decode passes if it is the image exactly. The file of T.88's Annex H has no image
beside it, and passes if it decodes. The comparison is tools/suite/decode_compare.py's.
"""

import os
import sys

from tools.suite import corpus
from tools.suite import decode_compare

ROOT = os.path.join(corpus.ROOT, "third_party", "serenity-jbig2", "Tests", "LibGfx", "test-inputs")
FILES = os.path.join(ROOT, "jbig2")
IMAGE = os.path.join(ROOT, "bmp", "bitmap.bmp")


def parts():
    """Returns the suite's one part, with its cases."""
    if not os.path.isdir(FILES):
        return []
    names = sorted(name for name in os.listdir(FILES) if name.endswith(".jbig2"))
    return [("jbig2", [decode_compare.Case(name, os.path.join(FILES, name),
                                           [IMAGE] if name.startswith("bitmap") else [])
                       for name in names])]


if __name__ == "__main__":
    sys.exit(decode_compare.run("jbig2", parts(), "serenity_jbig2"))
