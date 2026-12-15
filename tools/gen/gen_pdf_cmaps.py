#!/usr/bin/env python3
"""Generates PDF's predefined CMaps (ISO 32000-2, 9.7.5.2, Table 116) from Adobe's cmap-resources
(third_party/cmap-resources), and the CMaps from the CIDs of the CJK character collections to Unicode (9.10.2) from
Adobe's mapping-resources-pdf (third_party/mapping-resources-pdf):

  lib/pdf/src/pdf_cmap_data.h, lib/pdf/src/pdf_cmap_data.cpp

A CMap is read whole when a font names it, into the ranges that lib/pdf looks codes up in, so each is stored as a stream
of its ranges in order, each number in LEB128 and each range as its distance from the one before: the gap from the end
of the last range, its size, and how far its first value is from the value that would continue the last range, which
is zero for most ranges. Many CMaps differ from another in a few codes: a vertical CMap from its horizontal one, a CMap
of UTF-16 from its CMap of UCS-2, a CMap of proportional Latin from its CMap of half-width Latin. So a CMap may be
stored as the codes whose CIDs differ from those of another CMap of its collection, its base, which is read first. The
generator chooses the base that takes the fewest bytes, or none, and fails unless each CMap reads back as its file and
the files that it uses (usecmap) define it. Identity-H and Identity-V are not stored: they are a rule.

The stream of a CMap: its whole codespace and its whole notdef ranges, with those of the CMaps that it uses, and its CID
ranges, over its base's: codespace ranges, CID ranges, then notdef ranges. Each list is its count, then for each
length of code in it, ascending, the length and the count of its ranges, then the ranges of that length sorted by their
first code. A codespace range is its first and last codes. A CID range or notdef range is the gap, the size less one,
and the zigzag difference of its CID from the last range's last CID plus one.

The stream of a collection's CMap to Unicode: the count of its ranges, sorted by their first CID, then each range as
the gap, the size less one, and the number of code points of each CID's text. A text of one code point is the zigzag
difference from the last range's last code point plus one, and the later CIDs of the range increment it; a longer text,
which only single CIDs have, is its code points.
"""

import argparse
import os
import re

from tools.gen import gen_common
from tools.gen.gen_common import c_string, namespaced, table, write
from tools.gen.perfect_hash import PerfectHash

SOURCES = ("https://github.com/adobe-type-tools/cmap-resources",
           "https://github.com/adobe-type-tools/mapping-resources-pdf")

# The predefined CMaps of Table 116, by the character collection whose directory holds them, without Identity-H and
# Identity-V.
PREDEFINED = {
    "Adobe-GB1-6": ("GB-EUC-H", "GB-EUC-V", "GBpc-EUC-H", "GBpc-EUC-V", "GBK-EUC-H", "GBK-EUC-V", "GBKp-EUC-H",
                    "GBKp-EUC-V", "GBK2K-H", "GBK2K-V", "UniGB-UCS2-H", "UniGB-UCS2-V", "UniGB-UTF16-H",
                    "UniGB-UTF16-V"),
    "Adobe-CNS1-7": ("B5pc-H", "B5pc-V", "HKscs-B5-H", "HKscs-B5-V", "ETen-B5-H", "ETen-B5-V", "ETenms-B5-H",
                     "ETenms-B5-V", "CNS-EUC-H", "CNS-EUC-V", "UniCNS-UCS2-H", "UniCNS-UCS2-V", "UniCNS-UTF16-H",
                     "UniCNS-UTF16-V"),
    "Adobe-Japan1-7": ("83pv-RKSJ-H", "90ms-RKSJ-H", "90ms-RKSJ-V", "90msp-RKSJ-H", "90msp-RKSJ-V", "90pv-RKSJ-H",
                       "Add-RKSJ-H", "Add-RKSJ-V", "EUC-H", "EUC-V", "Ext-RKSJ-H", "Ext-RKSJ-V", "H", "V",
                       "UniJIS-UCS2-H", "UniJIS-UCS2-V", "UniJIS-UCS2-HW-H", "UniJIS-UCS2-HW-V", "UniJIS-UTF16-H",
                       "UniJIS-UTF16-V"),
    "Adobe-Korea1-2": ("KSC-EUC-H", "KSC-EUC-V", "KSCms-UHC-H", "KSCms-UHC-V", "KSCms-UHC-HW-H", "KSCms-UHC-HW-V",
                       "KSCpc-EUC-H", "UniKS-UCS2-H", "UniKS-UCS2-V", "UniKS-UTF16-H", "UniKS-UTF16-V"),
}

