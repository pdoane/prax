#!/usr/bin/env python3
"""Generates the glyph lists that lib/font maps glyph names to code points by, from the Adobe Glyph List and the list of
ITC Zapf Dingbats (adobe-type-tools/agl-aglfn, third_party/agl):

  lib/font/src/font_glyph_list.h, lib/font/src/font_glyph_list.cpp

Each list is its names sorted by their bytes, which a lookup searches, beside the code points of each.
"""

import argparse
import os

from tools.gen import gen_common
from tools.gen.gen_common import c_string, namespaced, table, write

SOURCE = "https://github.com/adobe-type-tools/agl-aglfn"


def read_list(path):
    """Returns the entries of a glyph list file: (name, code points), sorted by the name's bytes. A line is a name and
    the hexadecimal code points that it maps to, after a semicolon."""
    entries = {}
    for line in open(path, encoding="utf-8"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        name, values = line.split(";")
        entries[name] = [int(v, 16) for v in values.split()]
    return sorted(entries.items(), key=lambda item: item[0].encode("ascii"))


def emit_list(ident, entries):
    """Returns the tables of one list: its names, its code points and its entries."""
    names = ""
    code_points = []
    rows = []
    for name, values in entries:
        rows.append("{%d, %d, %d, %d}" % (len(names), len(code_points), len(name), len(values)))
        names += name
        code_points += values
    out = ["\nconstexpr char k%sNames[] =\n" % ident]
    for at in range(0, len(names), 100):
        out.append("    %s\n" % c_string(names[at:at + 100]))
    out.append(";\n")
    out.append(table("constexpr uint32_t k%sCodePoints[]" % ident, ["0x%04x" % v for v in code_points], 10))
    out.append(table("constexpr Entry k%sEntries[]" % ident, rows, 4))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--agl", default=os.path.join(gen_common.ROOT, "third_party", "agl"))
    ap.add_argument("--out", default=os.path.join(gen_common.ROOT, "lib"))
    args = ap.parse_args()
    banner = gen_common.banner(__file__, "glyphlist.txt and zapfdingbats.txt", SOURCE)
    agl = read_list(os.path.join(args.agl, "glyphlist.txt"))
    dingbats = read_list(os.path.join(args.agl, "zapfdingbats.txt"))
    most = max(len(values) for _, values in agl + dingbats)
    base = os.path.join(args.out, "font", "src", "font_glyph_list")

    head = [banner, "\n// The glyph lists that map glyph names to the code points that they stand for\n",
            "\n#pragma once\n", '\n#include "pr/base.h"\n#include "pr/string_view.h"\n']
    body = ["\n// The lists.\n"
            "enum {\n"
            "    FontGlyphList_Agl,                  // the Adobe Glyph List, for every font's names\n"
            "    FontGlyphList_ZapfDingbats,         // the names of ITC Zapf Dingbats, for that font alone\n"
            "};\n"
            "typedef uint8_t FontGlyphList;\n",
            "\n// The most code points that a name of a list maps to.\n"
            "constexpr uint32_t kFontGlyphListMaxCodePoints = %d;\n" % most,
            "\n// Writes to `out` the code points that the list maps `name` to, and returns how many. Returns zero if the "
            "list does\n// not name it.\n"
            "uint32_t fontGlyphListCodePoints(FontGlyphList list, PrStringView name,\n"
            "    uint32_t out[PR_NONNULL kFontGlyphListMaxCodePoints]);\n"]
    write(base + ".h", namespaced(head, body))

    head = [banner, '\n#include "font/src/font_glyph_list.h"\n', '\n#include "pr/count_of.h"\n#include "pr/mem.h"\n']
    body = ["\nnamespace {\n",
            "\n// An entry of a list: where its name starts and its code points start in the list's tables, and how "
            "many of each.\nstruct Entry {\n    uint32_t name;\n    uint16_t codePoints;\n    uint8_t nameSize;\n"
            "    uint8_t codePointCount;\n};\n"]
    body += emit_list("Agl", agl)
    body += emit_list("Dingbats", dingbats)
    body.append(
        "\n// Returns the order of `name` against the name of `entry`, by their bytes.\n"
        "int32_t compare(PrStringView name, const char* names, const Entry& entry) {\n"
        "    uint32_t size = name.size < entry.nameSize ? uint32_t(name.size) : entry.nameSize;\n"
        "    int32_t order = prMemCompare(name.data, names + entry.name, size);\n"
        "    if (order != 0)\n        return order;\n"
        "    return name.size < entry.nameSize ? -1 : name.size > entry.nameSize ? 1 : 0;\n}\n"
        "\nuint32_t find(PrStringView name, const char* names, const uint32_t* codePoints, const Entry* entries, "
        "uint32_t count,\n        uint32_t* out) {\n"
        "    uint32_t low = 0;\n    uint32_t high = count;\n"
        "    while (low < high) {\n        uint32_t middle = (low + high) / 2;\n"
        "        int32_t order = compare(name, names, entries[middle]);\n"
        "        if (order == 0) {\n            const Entry& entry = entries[middle];\n"
        "            for (uint32_t i = 0; i < entry.codePointCount; ++i)\n"
        "                out[i] = codePoints[entry.codePoints + i];\n"
        "            return entry.codePointCount;\n        }\n"
        "        if (order < 0)\n            high = middle;\n        else\n            low = middle + 1;\n    }\n"
        "    return 0;\n}\n"
        "\n} // namespace\n"
        "\nuint32_t fontGlyphListCodePoints(FontGlyphList list, PrStringView name,\n"
        "        uint32_t out[PR_NONNULL kFontGlyphListMaxCodePoints]) {\n"
        "    if (list == FontGlyphList_ZapfDingbats)\n"
        "        return find(name, kDingbatsNames, kDingbatsCodePoints, kDingbatsEntries, "
        "uint32_t(countOf(kDingbatsEntries)), out);\n"
        "    return find(name, kAglNames, kAglCodePoints, kAglEntries, uint32_t(countOf(kAglEntries)), out);\n}\n")
    write(base + ".cpp", namespaced(head, body))
    print("%d names of the Adobe Glyph List, %d of ITC Zapf Dingbats" % (len(agl), len(dingbats)))


if __name__ == "__main__":
    main()
