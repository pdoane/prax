#!/usr/bin/env python3
"""Generates the metrics of PDF's standard 14 fonts (ISO 32000-2, 9.6.2.2) from Adobe's Core 14 AFM files
(third_party/core14-afm, Adobe's archive of them), which a font that does not embed its program and gives no widths is
measured by:

  lib/pdf/src/pdf_standard_fonts.h, lib/pdf/src/pdf_standard_fonts.cpp

Each font is its descriptor's values, its glyphs' widths sorted by name, and its built-in encoding.
"""

import argparse
import html
import os
import re

from tools.gen import gen_common
from tools.gen.gen_common import c_string, namespaced, table, write

SOURCE = "https://download.macromedia.com/pub/developer/opentype/tech-notes/Core14_AFMs.zip"

FONTS = ("Courier", "Courier-Bold", "Courier-BoldOblique", "Courier-Oblique", "Helvetica", "Helvetica-Bold",
         "Helvetica-BoldOblique", "Helvetica-Oblique", "Symbol", "Times-Bold", "Times-BoldItalic", "Times-Italic",
         "Times-Roman", "ZapfDingbats")

# The flags of a font descriptor (Table 121).
FIXED_PITCH = 1 << 0
SERIF = 1 << 1
SYMBOLIC = 1 << 2
NONSYMBOLIC = 1 << 5
ITALIC = 1 << 6


def read_afm(path):
    """Returns the global values of an AFM file and its character metrics: (code, name, width) in file order."""
    values = {}
    glyphs = []
    for line in open(path, encoding="latin-1"):
        line = line.strip()
        if line.startswith("C "):
            fields = {}
            for part in line.split(";"):
                words = part.split()
                if words:
                    fields[words[0]] = words[1:]
            glyphs.append((int(fields["C"][0]), fields["N"][0], int(float(fields["WX"][0]))))
        elif line and not line.startswith("Comment"):
            words = line.split(None, 1)
            values[words[0]] = words[1] if len(words) > 1 else ""
    return values, glyphs