# The character collections whose CIDs map to Unicode (9.10.2), as their CMaps to Unicode are named
# (<registry>-<ordering>-UCS2), in the order of PdfCMapCollection.
COLLECTIONS = ("GB1", "CNS1", "Japan1", "Korea1", "KR")

# The horizontal and vertical CMaps of UTF-16 of each collection that has them, whose differences are its vertical
# forms: the CIDs of the glyphs that a character takes in vertical writing.
UNICODE_CMAPS = {"GB1": "UniGB-UTF16", "CNS1": "UniCNS-UTF16", "Japan1": "UniJIS-UTF16", "Korea1": "UniKS-UTF16"}

TOKEN = re.compile(rb"<([0-9A-Fa-f\s]*)>|/([^\s/<>\[\](){}%]+)|\(([^)]*)\)|(-?\d+)\b|([A-Za-z][A-Za-z0-9]*)|%[^\r\n]*")


class CMap:
    """A CMap as its file defines it: its codespace, CID and notdef ranges, (bytes, low, high[, value]), its text
    ranges (bytes, low, high, texts) where a range of one text increments its last code point, the CMap that it uses,
    its writing mode and its character collection."""

    def __init__(self, name):
        self.name = name
        self.codespaces = []
        self.cids = []
        self.notdefs = []
        self.texts = []
        self.parent = None
        self.vertical = False
        self.registry = ""
        self.ordering = ""


def utf16(data):
    """Returns the code points of the UTF-16BE bytes."""
    return [ord(c) for c in data.decode("utf-16-be")]


def parse(path, name):
    """Reads the CMap file at `path`."""
    cmap = CMap(name)
    operands = []
    for match in TOKEN.finditer(open(path, "rb").read()):
        hexits, literal, string, number, keyword = match.groups()
        if hexits is not None:
            data = bytes.fromhex(re.sub(rb"\s", b"", hexits).decode())
            operands.append(data)
        elif literal is not None:
            operands.append(("name", literal.decode()))
        elif string is not None:
            operands.append(("string", string.decode("latin-1")))
        elif number is not None:
            operands.append(int(number))
        elif keyword is not None:
            word = keyword.decode()
            if word == "endcodespacerange":
                for low, high in zip(operands[0::2], operands[1::2]):
                    cmap.codespaces.append((len(low), int.from_bytes(low, "big"), int.from_bytes(high, "big")))
            elif word in ("endcidrange", "endnotdefrange"):
                out = cmap.cids if word == "endcidrange" else cmap.notdefs
                for low, high, value in zip(operands[0::3], operands[1::3], operands[2::3]):
                    out.append((len(low), int.from_bytes(low, "big"), int.from_bytes(high, "big"), value))
            elif word in ("endcidchar", "endnotdefchar"):
                out = cmap.cids if word == "endcidchar" else cmap.notdefs
                for code, value in zip(operands[0::2], operands[1::2]):
                    at = int.from_bytes(code, "big")
                    out.append((len(code), at, at, value))
            elif word == "endbfchar":
                for code, text in zip(operands[0::2], operands[1::2]):
                    at = int.from_bytes(code, "big")
                    cmap.texts.append((len(code), at, at, [utf16(text)]))
            elif word == "endbfrange":
                for low, high, text in zip(operands[0::3], operands[1::3], operands[2::3]):
                    if not isinstance(text, bytes):
                        raise SystemExit("%s: a bfrange of an array of texts" % path)
                    cmap.texts.append((len(low), int.from_bytes(low, "big"), int.from_bytes(high, "big"),
                                       [utf16(text)]))
            elif word == "usecmap":
                cmap.parent = operands[-1][1]
            elif word == "def" and len(operands) >= 2 and isinstance(operands[-2], tuple):
                key, value = operands[-2][1], operands[-1]
                if key == "WMode":
                    cmap.vertical = value == 1
                elif key == "Registry":
                    cmap.registry = value[1]
                elif key == "Ordering":
                    cmap.ordering = value[1]
            operands = []
    return cmap


