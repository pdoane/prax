#!/usr/bin/env python3
"""Compares lib/text's shaper with the results that HarfBuzz's shaping tests record.

The corpus is test/shape/data of the `harfbuzz` checkout: HarfBuzz's own tests, the Annotated OpenType Specification's
and Unicode's text rendering tests. A line of a .tests file is a font, the options of hb-shape, a text and the glyphs
that shape it, which hb-shape writes (test/shape/run-tests.py). A case is a line, which its file and its number key.

Shaping agrees if it gives the same glyphs, at the same places, from the same characters. What the two say differently
is not compared:

- How a place is divided between a glyph's offset and the advances before it, and where the pen ends after the last
  glyph's own advance only where that has one.
- The glyphs of default ignorable characters. HarfBuzz shows such a character as a space with no advance, and lib/text
  as no glyph.
- A cluster within a grapheme cluster. HarfBuzz starts from grapheme clusters, unless the options say otherwise, and
  lib/text from characters.

Left out are the lines for shapers other than HarfBuzz's own, and those over the system fonts of old releases of macOS.
"""

import os
import re
import sys

from tools.suite import corpus

TESTS = os.path.join(corpus.ROOT, "third_party", "harfbuzz", "test", "shape", "data")

# The options that change nothing that is compared.
IGNORED = {"font-funcs", "face-loader", "single-par", "remove-default-ignorables", "verify", "unsafe-to-concat",
           "safe-to-insert-tatweel", "shaper", "show-extents", "show-flags", "no-glyph-names",
           "no-clusters", "no-positions", "ned"}

DIRECTIONS = {"l": "ltr", "r": "rtl", "t": "ttb"}

GLYPH = re.compile(r"(?P<name>.+?)(=(?P<cluster>\d+))?(@(?P<x>-?\d+),(?P<y>-?\d+))?"
                   r"(\+(?P<advance>-?\d+)(,(?P<down>-?\d+))?)?(#\w+)?(<[^>]*>)?$")


class Case:
    """A line of a .tests file. `lines` are the run as the harness reads it, or None if an option asks for what it does
    not express, which `unsupported` names."""

    def __init__(self, key, directory, fields):
        self.key = key
        self.label = " ".join(fields[:3])
        self.expected = fields[3]
        self.unsupported = None
        self.scale = None
        self.clusters = "graphemes"
        self.options = {}
        words = iter(re.findall(r"""(?:[^\s"']|"[^"]*"|'[^']*')+""", fields[1]))
        for word in words:
            name, equals, value = word.lstrip("-").partition("=")
            if not equals and name in ("features", "variations", "script", "language", "font-funcs", "shaper"):
                value = next(words)
            self.options.setdefault(name, []).append(re.sub("[\"']", "", value))
        self.lines = ["font " + os.path.normpath(os.path.join(directory, fields[0])),
                      "text " + self.code_points(fields[2])]
        self.read_options()

    @staticmethod
    def code_points(text):
        """Returns a list of code points as the harness reads it."""
        return " ".join(re.sub(r"^[Uu]\+", "", word) for word in re.split(r"[,\s]+", text) if word)

    def read_options(self):
        """Reads the options into the lines of the run and what is compared."""
        for name, values in self.options.items():
            value = values[-1]
            if name == "face-index":
                self.lines.append("index " + value)
            elif name == "direction" and value[0] in DIRECTIONS:
                self.lines.append("direction " + DIRECTIONS[value[0]])
            elif name in ("script", "language"):
                self.lines.append(name + " " + value)
            elif name == "font-ptem":
                self.lines.append("size " + value)
            elif name == "font-size" and value.isdigit():
                self.scale = float(value)
            elif name == "unicodes-before":
                self.lines.append("before " + self.code_points(value))
            elif name == "unicodes-after":
                self.lines.append("after " + self.code_points(value))
            elif name == "cluster-level" and value in ("0", "1"):
                self.clusters = "graphemes" if value == "0" else "characters"
            elif name == "variations":
                for axis in ",".join(values).split(","):
                    tag, _, at = axis.partition("=")
                    self.lines.append("variation %s %s" % (tag.strip(), at))
            elif name == "features":
                self.lines += [self.feature(text) for text in ",".join(values).split(",") if text]
            elif name not in IGNORED:
                self.unsupported = "--%s=%s" % (name, value) if value else "--" + name

    @staticmethod
    def feature(text):
        """Returns a feature as the harness reads it: a tag, with - before it for none of it, a range in brackets, and
        a value after =."""
        found = re.match(r"\s*([+-]?)([^\[=]+)(?:\[(\d*)(?::(\d*))?\])?(?:=(\d+))?\s*$", text)
        if found is None:
            sys.exit("cannot read the feature %s" % text)
        sign, tag, start, end, value = found.groups()
        first = int(start) if start else 0
        ranged = "[" in text
        last = -1 if not ranged or (":" in text and not end) else int(end) if end else first + 1
        return "feature %s %s %d %d" % (tag.strip().replace(" ", "_"), value or ("0" if sign == "-" else "1"), first, last)

    def glyphs(self):
        """Returns the glyphs that the test expects, each (name, cluster, position, takes no space), and the end of the
        pen, where an absent part is None."""
        out = []
        pen = [0, 0]
        absolute = "ned" in self.options
        placed = "no-positions" not in self.options
        for text in self.expected.strip("[]").split("|"):
            if not text:
                continue
            found = GLYPH.match(text)
            x, y = int(found["x"] or 0), int(found["y"] or 0)
            advance, down = int(found["advance"] or 0), int(found["down"] or 0)
            place = None
            if placed:
                place = (x, y) if absolute else (pen[0] + x, pen[1] + y)
            pen = [pen[0] + advance, pen[1] + down]
            cluster = int(found["cluster"]) if found["cluster"] else None
            out.append((found["name"], cluster, place, absolute or not placed or (advance == 0 and down == 0)))
        return out, tuple(pen) if placed and not absolute else None