def must_read(path):
    """Returns the paragraph of MustRead.html, the terms under which the AFM files are used, as text."""
    text = open(path, encoding="latin-1").read()
    match = re.search(r"This file and the 14 [^<]*", text)
    if not match:
        raise SystemExit("%s: no paragraph of terms" % path)
    return html.unescape(" ".join(match.group(0).split()))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--afm", default=os.path.join(gen_common.ROOT, "third_party", "core14-afm"))
    ap.add_argument("--out", default=os.path.join(gen_common.ROOT, "lib"))
    args = ap.parse_args()
    banner = gen_common.banner(__file__, "the Core 14 AFM files", SOURCE)
    # MustRead.html lets the AFM files be used with or without modification if every copyright notice is kept, its
    # paragraph is kept unmodified, and a modification is noted. So each file's notice is kept, and the paragraph, and
    # the banner says that the tables were derived from the files.
    notices = set()
    for file in sorted(os.listdir(args.afm)):
        if file.endswith(".afm"):
            for line in open(os.path.join(args.afm, file), encoding="latin-1"):
                if line.startswith("Notice "):
                    notices.add(line[len("Notice "):].strip())
    banner += "//\n// This file's tables are derived from the AFM files, whose notices follow.\n"
    banner += "".join("//\n// %s\n" % notice for notice in sorted(notices))
    banner += "//\n// %s\n" % must_read(os.path.join(args.afm, "MustRead.html"))
    base = os.path.join(args.out, "pdf", "src", "pdf_standard_fonts")

    names = ""
    name_at = {}
    metrics = []
    fonts = []
    codes = []
    for font in FONTS:
        values, glyphs = read_afm(os.path.join(args.afm, font + ".afm"))
        first = len(metrics)
        by_name = sorted({name: width for _, name, width in glyphs}.items(), key=lambda item: item[0].encode())
        index = {}
        for name, width in by_name:
            if name not in name_at:
                name_at[name] = len(names)
                names += name
            index[name] = len(metrics) - first
            metrics.append("{%d, %d, %d}" % (name_at[name], len(name), width))
        encoding = [0xffff] * 256
        for code, name, _ in glyphs:
            if 0 <= code < 256:
                encoding[code] = index[name]
        codes.append(encoding)
        symbolic = font in ("Symbol", "ZapfDingbats")
        flags = SYMBOLIC if symbolic else NONSYMBOLIC
        if values.get("IsFixedPitch") == "true":
            flags |= FIXED_PITCH
        if font.startswith("Times"):
            flags |= SERIF
        if float(values.get("ItalicAngle", "0")) != 0:
            flags |= ITALIC
        bbox = [int(v) for v in values["FontBBox"].split()]
        bold = values.get("Weight", "") == "Bold"
        family = font.split("-")[0]
        fonts.append("{%s, %s, %d, %d, %d, %d, %g, %d, %d, %d, {%d, %d, %d, %d}}" % (
            c_string(font), c_string(family), first, len(metrics) - first, flags, 700 if bold else 400,
            float(values.get("ItalicAngle", "0")), int(values.get("Ascender", bbox[3])),
            int(values.get("Descender", bbox[1])), int(values.get("CapHeight", bbox[3])), *bbox))

    head = [banner, "\n// The metrics of PDF's standard 14 fonts, from Adobe's Core 14 AFM files\n",
            "\n#pragma once\n", '\n#include "pr/base.h"\n#include "pr/string_view.h"\n']
    body = ["\n// A standard font: its name and family, the values of its font descriptor (Table 120) in glyph space, and "
            "its glyphs'\n// widths, by name.\n"
            "struct PdfStandardFont {\n"
            "    const char* name;\n"
            "    const char* family;\n"
            "    uint16_t firstMetric;\n"
            "    uint16_t metricCount;\n"
            "    uint32_t flags;                     // of a font descriptor (Table 121)\n"
            "    uint32_t weight;\n"
            "    float italicAngle;\n"
            "    int32_t ascent;\n"
            "    int32_t descent;\n"
            "    int32_t capHeight;\n"
            "    int32_t bbox[4];\n"
            "};\n",
            "\n// Returns the standard font of the name, one of the 14, or null.\n"
            "const PdfStandardFont* PR_NULLABLE pdfStandardFont(PrStringView name);\n",
            "\n// Returns the width of the glyph of the name in the font, in thousandths of an em, or -1 if the font has no "
            "such glyph.\n"
            "int32_t pdfStandardFontWidth(const PdfStandardFont& font, PrStringView glyph);\n",
            "\n// Returns the name of the font's glyph at `index`, below metricCount, in the order of their names' bytes.\n"
            "PrStringView pdfStandardFontGlyphName(const PdfStandardFont& font, uint32_t index);\n",
            "\n// Returns the name of the glyph that the font's built-in encoding gives the code, or the null view.\n"
            "PrStringView pdfStandardFontCodeName(const PdfStandardFont& font, uint32_t code);\n"]
    write(base + ".h", namespaced(head, body))

    head = [banner, '\n#include "pdf/src/pdf_standard_fonts.h"\n', '\n#include "pr/count_of.h"\n#include "pr/mem.h"\n']
    body = ["\nnamespace {\n",
            "\n// A glyph's name, as where it starts in kNames and its size, and its width.\n"
            "struct Metric {\n    uint16_t name;\n    uint16_t size;\n    uint16_t width;\n};\n",
            "\nconstexpr char kNames[] =\n"]
    for at in range(0, len(names), 100):
        body.append("    %s\n" % c_string(names[at:at + 100]))
    body.append(";\n")
    body.append(table("constexpr Metric kMetrics[]", metrics, 4))
    body.append(table("constexpr PdfStandardFont kFonts[]", fonts, 1))
    body.append("\n// The built-in encoding of each font: the index among its metrics of the glyph of each code, or "
                "0xffff for none.\nconstexpr uint16_t kEncodings[%d][256] = {\n" % len(FONTS))
    for encoding in codes:
        body.append("    {\n")
        for at in range(0, 256, 16):
            body.append("        " + ", ".join("0x%x" % v for v in encoding[at:at + 16]) + ",\n")
        body.append("    },\n")
    body.append("};\n")
    body.append(
        "\nPrStringView nameOf(const Metric& metric) {\n"
        "    return PrStringView{kNames + metric.name, metric.size};\n}\n"
        "\n} // namespace\n"
        "\nconst PdfStandardFont* PR_NULLABLE pdfStandardFont(PrStringView name) {\n"
        "    for (const PdfStandardFont& font : kFonts) {\n"
        "        if (name == PrStringView{font.name})\n            return &font;\n    }\n"
        "    return nullptr;\n}\n"
        "\nint32_t pdfStandardFontWidth(const PdfStandardFont& font, PrStringView glyph) {\n"
        "    uint32_t low = font.firstMetric;\n"
        "    uint32_t high = font.firstMetric + font.metricCount;\n"
        "    while (low < high) {\n"
        "        uint32_t middle = (low + high) / 2;\n"
        "        PrStringView at = nameOf(kMetrics[middle]);\n"
        "        size_t size = at.size < glyph.size ? at.size : glyph.size;\n"
        "        int order = size != 0 ? prMemCompare(at.data, glyph.data, size) : 0;\n"
        "        if (order == 0)\n"
        "            order = at.size < glyph.size ? -1 : at.size > glyph.size ? 1 : 0;\n"
        "        if (order == 0)\n            return kMetrics[middle].width;\n"
        "        if (order < 0)\n            low = middle + 1;\n        else\n            high = middle;\n    }\n"
        "    return -1;\n}\n"
        "\nPrStringView pdfStandardFontGlyphName(const PdfStandardFont& font, uint32_t index) {\n"
        "    return nameOf(kMetrics[font.firstMetric + index]);\n}\n"
        "\nPrStringView pdfStandardFontCodeName(const PdfStandardFont& font, uint32_t code) {\n"
        "    if (code > 255)\n        return PrStringView{};\n"
        "    uint16_t index = kEncodings[&font - kFonts][code];\n"
        "    return index != 0xffff ? nameOf(kMetrics[font.firstMetric + index]) : PrStringView{};\n}\n")
    write(base + ".cpp", namespaced(head, body))
    print("%d fonts, %d metrics, %d bytes of names" % (len(FONTS), len(metrics), len(names)))


if __name__ == "__main__":
    main()