def expanded(ranges):
    """Returns the values of the codes of `ranges`, (bytes, low, high, value), by (bytes, code). Of ranges that overlap,
    the later wins, as it does in a CMap file."""
    out = {}
    for length, low, high, value in ranges:
        for code in range(low, high + 1):
            out[(length, code)] = value + code - low
    return out


def coalesced(values):
    """Returns the ranges, (bytes, low, high, value), sorted, of `values` by (bytes, code): each run of codes of one
    length whose values are consecutive."""
    out = []
    for (length, code), value in sorted(values.items()):
        if out and out[-1][0] == length and out[-1][2] + 1 == code and out[-1][3] + code - out[-1][1] == value:
            out[-1] = (length, out[-1][1], code, out[-1][3])
        else:
            out.append((length, code, code, value))
    return out


class Stored:
    """A CMap as it is stored: its whole codespace and notdef ranges, the CMap that it is based on, if any, and the CIDs
    of the codes that differ from that CMap's, or all of them."""

    def __init__(self, cmap, resolved, base, cids):
        self.cmap = cmap
        self.codespaces = resolved.codespaces
        self.notdefs = resolved.notdefs
        self.base = base
        self.cids = cids


class Resolved:
    """A CMap with the CMaps that it uses read into it: its codespace, its notdef ranges, and the CID of each code."""

    def __init__(self, cmap, cmaps, memo):
        parent = resolve(cmap.parent, cmaps, memo) if cmap.parent else None
        # A CMap's codespace and notdef ranges add to those of the CMap that it uses (usecmap).
        self.codespaces = sorted(set(cmap.codespaces) | set(parent.codespaces if parent else ()))
        self.notdefs = (parent.notdefs if parent else []) + cmap.notdefs
        self.cids = dict(parent.cids) if parent else {}
        self.cids.update(expanded(cmap.cids))
        self.notdef = expanded(self.notdefs)

    def cid(self, key):
        """The CID that a code reads as: its own, or its notdef CID, or 0."""
        return self.cids[key] if key in self.cids else self.notdef.get(key, 0)


def resolve(name, cmaps, memo):
    if name not in memo:
        memo[name] = Resolved(cmaps[name], cmaps, memo)
    return memo[name]


def read_back(stored, by_name):
    """Returns the CIDs of the codes of a stored CMap as lib/pdf reads them: its base's, then its own over them."""
    cids = read_back(by_name[stored.base], by_name) if stored.base else {}
    return {**cids, **expanded(stored.cids)}


def stored_cmaps(order, cmaps):
    """Returns each CMap of `order` as it is stored, based on the earlier CMap of its collection and writing mode that
    takes the fewest bytes to differ from, or on none if that takes fewer. Fails unless each reads back as its file
    defines it."""
    memo = {}
    out = {}
    for i, name in enumerate(order):
        resolved = resolve(name, cmaps, memo)
        best = (len(encoded_ranges(coalesced(resolved.cids), True)), None, coalesced(resolved.cids))
        for other in order[:i]:
            if cmaps[other].ordering != cmaps[name].ordering:
                continue
            base = read_back(out[other], out)
            changed = {key: resolved.cid(key) for key in set(base) | set(resolved.cids)
                       if resolved.cid(key) != base.get(key, resolved.notdef.get(key, 0))}
            ranges = coalesced(changed)
            size = len(encoded_ranges(ranges, True))
            if size < best[0]:
                best = (size, other, ranges)
        out[name] = Stored(cmaps[name], resolved, best[1], best[2])
        got = read_back(out[name], out)
        notdef = expanded(out[name].notdefs)
        for key in set(got) | set(resolved.cids):
            if got.get(key, notdef.get(key, 0)) != resolved.cid(key):
                raise SystemExit("%s: the code %x reads back as another CID" % (name, key[1]))
    return out