def is_glyph(name, glyph):
    """Returns true if `name`, a glyph's name, its number, or gid and its number, is that of `glyph` of an answer."""
    return name in (glyph[1], str(glyph[0]), "gid%d" % glyph[0])


def difference(case, got):
    """Returns how the harness's answer differs from what the case expects, or None if it agrees."""
    if case.expected == "*":
        return None
    if not got.get("shaped"):
        return "it is not shaped"
    expected, end = case.glyphs()
    scale = case.scale / got["unitsPerEm"] if case.scale else 1
    glyphs = got["glyphs"]
    # A position is rounded to a unit for each value that adds up to it, where the values are not whole.
    whole = scale == 1 and not any(line.startswith("variation") for line in case.lines)

    def near(place, at, before):
        error = 0.01 if whole else 1 + before * 0.51
        return all(abs(a - b * scale) <= error for a, b in zip(place, at))

    # Pairs the glyphs in order, past the spaces that stand for ignorable characters.
    pairs = []
    left = len(got["ignorable"])
    k = 0
    for name, cluster, place, empty in expected:
        same = k < len(glyphs) and is_glyph(name, glyphs[k]) and (place is None or near(place, glyphs[k][3:5], k))
        if not same and left > 0 and empty and is_glyph(name, (got["space"], "space")):
            left -= 1
            continue
        if k == len(glyphs) or not is_glyph(name, glyphs[k]):
            return "glyph %d is %s" % (k, "missing" if k == len(glyphs) else glyphs[k][1] or glyphs[k][0])
        if not same:
            return "glyph %d is at %g,%g" % (k, glyphs[k][3] * scale, glyphs[k][4] * scale)
        pairs.append((cluster, glyphs[k][2]))
        k += 1
    if k < len(glyphs):
        return "%d more glyphs" % (len(glyphs) - k)
    if end is not None and not near(end, got["end"], k):
        return "it ends at %g,%g" % (got["end"][0] * scale, got["end"][1] * scale)
    # A cluster of the test is a union of lib/text's: it starts at or before each, and at the start of one of them.
    starts = sorted({cluster for cluster, _ in pairs if cluster is not None})
    for i, (cluster, own) in enumerate(pairs):
        if cluster is None:
            continue
        after = next((start for start in starts if start > cluster), None)
        exact = case.clusters == "characters"
        if (own != cluster) if exact else (own < cluster or (after is not None and own >= after)):
            return "glyph %d is from character %d" % (i, own)
    return None


def shown(case, got):
    """Returns the harness's answer as the test writes its glyphs, as absolute positions."""
    scale = case.scale / got["unitsPerEm"] if case.scale and got.get("shaped") else 1
    return "[%s]" % "|".join("%s=%d@%g,%g" % (name or "gid%d" % glyph, cluster, round(x * scale, 2), round(y * scale, 2))
                             for glyph, name, cluster, x, y in got.get("glyphs", []))


def read_files(root):
    """Returns the cases of the corpus, as (part, cases): a part is a set of tests, by its directory."""
    parts = []
    for part in ("in-house", "aots", "text-rendering-tests"):
        cases = []
        directory = os.path.join(root, part, "tests")
        for name in sorted(os.listdir(directory)):
            if not name.endswith(".tests"):
                continue
            own = True
            with open(os.path.join(directory, name), encoding="utf-8") as f:
                for number, line in enumerate(f, 1):
                    line = line.strip()
                    if line.startswith("@"):
                        directive, _, value = line[1:].partition("=")
                        if directive.rstrip() in ("shaper", "shapers"):
                            own = "ot" in re.split(r"[,\s]+", value.split("#")[0].strip())
                        continue
                    if not line or line.startswith("#") or not own:
                        continue
                    fields = line.split(";")
                    if fields[0].startswith("/"):
                        continue
                    case = Case("%s/%s:%d" % (part, name, number), directory, fields)
                    if case.options.get("shaper", ["ot"]) == ["ot"]:
                        cases.append(case)
        parts.append((part, cases))
    return parts


def main():
    args = corpus.arguments(corpus.binary("text_shape_suite"), TESTS).parse_args()
    if not os.path.isdir(args.tests):
        sys.exit("HarfBuzz's tests missing; run ./dev.sh fetch harfbuzz")
    files = read_files(args.tests)
    if args.list:
        return corpus.listing(files)
    corpus.require(args.binary, "harfbuzz")
    if args.shaper:
        os.environ["PR_BACKEND_TEXT"] = args.shaper

    def answer(_, cases):
        frames = [corpus.frame("\n".join(case.lines).encode("utf-8")) for case in cases]
        return corpus.answers_past_crashes([args.binary], frames)

    def show(case, got, cut):
        reason = case.unsupported or difference(case, got)
        return [line[:cut] for line in (case.label, reason, "expected " + case.expected, "got      " + shown(case, got))]

    width = max(len(case.key) for _, cases in files for case in cases)
    return corpus.compare(files, args, corpus.Data("harfbuzz"), width, answer,
                          lambda case, got: case.unsupported is None and difference(case, got) is None, show)


if __name__ == "__main__":
    sys.exit(main())