def leb128(value):
    out = []
    while True:
        byte = value & 0x7f
        value >>= 7
        if not value:
            return out + [byte]
        out.append(byte | 0x80)


def zigzag(value):
    return value * 2 if value >= 0 else -value * 2 - 1


def encoded_ranges(ranges, values):
    """Returns the bytes of a list of ranges: (bytes, low, high[, value]), sorted, as the module's docstring says."""
    out = leb128(len(ranges))
    lengths = sorted({r[0] for r in ranges})
    for length in lengths:
        group = [r for r in ranges if r[0] == length]
        out += leb128(length) + leb128(len(group))
        next_code = 0
        next_value = 0
        for r in group:
            out += leb128(r[1] - next_code) + leb128(r[2] - r[1])
            next_code = r[2] + 1
            if values:
                out += leb128(zigzag(r[3] - next_value))
                next_value = r[3] + r[2] - r[1] + 1
    return out


def encoded_cmap(stored):
    out = leb128(len(stored.codespaces))
    for length in sorted({c[0] for c in stored.codespaces}):
        group = sorted(c for c in stored.codespaces if c[0] == length)
        out += leb128(length) + leb128(len(group))
        for _, low, high in group:
            out += leb128(low) + leb128(high)
    out += encoded_ranges(stored.cids, True)
    out += encoded_ranges(coalesced(expanded(stored.notdefs)), True)
    return out


def encoded_texts(cmap):
    """Returns the bytes of a CMap from CIDs to Unicode, as the module's docstring says."""
    ranges = sorted((r[0], r[1], r[2], r[3][0]) for r in cmap.texts)
    for a, b in zip(ranges, ranges[1:]):
        if b[1] <= a[2]:
            raise SystemExit("%s: ranges overlap at %x" % (cmap.name, b[1]))
    if any(r[0] != 2 for r in ranges):
        raise SystemExit("%s: a CID of other than two bytes" % cmap.name)
    out = leb128(len(ranges))
    next_cid = 0
    next_point = 0
    for _, low, high, text in ranges:
        if len(text) > 1 and high != low:
            raise SystemExit("%s: a range of texts of more than one code point" % cmap.name)
        out += leb128(low - next_cid) + leb128(high - low) + leb128(len(text))
        next_cid = high + 1
        if len(text) == 1:
            out += leb128(zigzag(text[0] - next_point))
            next_point = text[0] + high - low + 1
        else:
            for point in text:
                out += leb128(point)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cmaps", default=os.path.join(gen_common.ROOT, "third_party", "cmap-resources"))
    ap.add_argument("--unicode", default=os.path.join(gen_common.ROOT, "third_party", "mapping-resources-pdf",
                                                      "pdf2unicode"))
    ap.add_argument("--out", default=os.path.join(gen_common.ROOT, "lib"))
    args = ap.parse_args()

    # The CMaps of Table 116, and those that they use, which reading them back reads.
    cmaps = {}
    directory_of = {}
    for directory, names in PREDEFINED.items():
        for name in names:
            directory_of[name] = directory
    todo = list(directory_of)
    while todo:
        name = todo.pop(0)
        if name in cmaps:
            continue
        path = os.path.join(args.cmaps, directory_of[name], "CMap", name)
        cmaps[name] = parse(path, name)
        parent = cmaps[name].parent
        if parent is not None and parent not in cmaps:
            directory_of[parent] = directory_of[name]
            todo.append(parent)
    for cmap in cmaps.values():
        if cmap.registry != "Adobe" or cmap.ordering not in COLLECTIONS:
            raise SystemExit("%s: of the collection %s-%s" % (cmap.name, cmap.registry, cmap.ordering))
        if cmap.texts:
            raise SystemExit("%s: maps codes to text" % cmap.name)

    # Table 116's CMaps, in its order, which is the lookup's.
    named = [name for names in PREDEFINED.values() for name in names]
    index = {name: i for i, name in enumerate(named)}
    data = []
    rows = []
    stored = stored_cmaps(named, cmaps)
    for name in named:
        cmap = cmaps[name]
        stream = encoded_cmap(stored[name])
        rows.append("{%d, %d, %s, %d, %s}" % (
            len(data), len(stream), index[stored[name].base] if stored[name].base else -1,
            COLLECTIONS.index(cmap.ordering), "true" if cmap.vertical else "false"))
        data += stream

    memo = {}
    forms = []
    form_rows = []
    for ordering in COLLECTIONS:
        cids = set()
        if ordering in UNICODE_CMAPS:
            horizontal = resolve(UNICODE_CMAPS[ordering] + "-H", cmaps, memo)
            vertical = resolve(UNICODE_CMAPS[ordering] + "-V", cmaps, memo)
            cids = {cid for key, cid in vertical.cids.items() if horizontal.cids.get(key) != cid}
        ranges = coalesced({(0, cid): cid for cid in cids})
        form_rows.append("{%d, %d}" % (len(forms), len(ranges)))
        forms += ["{%d, %d}" % (low, high) for _, low, high, _ in ranges]

    texts = []
    text_rows = []
    for ordering in COLLECTIONS:
        name = "Adobe-%s-UCS2" % ordering
        cmap = parse(os.path.join(args.unicode, name), name)
        stream = encoded_texts(cmap)
        text_rows.append("{%d, %d}" % (len(texts), len(stream)))
        texts += stream

    # Each file carries Adobe's notice, as the BSD-3-Clause License of each repository requires.
    banner = gen_common.banner(__file__, "Adobe's cmap-resources and mapping-resources-pdf", *SOURCES)
    banner += ("//\n// Copyright 1990-2023 Adobe. All rights reserved. Used under the BSD 3-Clause License, as "
               "THIRD_PARTY_NOTICES.md\n// gives it.\n")
    base = os.path.join(args.out, "pdf", "src", "pdf_cmap_data")
    head = [banner, "\n// PDF's predefined CMaps and the CMaps of the CJK character collections to Unicode\n",
            "\n#pragma once\n", '\n#include "pr/base.h"\n#include "pr/byte_view.h"\n#include "pr/string_view.h"\n']
    body = ["\n// The CJK character collections whose CIDs map to Unicode (ISO 32000-2, 9.10.2), each of the registry "
            "Adobe.\nenum {\n"]
    body += ["    PdfCMapCollection_%s,\n" % ordering for ordering in COLLECTIONS]
    body += ["    PdfCMapCollection_Count,\n};\ntypedef uint8_t PdfCMapCollection;\n",
             "\n// A predefined CMap: the stream of its ranges, which tools/gen/gen_pdf_cmaps.py describes, the CMap "
             "that they are read\n// over, and its writing mode and character collection.\n"
             "struct PdfCMapData {\n"
             "    PrByteView ranges;\n"
             "    int32_t base;                       // the index of the CMap that its CID ranges are read over, or -1\n"
             "    PdfCMapCollection collection;\n"
             "    bool vertical;\n"
             "};\n",
             "\n// Returns the index of the predefined CMap of the name (Table 116), other than Identity-H and "
             "Identity-V, or -1.\n"
             "int32_t pdfCMapDataFind(PrStringView name);\n",
             "\n// Returns the predefined CMap at the index, as pdfCMapDataFind and PdfCMapData::base give it.\n"
             "PdfCMapData pdfCMapDataAt(int32_t index);\n",
             "\n// Returns the collection of the ordering, of the registry Adobe, or PdfCMapCollection_Count.\n"
             "PdfCMapCollection pdfCMapCollectionFind(PrStringView ordering);\n",
             "\n// Returns the ordering of the collection, of the registry Adobe.\n"
             "PrStringView pdfCMapCollectionOrdering(PdfCMapCollection collection);\n",
             "\n// Returns true if the CID of the collection is a vertical form: the glyph that a character takes in vertical "
             "writing, which\n// its vertical CMaps map it to and its horizontal CMaps do not.\n"
             "bool pdfCMapCollectionVerticalForm(PdfCMapCollection collection, uint32_t cid);\n",
             "\n// Returns the stream of the collection's CMap from CIDs to Unicode (<registry>-<ordering>-UCS2), which "
             "tools/gen/gen_pdf_cmaps.py\n// describes.\n"
             "PrByteView pdfCMapCollectionUnicode(PdfCMapCollection collection);\n"]
    write(base + ".h", namespaced(head, body))

    names = PerfectHash("kName", named, lower=False)
    collections = PerfectHash("kCollection", list(COLLECTIONS), lower=False)
    head = [banner, '\n#include "pdf/src/pdf_cmap_data.h"\n', '\n#include "pr/perfect_hash.h"\n']
    body = ["\nnamespace {\n",
            "\n// A predefined CMap: where its stream is in kRanges, its base's index or -1, and its collection and "
            "writing mode.\nstruct Row {\n    uint32_t at;\n    uint32_t size;\n    int16_t base;\n"
            "    uint8_t collection;\n    bool vertical;\n};\n",
            "\n// Where a collection's stream is in kTextRanges, or its vertical forms in kForms.\nstruct Span {\n    uint32_t at;\n    uint32_t size;\n};\n",
            names.tables(), collections.tables(),
            table("constexpr Row kCMaps[%d]" % len(rows), rows, 4),
            table("constexpr uint8_t kRanges[%d]" % len(data), ["0x%02x" % b for b in data], 16),
            table("constexpr Span kTexts[%d]" % len(text_rows), text_rows, 1),
            table("constexpr uint8_t kTextRanges[%d]" % len(texts), ["0x%02x" % b for b in texts], 16),
            "\n// A range of CIDs.\nstruct Range {\n    uint16_t low;\n    uint16_t high;\n};\n",
            "\n// The vertical forms of each collection, as ranges of CIDs.\n",
            table("constexpr Span kFormSpans[%d]" % len(form_rows), form_rows, 1),
            table("constexpr Range kForms[%d]" % len(forms), forms, 8),
            "\n} // namespace\n",
            "\nint32_t pdfCMapDataFind(PrStringView name) {\n", names.lookup("name", "index"),
            "    return %s ? int32_t(index) : -1;\n}\n" % names.confirm("name", names.name("index")),
            "\nPdfCMapData pdfCMapDataAt(int32_t index) {\n"
            "    const Row& row = kCMaps[index];\n"
            "    return PdfCMapData{\n"
            "        .ranges = PrByteView{kRanges + row.at, row.size},\n"
            "        .base = row.base,\n"
            "        .collection = row.collection,\n"
            "        .vertical = row.vertical,\n"
            "    };\n}\n",
            "\nPdfCMapCollection pdfCMapCollectionFind(PrStringView ordering) {\n",
            collections.lookup("ordering", "index"),
            "    return %s ? PdfCMapCollection(index) : PdfCMapCollection_Count;\n}\n"
            % collections.confirm("ordering", collections.name("index")),
            "\nPrStringView pdfCMapCollectionOrdering(PdfCMapCollection collection) {\n"
            "    return %s;\n}\n" % collections.name("collection"),
            "\nbool pdfCMapCollectionVerticalForm(PdfCMapCollection collection, uint32_t cid) {\n"
            "    const Span& span = kFormSpans[collection];\n"
            "    uint32_t low = span.at;\n"
            "    uint32_t high = span.at + span.size;\n"
            "    while (low < high) {\n"
            "        uint32_t middle = (low + high) / 2;\n"
            "        if (kForms[middle].high < cid)\n"
            "            low = middle + 1;\n"
            "        else\n"
            "            high = middle;\n"
            "    }\n"
            "    return low < span.at + span.size && kForms[low].low <= cid;\n}\n",
            "\nPrByteView pdfCMapCollectionUnicode(PdfCMapCollection collection) {\n"
            "    const Span& span = kTexts[collection];\n"
            "    return PrByteView{kTextRanges + span.at, span.size};\n}\n"]
    write(base + ".cpp", namespaced(head, body))
    print("%d CMaps, %d bytes of ranges; %d collections, %d bytes of texts, %d ranges of vertical forms"
          % (len(named), len(data), len(COLLECTIONS), len(texts), len(forms)))


if __name__ == "__main__":
    main()
