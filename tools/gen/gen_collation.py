"""Generates lib/intl's collation data from CLDR: the root collation (UTS #35, "Root Collation"), each language's
tailorings of it, built from their rules (UTS #35, "Collation Tailorings"), and the collations of each locale.

The root collation is CLDR's allkeys_CLDR.txt, with the implicit weights of the characters that it does not list
(UTS #10, "Implicit Weights"). A tailoring is built as ICU builds one: the root's collation elements are nodes of a list
in their order, each rule inserts its strings' nodes into the list, and once every rule is read, the weights of the
new nodes are spread over the gaps that the root's weights leave between them. A tailoring is then the elements of the
strings that its rules name, which replace the root's for those strings.

The weights of a collation element, as the tables and the runtime hold them: a 32-bit primary weight, whose upper 16
bits are a root primary weight and whose lower bits order the primaries that a tailoring puts after it, or hold the
second half of an implicit weight; a 16-bit secondary weight; and a 16-bit tertiary weight, with the case of the element
in its upper bits. A root secondary or tertiary weight maps to one that leaves each gap after it room for the weights
that the tailorings put there, so the generator builds the tailorings twice: once to measure the gaps, and once with
the maps.
"""

import bisect
import collections
import os
import re
import unicodedata
import xml.etree.ElementTree as ElementTree

from tools.gen import cldr
from tools.gen import gen_common
from tools.gen import gen_unicode
from tools.gen import unicode_version

UCA = os.path.join(cldr.CLDR, "common", "uca")
COLLATION = os.path.join(cldr.CLDR, "common", "collation")
UCD = os.path.join(gen_common.ROOT, "third_party", unicode_version.DIRECTORY)
# The Unihan database, whose radical-stroke counts the unihan collation orders the ideographs by.
UNIHAN_URL = unicode_version.UCD_URL + "Unihan.zip"

# The root's common secondary and tertiary weights, and the tertiary bits of an uppercase element.
COMMON_SECONDARY = 0x20
COMMON_TERTIARY = 0x02
UPPER = 0x8000
# The tertiary bits of an element of mixed case, as a tailored string of upper and lower case letters is.
MIXED = 0x4000
# The tertiary weights of the root collation's uppercase elements (UTS #10, "Tertiary Weight Table").
UPPER_TERTIARIES = (0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x1d)
# The number of root secondary and tertiary weights, as the root's table packs them, and the upper bounds of the weights
# that they map to, the tertiary ones below the case bits.
ROOT_SECONDARIES = 0x200
ROOT_TERTIARIES = 0x20
SECONDARY_LIMIT = 0x10000
TERTIARY_LIMIT = 0x4000

# A value of the tailorings' tables: an element of common secondary and tertiary weights, whose primary weight is the
# value shifted up by one, if the top bit is clear; and otherwise a run of the elements' pool, or the offset in the
# pool of a contraction's or a prefix's block.
TAILORED_INDIRECT = 0x80000000
TAILORED_RUN = 0 << 29
TAILORED_CONTRACTION = 1 << 29
TAILORED_PREFIX = 2 << 29
TAILORED_KIND = 3 << 29
TAILORED_OFFSET_SHIFT = 5
TAILORED_LENGTH_MASK = 0x1f
# The code points of a leaf of a tailoring's values.
BLOCK_SIZE = 32


# ----------------------------------------------------------------------------------------------------------------------
# The root collation

def root():
    """Returns CLDR's root collation as ({character: [element]}, {first character: {following characters:
    [element]}}), each element (primary, secondary, tertiary, variable) as allkeys_CLDR.txt writes it."""
    singles = {}
    contractions = collections.defaultdict(dict)
    with open(os.path.join(UCA, "allkeys_CLDR.txt"), encoding="utf-8") as f:
        for line in f:
            data = line.split("#", 1)[0].strip()
            if not data or data.startswith("@"):
                continue
            chars, elements = data.split(";")
            chars = tuple(int(c, 16) for c in chars.split())
            elements = [(int(p, 16), int(s, 16), int(t, 16), v == "*")
                        for v, p, s, t in re.findall(r"\[([.*])([0-9A-F]{4})\.([0-9A-F]{4})\.([0-9A-F]{4})\]", elements)]
            if len(chars) == 1:
                singles[chars[0]] = elements
            else:
                contractions[chars[0]][chars[1:]] = elements
    return singles, contractions


def implicit_ranges():
    """Returns the ranges of characters that take implicit weights other than 0xfbc0's (UTS #10, "Implicit Weights"),
    sorted, as (first, last, offset, base, han)."""
    out = []
    unified = [(first, last) for first, last, value in gen_unicode.ranges(os.path.join(UCD, "PropList.txt"))
               if value == "Unified_Ideograph"]
    # The core Han characters: the unified ideographs of the blocks CJK Unified Ideographs and CJK Compatibility
    # Ideographs.
    core = ((0x4E00, 0x9FFF), (0xF900, 0xFAFF))
    for first, last in unified:
        for cp in range(first, last + 1):
            base = 0xFB40 if any(a <= cp <= b for a, b in core) else 0xFB80
            if out and out[-1][4] and out[-1][3] == base and out[-1][1] == cp - 1:
                out[-1] = (out[-1][0], cp, 0, base, True)
            else:
                out.append((cp, cp, 0, base, True))
    # The blocks whose characters are weighed by their offset from the first of their script's blocks: Tangut's
    # ideographs, its components, Nushu, the Khitan Small Script, Jurchen with its radicals, and Seal.
    blocks = ((0x17000, 0x187FF, 0x17000, 0xFB00), (0x18D00, 0x18D7F, 0x17000, 0xFB00),
              (0x18800, 0x18AFF, 0x18800, 0xFB01), (0x18D80, 0x18DFF, 0x18800, 0xFB01),
              (0x1B170, 0x1B2FF, 0x1B170, 0xFB02), (0x18B00, 0x18CFF, 0x18B00, 0xFB03),
              (0x18E00, 0x191DF, 0x18E00, 0xFB04), (0x3D000, 0x3FC3F, 0x3D000, 0xFB05))
    out += [(first, last, offset, base, False) for first, last, offset, base in blocks]
    return sorted(out)


class Root:
    """The root collation, its elements in the runtime's form: (primary, secondary, tertiary), and the case bits of each
    element's tertiary weight. Without maps of the secondary and tertiary weights, the root measures the room that the
    tailorings built on it need: its maps are provisional, and a gap too small for its weights is recorded in `needs`,
    {(level, weight below the gap): the number of weights}."""

    def __init__(self, secondaries=None, tertiaries=None):
        self.measuring = secondaries is None
        self.secondaries = secondaries or [s << 7 for s in range(ROOT_SECONDARIES)]
        self.tertiaries = tertiaries or [t << 8 for t in range(ROOT_TERTIARIES)]
        self.common_secondary = self.secondaries[COMMON_SECONDARY]
        self.common_tertiary = self.tertiaries[COMMON_TERTIARY]
        self.needs = collections.defaultdict(int)
        self.singles, self.contractions = root()
        self.implicits = implicit_ranges()
        self.firsts = [r[0] for r in self.implicits]
        # U+FFFE's primary weight, which CLDR reserves for a merge separator below every other, is not variable.
        separator = self.singles[0xFFFE][0][0]
        variable = [p for elements in self.all_elements() for p, s, t, v in elements if v and p]
        regular = [p for elements in self.all_elements() for p, s, t, v in elements if not v and p > separator]
        assert max(variable) < min(regular), "the variable primaries precede the others"
        assert separator < min(variable), "the merge separator precedes the variable primaries"
        self.separator = separator << 16
        self.first_variable = min(variable) << 16
        self.last_variable = max(variable) << 16

    def all_elements(self):
        yield from self.singles.values()
        for entries in self.contractions.values():
            yield from entries.values()

    def wide(self, elements):
        """Returns `elements`, as allkeys writes them, in the runtime's form, each an implicit weight's two elements
        merged into one, with its case: (primary, secondary, tertiary with case bits)."""
        out = []
        i = 0
        while i < len(elements):
            p, s, t, v = elements[i]
            tertiary = self.tertiaries[t] | (UPPER if t in UPPER_TERTIARIES else 0)
            if 0xFB00 <= p <= 0xFBFF and s != 0 and i + 1 < len(elements) and elements[i + 1][1:3] == (0, 0) and \
                    elements[i + 1][0] != 0:
                out.append((p << 16 | elements[i + 1][0], self.secondaries[s], tertiary))
                i += 2
                continue
            out.append((p << 16, self.secondaries[s], tertiary))
            i += 1
        return out

    def maps(self):
        """Returns the maps of the secondary and tertiary weights that leave each gap the room that `needs` records,
        and spread the room that is left evenly over the gaps."""
        out = []
        for level, count, limit in ((2, ROOT_SECONDARIES, SECONDARY_LIMIT), (3, ROOT_TERTIARIES, TERTIARY_LIMIT)):
            used = sorted({0} | {e[level - 1] for elements in self.all_elements() for e in elements})
            provisional = self.secondaries if level == 2 else self.tertiaries
            room = [self.needs.get((level, provisional[w]), 0) + 1 for w in used]
            spare = (limit - sum(room)) // len(used)
            assert spare >= 1, "collation: no room for the tailorings' weights at level %d" % level
            weights = [0] * count
            at = 0
            for k, w in enumerate(used):
                weights[w] = at
                at += room[k] + spare
            # A weight that the root does not use maps as the used weight below it does.
            for w in range(1, count):
                if w not in used:
                    weights[w] = weights[w - 1]
            out.append(weights)
        return out

    def implicit(self, cp):
        """Returns the element of a character that the root does not list."""
        primary = 0xFBC0 + (cp >> 15)
        second = (cp & 0x7FFF) | 0x8000
        i = bisect.bisect_right(self.firsts, cp) - 1
        if i >= 0 and self.implicits[i][0] <= cp <= self.implicits[i][1]:
            first, last, offset, base, han = self.implicits[i]
            primary = base + (cp >> 15) if han else base
            if not han:
                second = (cp - offset) | 0x8000
        return (primary << 16 | second, self.common_secondary, self.common_tertiary)

    def single(self, cp):
        """Returns the elements of a character alone, in the runtime's form."""
        if cp in self.singles:
            return self.wide(self.singles[cp])
        return [self.implicit(cp)]

    def elements(self, text):
        """Returns the root's elements of `text`, code points in NFD, matching its contractions contiguously."""
        out = []
        i = 0
        while i < len(text):
            cp = text[i]
            entries = self.contractions.get(cp, {})
            matched = None
            for rest in sorted(entries, key=len, reverse=True):
                if tuple(text[i + 1:i + 1 + len(rest)]) == rest:
                    matched = rest
                    break
            if matched is not None:
                out += self.wide(entries[matched])
                i += 1 + len(matched)
            else:
                out += self.single(cp)
                i += 1
        return out


# ----------------------------------------------------------------------------------------------------------------------
# Scripts and groups, for reordering (UTS #35, "Collation Reordering")

SPECIAL_GROUPS = ("space", "punct", "symbol", "currency", "digit")


def script_codes():
    """Returns {long script name: ISO 15924 code} from PropertyValueAliases.txt."""
    out = {}
    with open(os.path.join(UCD, "PropertyValueAliases.txt"), encoding="utf-8") as f:
        for line in f:
            parts = [p.strip() for p in line.split("#", 1)[0].split(";")]
            if len(parts) >= 3 and parts[0] == "sc":
                out[parts[2]] = parts[1]
                for alias in parts[3:]:
                    out[alias] = parts[1]
    return out


def reorder_groups(root_data):
    """Returns the reordering groups of the root's primaries in their order, as [(codes, first primary, end primary)],
    the primaries 32-bit and the end exclusive: the special groups, then each script's. A script's group begins at a
    boundary in the gap below its first root primary, as FractionalUCA's script boundaries begin one, so that what a
    tailoring puts before the script's first primary is in its group and what it puts after the primary before is not,
    and runs to the next group's first primary. Han's group also holds the primaries between the last regular primary
    and the implicit weights, where a tailoring puts the Han characters that it orders."""
    codes = script_codes()
    scripts = {}
    for first, last, value in gen_unicode.ranges(os.path.join(UCD, "Scripts.txt")):
        for cp in range(first, last + 1):
            scripts[cp] = codes.get(value, value)
    categories = {}
    with open(os.path.join(UCD, "UnicodeData.txt"), encoding="utf-8") as f:
        for line in f:
            fields = line.split(";")
            categories[int(fields[0], 16)] = fields[2]
    white = {cp for first, last, value in gen_unicode.ranges(os.path.join(UCD, "PropList.txt"))
             if value == "White_Space" for cp in range(first, last + 1)}
    # The first primary weight of each character alone, and the character with the lowest code point that has it.
    first = {}
    for cp, elements in sorted(root_data.singles.items()):
        primaries = [e for e in elements if e[0]]
        if primaries and root_data.first_variable >> 16 <= primaries[0][0] < 0xFB00 and primaries[0][0] not in first:
            first[primaries[0][0]] = (cp, primaries[0][3])
    currency = min(p for p, (cp, v) in first.items() if not v and categories.get(cp) == "Sc")
    digit = min(p for p, (cp, v) in first.items() if categories.get(cp) == "Nd")
    letters = min(p for p, (cp, v) in first.items() if p > digit and categories.get(cp) in ("Lu", "Ll", "Lt", "Lo") and
                  scripts.get(cp, "Zyyy") not in ("Zyyy", "Zinh", "Zzzz"))
    # Before the letters, the special groups follow one another. Among the letters, a character of a script, a letter or
    # a mark, begins or continues its script's group, and a character of the common or inherited script joins the group
    # before it, or the first group where none is before it.
    group_of = {}
    pending = []
    current = None
    for p in sorted(first):
        cp, variable = first[p]
        category = categories.get(cp, "Cn")
        if variable:
            group_of[p] = "space" if cp in white or category in ("Zs", "Zl", "Zp") else "punct"
        elif p < currency:
            group_of[p] = "symbol"
        elif p < digit:
            group_of[p] = "currency"
        elif p < letters:
            group_of[p] = "digit"
        else:
            script = scripts.get(cp, "Zyyy")
            script = "Kana" if script in ("Hira", "Kana") else script
            if script not in ("Zyyy", "Zinh", "Zzzz"):
                for q in pending:
                    group_of[q] = script
                pending = []
                group_of[p] = script
                current = script
            elif current is not None:
                group_of[p] = current
            else:
                pending.append(p)
    for q in pending:
        group_of[q] = group_of[max(group_of)] if group_of else "symbol"
    runs = []
    for p in sorted(group_of):
        group = group_of[p]
        if runs and runs[-1][0] == {group}:
            continue
        runs.append([{group}, p << 16, None])
    for k in range(len(runs) - 1):
        runs[k][2] = runs[k + 1][1]
    last_regular = max(group_of)
    runs[-1][2] = (last_regular << 16) + 1
    # Scripts that interleave in the root's order, as Meroitic's two do, are one group: each script's runs and every
    # run between them merge.
    merged = True
    while merged:
        merged = False
        for code in sorted(set().union(*(codes for codes, _, _ in runs))):
            at = [k for k, (codes, _, _) in enumerate(runs) if code in codes]
            if len(at) > 1:
                first, last = at[0], at[-1]
                union = set().union(*(runs[k][0] for k in range(first, last + 1)))
                runs[first:last + 1] = [[union, runs[first][1], runs[last][2]]]
                merged = True
                break
    primaries = sorted(group_of)
    for k in range(1, len(runs)):
        if runs[k][0] & set(SPECIAL_GROUPS):
            continue
        before = primaries[bisect.bisect_left(primaries, runs[k][1] >> 16) - 1]
        boundary = ((before << 16) + runs[k][1]) // 2 & ~1
        runs[k][1] = boundary
        runs[k - 1][2] = boundary
    # Han's own group: the gap after the last regular primary, and the implicit weights through those of unassigned code
    # points, which keep their place.
    assert not any("Hani" in codes for codes, _, _ in runs), "Han's letters are implicit"
    runs.append([{"Hani"}, (last_regular << 16) + 1, 0xFBC0 << 16])
    return [(frozenset(codes), first, end) for codes, first, end in runs]


def reorder_ranges(groups, codes):
    """Returns the ranges that a tailoring's [reorder] moves, as [(first, end, delta)], each primary of a range moving
    by `delta`, modulo 2^32 (UTS #35, "Collation Reordering"). Each group is a set of codes, any of which names it."""
    index = {}
    for k, (names, _, _) in enumerate(groups):
        for name in names:
            index[name] = k
    special = [index[g] for g in SPECIAL_GROUPS if g in index]
    listed = []
    for code in codes:
        code = {"Hira": "Kana", "Hrkt": "Kana", "Zzzz": "others"}.get(code, code)
        if code == "others":
            listed.append(code)
        elif code in index and index[code] not in listed:
            listed.append(index[code])
    order = [k for k in special if k not in listed]
    remaining = [k for k in range(len(groups)) if k not in special and k not in listed]
    for code in listed:
        if code == "others":
            order += remaining
            remaining = []
        elif code not in order:
            order.append(code)
    order += remaining
    out = []
    at = groups[0][1]
    for k in order:
        _, first, end = groups[k]
        if at != first:
            out.append([first, end, (at - first) % (1 << 32)])
        at += end - first
    # Ranges that follow one another and move as far are one range.
    out.sort()
    merged = []
    for first, end, delta in out:
        if merged and merged[-1][1] == first and merged[-1][2] == delta:
            merged[-1][1] = end
        else:
            merged.append([first, end, delta])
    return [tuple(r) for r in merged]


# ----------------------------------------------------------------------------------------------------------------------
# Rules (UTS #35, "Collation Tailorings")

SYNTAX = set("&<=|/[]#")
# The characters that rules ignore between tokens and within text (UAX #31, Pattern_White_Space).
PATTERN_WHITE_SPACE = set("\t\n\v\f\r \x85\u200e\u200f\u2028\u2029")


class Token:
    """A token of a tailoring's rules: a reset, a relation of a strength (1 to 4, or 0 for identity) with `star`, a
    setting's text in brackets, or a run of text, its code points, with `ranges`, the indices of its unquoted '-'."""

    def __init__(self, kind, value=None, star=False, ranges=()):
        self.kind = kind
        self.value = value
        self.star = star
        self.ranges = ranges


def tokens(rules):
    """Returns the tokens of `rules`."""
    out = []
    i = 0
    n = len(rules)

    def bracket(i):
        depth = 0
        j = i
        while j < n:
            c = rules[j]
            if c == "\\":
                j += 2
                continue
            if c == "'":
                k = rules.index("'", j + 1)
                j = k + 1
                continue
            if c == "[":
                depth += 1
            elif c == "]":
                depth -= 1
                if depth == 0:
                    return j
            j += 1
        raise SystemExit("collation: an unclosed bracket in %r" % rules[i:i + 40])

    while i < n:
        c = rules[i]
        if c in PATTERN_WHITE_SPACE:
            i += 1
        elif c == "#":
            while i < n and rules[i] != "\n":
                i += 1
        elif c == "&":
            out.append(Token("reset"))
            i += 1
        elif c == "<":
            j = i
            while j < n and rules[j] == "<":
                j += 1
            star = j < n and rules[j] == "*"
            out.append(Token("relation", j - i, star))
            i = j + (1 if star else 0)
        elif c == "=":
            star = i + 1 < n and rules[i + 1] == "*"
            out.append(Token("relation", 0, star))
            i += 2 if star else 1
        elif c in "|/":
            out.append(Token(c))
            i += 1
        elif c == "[":
            j = bracket(i)
            out.append(Token("setting", rules[i + 1:j]))
            i = j + 1
        else:
            text = []
            ranges = []
            while i < n and rules[i] not in SYNTAX:
                c = rules[i]
                if c in PATTERN_WHITE_SPACE:
                    i += 1
                elif c == "'":
                    j = i + 1
                    if j < n and rules[j] == "'":
                        text.append(ord("'"))
                        i = j + 1
                        continue
                    # The rules' escapes are read inside quotes too, as ICU's resource text holds them already read.
                    while j < n and rules[j] != "'":
                        m = re.match(r"\\u([0-9A-Fa-f]{4})|\\U([0-9A-Fa-f]{8})", rules[j:])
                        if m:
                            text.append(int(next(g for g in m.groups() if g), 16))
                            j += m.end()
                            continue
                        text.append(ord(rules[j]))
                        j += 1
                    i = j + 1
                elif c == "\\":
                    m = re.match(r"\\u([0-9A-Fa-f]{4})|\\U([0-9A-Fa-f]{8})|\\x\{([0-9A-Fa-f]+)\}", rules[i:])
                    if m:
                        text.append(int(next(g for g in m.groups() if g), 16))
                        i += m.end()
                    else:
                        text.append(ord(rules[i + 1]))
                        i += 2
                elif c == "-":
                    ranges.append(len(text))
                    text.append(ord("-"))
                    i += 1
                else:
                    text.append(ord(c))
                    i += 1
            out.append(Token("text", text, ranges=ranges))
    return out


def unicode_set(text):
    """Returns the code points of a simple UnicodeSet, as [abc] or [a-c \\u0e40-\\u0e44]: characters and ranges."""
    body = text.strip()
    assert body.startswith("[") and body.endswith("]"), text
    body = body[1:-1]
    cps = []
    i = 0
    while i < len(body):
        c = body[i]
        if c in PATTERN_WHITE_SPACE:
            i += 1
            continue
        if c == "\\":
            m = re.match(r"\\u([0-9A-Fa-f]{4})|\\U([0-9A-Fa-f]{8})|\\x\{([0-9A-Fa-f]+)\}", body[i:])
            if m:
                cps.append(int(next(g for g in m.groups() if g), 16))
                i += m.end()
            else:
                cps.append(ord(body[i + 1]))
                i += 2
            continue
        if c == "-" and cps and i + 1 < len(body):
            i += 1
            m = re.match(r"\\u([0-9A-Fa-f]{4})|\\U([0-9A-Fa-f]{8})", body[i:])
            if m:
                last = int(next(g for g in m.groups() if g), 16)
                i += m.end()
            else:
                last = ord(body[i])
                i += 1
            cps += list(range(cps[-1] + 1, last + 1))
            continue
        cps.append(ord(c))
        i += 1
    return set(cps)


def nfd(cps):
    return [ord(c) for c in unicodedata.normalize("NFD", "".join(chr(c) for c in cps))]


# ----------------------------------------------------------------------------------------------------------------------
# Building a tailoring

class Builder:
    """A tailoring as its rules build it: the list of the collation elements' nodes in their order, and the elements of
    each string that the rules name."""

    def __init__(self, root_data, root_nodes):
        self.root = root_data
        # The nodes, as parallel lists: each node's weights, which a tailored node lacks until they are spread, its
        # strength relative to the node before it, and its neighbors.
        nodes, keys, self.boundaries, self.root_levels, strengths = root_nodes
        self.root_count = len(nodes)
        self.weights = list(nodes)
        self.tailored = [False] * len(nodes)
        self.strength = list(strengths)
        self.next = list(range(1, len(nodes))) + [-1]
        self.prev = [-1] + list(range(0, len(nodes) - 1))
        self.keys = dict(keys)       # by (primary, secondary, tertiary): the root node of an element
        self.sorted_keys = sorted(keys)
        # The tailored strings, by (prefix, string): their elements, each (node, case bits). They are also indexed by
        # their first code point, as {(prefix, string): elements}.
        self.strings = {}
        self.by_first = collections.defaultdict(dict)
        self.settings = {}
        self.suppressed = set()
        self.reorder = []
        # The nodes of elements that the root lists no node for, which node_of adds untailored.
        self.added = []

    def node_of(self, element):
        """Returns the root node of an element, which a reset may name, adding it if the root lists no such element, as
        a character's implicit weight."""
        key = (element[0], element[1], element[2] & ~UPPER)
        if key in self.keys:
            return self.keys[key]
        i = bisect.bisect_left(self.sorted_keys, key)
        before = self.keys[self.sorted_keys[i - 1]]
        # After the root node before it, and after the tailored nodes that follow that node.
        while self.next[before] != -1 and self.tailored[self.next[before]]:
            before = self.next[before]
        node = self.new_node()
        self.weights[node] = key
        self.tailored[node] = False
        self.strength[node] = difference(self.weights[before], key)
        self.link(before, node)
        if self.next[node] != -1 and not self.tailored[self.next[node]]:
            self.strength[self.next[node]] = difference(key, self.weights[self.next[node]])
        self.keys[key] = node
        bisect.insort(self.sorted_keys, key)
        self.added.append(node)
        return node

    def link(self, before, node):
        after = self.next[before]
        self.next[node] = after
        self.prev[node] = before
        self.next[before] = node
        if after != -1:
            self.prev[after] = node

    def new_node(self):
        node = len(self.weights)
        self.weights.append(None)
        self.tailored.append(True)
        self.strength.append(0)
        self.next.append(-1)
        self.prev.append(-1)
        return node

    def insert_after(self, anchor, level):
        """Inserts a node after `anchor` at `level`, past the nodes that differ from it only at weaker levels."""
        at = anchor
        while self.next[at] != -1 and self.strength[self.next[at]] > level:
            at = self.next[at]
        node = self.new_node()
        self.strength[node] = level
        self.link(at, node)
        return node

    def insert_before(self, anchor, level):
        """Inserts a node before `anchor` at `level`: before the node that begins the run of nodes that differ from it
        only at levels weaker than `level`."""
        at = anchor
        while self.strength[at] > level and self.prev[at] != -1:
            at = self.prev[at]
        node = self.new_node()
        self.strength[node] = self.strength[at]
        self.strength[at] = level
        self.link(self.prev[at], node)
        return node

    def elements(self, text):
        """Returns the elements of `text`, code points in NFD, as the tailoring so far has them: each (node, case)."""
        out = []
        i = 0
        while i < len(text):
            # The longest tailored string at `i` whose prefix, if any, ends the text before it, the one of the longest
            # prefix among them, or the root's contraction or character.
            best = None
            for (context, s), elements in self.by_first.get(text[i], {}).items():
                if tuple(text[i:i + len(s)]) != s or len(context) > i or tuple(text[i - len(context):i]) != context:
                    continue
                if best is None or (len(s), len(context)) > (len(best[0]), best[2]):
                    best = (s, elements, len(context))
            entries = self.root.contractions.get(text[i], {})
            root_rest = None
            for rest in sorted(entries, key=len, reverse=True):
                if tuple(text[i + 1:i + 1 + len(rest)]) == rest:
                    root_rest = rest
                    break
            root_length = 1 + (len(root_rest) if root_rest is not None else 0)
            if best is not None and len(best[0]) >= root_length:
                out += best[1]
                i += len(best[0])
                continue
            if root_rest is not None:
                elements = self.root.wide(entries[root_rest])
            else:
                elements = self.root.single(text[i])
            out += [(self.node_of(e), e[2] & UPPER) for e in elements]
            i += root_length
        return out

    def special(self, name):
        """Returns the root node that a special reset position names (UTS #35, "Special-Purpose Elements")."""
        order = []
        node = 0
        while node != -1:
            if not self.tailored[node] and node not in self.boundaries:
                order.append(node)
            node = self.next[node]
        w = self.weights
        first_variable = self.root.first_variable
        last_variable = self.root.last_variable

        def find(predicate, last):
            chosen = [n for n in order if predicate(w[n])]
            return chosen[-1] if last else chosen[0]

        kind = name.split()
        last = kind[0] == "last"
        what = " ".join(kind[1:])
        if what == "tertiary ignorable":
            return find(lambda e: e == (0, 0, 0), last)
        if what == "secondary ignorable":
            # The root has no secondary ignorable element; the position is a constructed one's, whose tertiary weight
            # is above the tertiary weights of the other elements, as FractionalUCA constructs it.
            if not any(w[n][0] == 0 and w[n][1] == 0 and w[n][2] != 0 for n in order):
                top = max(w[n][2] for n in order if w[n][1] != 0)
                return self.node_of((0, 0, (top + TERTIARY_LIMIT) // 2))
            return find(lambda e: e[0] == 0 and e[1] == 0 and e[2] != 0, last)
        if what == "primary ignorable":
            return find(lambda e: e[0] == 0 and e[1] != 0, last)
        if what == "variable":
            return find(lambda e: first_variable <= e[0] <= last_variable, last)
        if what == "regular":
            return find(lambda e: e[0] > last_variable and e[0] >> 16 < 0xFB00, last)
        if what == "implicit":
            return find(lambda e: 0xFB00 <= e[0] >> 16 < 0xFFF0, last)
        if what == "trailing":
            return find(lambda e: e[0] >> 16 >= 0xFFF0, last)
        raise SystemExit("collation: no special position [%s]" % name)

    def apply(self, rules):
        """Reads the tokens of `rules`, whose imports are resolved."""
        toks = tokens(rules)
        i = 0
        current = []         # the elements of the last string, whose last element's node the next relation follows
        prefix = []          # the elements of the reset's string before its last
        before = None        # the level of [before n], until the first relation reads it
        while i < len(toks):
            t = toks[i]
            if t.kind == "setting":
                self.setting(t.value)
                i += 1
                continue
            if t.kind == "reset":
                i += 1
                before = None
                if i < len(toks) and toks[i].kind == "setting" and toks[i].value.startswith("before"):
                    before = int(toks[i].value.split()[1])
                    i += 1
                if toks[i].kind == "setting":
                    current = [(self.special(toks[i].value), 0)]
                else:
                    current = self.elements(nfd(toks[i].value))
                prefix = current[:-1]
                i += 1
                continue
            if t.kind != "relation":
                raise SystemExit("collation: unexpected %s in rules" % t.kind)
            level = t.value
            i += 1
            context = []
            if i + 1 < len(toks) and toks[i + 1].kind == "|":
                context = nfd(toks[i].value)
                i += 2
            text = toks[i]
            i += 1
            extension = []
            if i < len(toks) and toks[i].kind == "/":
                extension = nfd(toks[i + 1].value)
                i += 2
            if t.star:
                strings = []
                cps = text.value
                k = 0
                while k < len(cps):
                    if k in text.ranges and strings and k + 1 < len(cps):
                        first = strings[-1][0] + 1
                        strings += [[c] for c in range(first, cps[k + 1] + 1)]
                        k += 2
                        continue
                    strings.append([cps[k]])
                    k += 1
            else:
                strings = [text.value]
            for s in strings:
                s = nfd(s)
                case = UPPER if unicodedata.category(chr(s[0]))[:2] in ("Lu", "Lt") else 0
                if level == 0 or level == 4:
                    # An identity, and a quaternary difference, which no level that this collator weighs tells apart,
                    # take the elements of the string before.
                    elements = list(current)
                else:
                    if before is not None:
                        node = self.insert_before(current[-1][0], level)
                        before = None
                    else:
                        node = self.insert_after(current[-1][0], level)
                    current = prefix + [(node, case)]
                    elements = list(current)
                if extension:
                    elements = elements + self.elements(extension)
                self.strings[(tuple(context), tuple(s))] = elements
                self.by_first[s[0]][(tuple(context), tuple(s))] = elements

    def setting(self, text):
        words = text.split(None, 1)
        name = words[0]
        rest = words[1] if len(words) > 1 else ""
        if name == "caseFirst":
            self.settings["caseFirst"] = rest
        elif name == "backwards":
            self.settings["backwards"] = rest == "2"
        elif name == "alternate":
            self.settings["alternate"] = rest
        elif name == "caseLevel":
            self.settings["caseLevel"] = rest == "on"
        elif name == "numericOrdering":
            self.settings["numeric"] = rest == "on"
        elif name == "reorder":
            self.reorder = rest.split()
        elif name == "suppressContractions":
            self.suppressed |= unicode_set(rest)
        elif name in ("normalization", "optimize", "strength", "hiraganaQ", "maxVariable"):
            pass
        else:
            raise SystemExit("collation: no setting [%s]" % text)

    def spread(self):
        """Gives each tailored node its weights, spread evenly over the gaps between the root's weights at each
        level."""
        w = self.weights
        tailored = self.tailored

        # The weights that the root uses at the secondary and tertiary levels: those of the untailored nodes, which are
        # the root's and those that node_of adds. A tailored weight stays between the root's weights on either side of
        # it, so that it compares with the weights of other elements as its neighbors do.
        secondary_weights, tertiary_weights, ignorable_floor = self.root_levels
        if self.added:
            secondary_weights = sorted(set(secondary_weights) | {w[n][1] for n in self.added})
            tertiary_weights = sorted(set(tertiary_weights) | {w[n][2] for n in self.added})
            # The tertiary weights of secondary ignorable elements are above those of the other elements
            # (FractionalUCA, "[first secondary ignorable]"), so that one sorts after the common weight of a character
            # without it.
            ignorable_floor = max([ignorable_floor] + [w[n][2] for n in self.added if w[n][1] != 0])

        def bounds(weights, lower, upper, limit):
            """Returns the gap for the weights between `lower` and `upper`, either None at the group's edge."""
            if lower is None:
                k = bisect.bisect_left(weights, upper) if upper is not None else len(weights)
                lower = weights[k - 1] if k > 0 else 0
            k = bisect.bisect_right(weights, lower)
            if k < len(weights) and (upper is None or weights[k] < upper):
                upper = weights[k]
            return lower, upper if upper is not None else limit

        def allocate(runs, lower, upper, assign, level):
            count = len(runs)
            step = (upper - lower) // (count + 1)
            if level == 1:
                step &= ~1
            elif self.root.measuring:
                self.root.needs[(level, lower)] = max(self.root.needs[(level, lower)], count)
                step = max(step, 1)
            if step < 1:
                raise SystemExit("collation: no room for %d weights between %#x and %#x" % (count, lower, upper))
            for k, item in enumerate(runs):
                assign(item, lower + step * (k + 1))

        # Primary groups: each begins at a node of primary strength, or at the list's first node. A group's primary is
        # that of its first untailored node; a group of tailored nodes alone has none until it is allocated. A group
        # without a tailored node keeps the root's weights, so only the groups of the tailored nodes are found, from
        # those nodes, and the groups beside them that bound the primaries they are allocated.
        strength = self.strength
        following = self.next
        preceding = self.prev

        def group_start(n):
            while n != 0 and strength[n] != 1:
                n = preceding[n]
                assert n != -1, "collation: a node before the list's first"
            return n

        def group_of(start):
            """Returns the nodes of the group that begins at `start`, and its primary or None."""
            nodes = [start]
            n = following[start]
            while n != -1 and strength[n] != 1:
                nodes.append(n)
                n = following[n]
            return nodes, next((w[n][0] for n in nodes if not tailored[n]), None)

        def neighbor(start, step):
            """Returns the start of the group before (step -1) or after (step 1) the one that begins at `start`, or
            None at the list's edge."""
            if step < 0:
                return group_start(preceding[start]) if start != 0 else None
            n = following[start]
            while n != -1 and strength[n] != 1:
                n = following[n]
            return n if n != -1 else None

        groups = {}         # by its first node: [nodes, primary]
        found = set()       # the nodes of the groups found from the tailored nodes
        for node in range(self.root_count, len(w)):
            if tailored[node] and node not in found:
                start = group_start(node)
                groups[start] = list(group_of(start))
                found.update(groups[start][0])
        for start in list(groups):
            if groups[start][1] is not None:
                continue
            # The run of groups without a primary that this one is in, and the primaries of the groups either side.
            run = [start]
            bounds_of = []
            for step in (-1, 1):
                at = neighbor(start, step)
                while at is not None:
                    if at not in groups:
                        groups[at] = list(group_of(at))
                    if groups[at][1] is not None:
                        break
                    run.insert(0, at) if step < 0 else run.append(at)
                    at = neighbor(at, step)
                bounds_of.append(groups[at][1] if at is not None else (0 if step < 0 else 1 << 32))
            allocate(run, bounds_of[0], bounds_of[1], lambda at, v: groups[at].__setitem__(1, v), 1)
        for group, primary in groups.values():
            # A group without a tailored node keeps the root's weights.
            if not any(tailored[n] for n in group):
                continue
            # Secondary subgroups: each begins at a node of secondary or stronger strength.
            subgroups = []
            for n in group:
                if not subgroups or self.strength[n] <= 2:
                    subgroups.append([n])
                else:
                    subgroups[-1].append(n)
            secondaries = [None] * len(subgroups)
            for k, sub in enumerate(subgroups):
                known = [w[n][1] for n in sub if not self.tailored[n]]
                if known:
                    secondaries[k] = known[0]
            if all(s is None for s in secondaries):
                secondaries[0] = self.root.common_secondary if primary != 0 else secondaries[0]
            k = 0
            while k < len(subgroups):
                if secondaries[k] is not None:
                    k += 1
                    continue
                start = k
                while k < len(subgroups) and secondaries[k] is None:
                    k += 1
                lower, upper = bounds(secondary_weights, secondaries[start - 1] if start > 0 else None,
                                      secondaries[k] if k < len(subgroups) else None, SECONDARY_LIMIT)
                allocate(list(range(start, k)), lower, upper, lambda i, v: secondaries.__setitem__(i, v), 2)
            for k, sub in enumerate(subgroups):
                tertiaries = [w[n][2] if not self.tailored[n] else None for n in sub]
                if all(t is None for t in tertiaries):
                    tertiaries[0] = self.root.common_tertiary
                j = 0
                while j < len(sub):
                    if tertiaries[j] is not None:
                        j += 1
                        continue
                    start = j
                    while j < len(sub) and tertiaries[j] is None:
                        j += 1
                    lower = tertiaries[start - 1] if start > 0 else None
                    if primary == 0 and secondaries[k] == 0 and lower is not None:
                        lower = max(lower, ignorable_floor)
                    lower, upper = bounds(tertiary_weights, lower, tertiaries[j] if j < len(sub) else None,
                                          TERTIARY_LIMIT)
                    allocate(list(range(start, j)), lower, upper, lambda i, v: tertiaries.__setitem__(i, v), 3)
                for j, n in enumerate(sub):
                    if self.tailored[n]:
                        w[n] = (primary, secondaries[k], tertiaries[j])

    def element(self, node, case):
        p, s, t = self.weights[node]
        return (p, s, t | case if t else t)


def difference(a, b):
    """Returns the strongest level at which root elements `a` and `b` differ: 1, 2 or 3."""
    if a[0] != b[0]:
        return 1
    if a[1] != b[1]:
        return 2
    return 3


def root_nodes(root_data, groups):
    """Returns the root's elements as the nodes of a tailoring's list, sorted, {element: node}, and the nodes of the
    boundaries of the reordering groups `groups` (reorder_groups) between root primaries: the completely ignorable
    element first, and each distinct element of the root and each boundary once. No element is a boundary's. Also
    returns the weights that the nodes use, for Builder.spread: their secondary weights and their tertiary weights,
    sorted, and the greatest tertiary weight of a node that is not secondary ignorable; and each node's strength
    relative to the node before it."""
    keys = {(0, 0, 0)}
    for elements in root_data.all_elements():
        for p, s, t in root_data.wide(elements):
            keys.add((p, s, t & ~UPPER))
    boundaries = {(first, root_data.common_secondary, root_data.common_tertiary) for codes, first, _ in groups
                  if first & 0xffff and "Hani" not in codes} - keys
    nodes = sorted(keys | boundaries)
    levels = (sorted({s for _, s, _ in nodes}), sorted({t for _, _, t in nodes}),
              max(t for _, s, t in nodes if s != 0))
    strengths = [0] + [difference(nodes[i - 1], nodes[i]) for i in range(1, len(nodes))]
    return (nodes, {k: i for i, k in enumerate(nodes) if k not in boundaries}, {nodes.index(b) for b in boundaries},
            levels, strengths)


# ----------------------------------------------------------------------------------------------------------------------
# The rules of each collation

def bcp47_names():
    """Returns {CLDR type or alias: BCP 47 type} of the collation keyword."""
    text = open(os.path.join(cldr.CLDR, "common", "bcp47", "collation.xml"), encoding="utf-8").read()
    body = re.search(r'<key name="co"[^>]*>(.*?)</key>', text, re.S).group(1)
    out = {}
    for attributes in re.findall(r"<type ([^>]*?)/?>", body):
        fields = dict(re.findall(r'(\w+)="([^"]*)"', attributes))
        out[fields["name"]] = fields["name"]
        for alias in fields.get("alias", "").split():
            out[alias] = fields["name"]
    return out


def collation_defaults():
    """Returns {CLDR file id: BCP 47 type} of the files that name their locales' default collation."""
    names = bcp47_names()
    out = {}
    for file in sorted(os.listdir(COLLATION)):
        if file.endswith(".xml"):
            default = ElementTree.parse(os.path.join(COLLATION, file)).getroot().find(".//defaultCollation")
            if default is not None:
                out[file[:-4]] = names.get(default.text, default.text)
    return out


# The blocks of the unified ideographs in the order that the radical-stroke order takes them where their radicals and
# strokes are the same: the order that Unicode added them in, the compatibility block's unified ideographs last.
IDEOGRAPH_BLOCKS = ((0x4E00, 0x9FFF), (0x3400, 0x4DBF), (0x20000, 0x2A6DF), (0x2A700, 0x2B73F), (0x2B740, 0x2B81F),
                    (0x2B820, 0x2CEAF), (0x2CEB0, 0x2EBEF), (0x30000, 0x3134F), (0x31350, 0x323AF),
                    (0x2EBF0, 0x2EE5F), (0x323B0, 0x3347F), (0xF900, 0xFAFF))


def radical_stroke_order():
    """Returns the unified ideographs in the radical-stroke order of CLDR's unihan collation, as ICU's data has it: by
    the radical and the residual strokes of their first kRSUnicode value (UAX #38), a negative count as none, then a
    simplified radical after the traditional one, then the block (IDEOGRAPH_BLOCKS), then the code point. A
    compatibility ideograph that decomposes takes its decomposition's place, and is not listed."""
    keys = []
    with open(os.path.join(UCD, "Unihan_IRGSources.txt"), encoding="utf-8") as f:
        for line in f:
            if not line.startswith("U+"):
                continue
            code, field, value = line.rstrip("\n").split("\t")
            if field != "kRSUnicode":
                continue
            cp = int(code[2:], 16)
            if unicodedata.decomposition(chr(cp)):
                continue
            radical, strokes = value.split()[0].split(".")
            block = next(i for i, (a, b) in enumerate(IDEOGRAPH_BLOCKS) if a <= cp <= b)
            keys.append((int(radical.rstrip("'")), max(int(strokes), 0), radical.count("'"), block, cp))
    return [k[-1] for k in sorted(keys)]


def collation_rules():
    """Returns {(CLDR file id, BCP 47 type): rules} for each collation of CLDR's collation data, its type named as BCP
    47 names it, or as CLDR does for a private type. A collation's short alternate, which leaves out the characters
    that text rarely holds, as Chinese's leave out most of the Han characters past the Basic Multilingual Plane, takes
    the place of its full form, as ICU's data takes it. A collation whose draft status is below `contributed` is left
    out, as CLDR's other values are (cldr.ACCEPTED). The root's private unihan collation, which lists only the index
    characters of its radicals, orders the unified ideographs first (radical_stroke_order)."""
    names = bcp47_names()
    out = {}
    short = set()
    for file in sorted(os.listdir(COLLATION)):
        if not file.endswith(".xml"):
            continue
        tree = ElementTree.parse(os.path.join(COLLATION, file))
        for collation in tree.getroot().iter("collation"):
            alt = collation.get("alt")
            if alt not in (None, "short") or collation.get("draft") not in cldr.ACCEPTED:
                continue
            kind = collation.get("type")
            kind = names.get(kind, kind)
            key = (file[:-4], kind)
            if alt is None and key in short:
                continue
            if alt == "short":
                short.add(key)
            out[key] = "".join(cr.text or "" for cr in collation.iter("cr"))
    order = "".join(chr(cp) for cp in radical_stroke_order())
    out[("root", "private-unihan")] = "&[last regular]<*" + order + "\n" + out[("root", "private-unihan")]
    return out


def file_of(tag):
    """Returns the CLDR file id of an import's BCP 47 locale, as `und` is `root` and `sr-Latn` is `sr_Latn`."""
    return "root" if tag == "und" else tag.replace("-", "_")


def resolve(all_rules, key, seen=()):
    """Returns the rules of `key`, (file, type), with each [import] replaced by the rules that it names."""
    if key in seen:
        raise SystemExit("collation: %s imports itself" % (key,))
    rules = all_rules.get(key)
    if rules is None:
        raise SystemExit("collation: no rules for %s" % (key,))

    def replace(m):
        source = m.group(1).strip()
        locale, _, kind = source.partition("-u-co-")
        names = bcp47_names()
        target = (file_of(locale), names.get(kind, kind) if kind else "standard")
        return resolve(all_rules, target, seen + (key,))

    return re.sub(r"\[import ([^\]]+)\]", replace, rules)


# ----------------------------------------------------------------------------------------------------------------------
# Tables

class Tables:
    """A tailoring's tables: its characters' values, sorted, and the pools of elements and of contractions' and
    prefixes' blocks that the values name."""

    def __init__(self, root_data):
        self.root = root_data
        self.unsafe = [0, 0]
        self.characters = []
        self.elements = []
        self.runs = {}
        self.pool = []

    def value(self, elements):
        """Returns the value of a list of elements, each (primary, secondary, tertiary)."""
        if len(elements) == 1:
            p, s, t = elements[0]
            if s == self.root.common_secondary and t == self.root.common_tertiary and p % 2 == 0 and p != 0:
                return p >> 1
        key = tuple(p << 32 | s << 16 | t for p, s, t in elements)
        if key not in self.runs:
            self.runs[key] = len(self.elements)
            self.elements.extend(key)
        assert len(key) <= TAILORED_LENGTH_MASK and self.runs[key] < 1 << 24
        return TAILORED_INDIRECT | TAILORED_RUN | self.runs[key] << TAILORED_OFFSET_SHIFT | len(key)

    def block(self, kind, default, entries):
        """Returns the value of a block of the pool: the default value, the number of entries, and each entry, the
        longest first: the number of its code points, its code points, and its value."""
        at = len(self.pool)
        self.pool += [default, len(entries)]
        for cps, value in sorted(entries, key=lambda e: (-len(e[0]), e[0])):
            self.pool += [len(cps), *cps, value]
        return TAILORED_INDIRECT | kind | at


def unsafe_ascii(strings):
    """Returns the ASCII code points that begin or continue a string of `strings`, each a tuple of code points, before
    its last, as two 64-bit words: those after which a comparison of two strings may not begin, since a string of
    elements may span them."""
    words = [0, 0]
    for string in strings:
        for cp in string[:-1]:
            if cp < 0x80:
                words[cp >> 6] |= 1 << (cp & 63)
    return words


def case_bits(root_data, text, weights):
    """Returns the elements `weights` of a tailored string `text`, code points in NFD, with their case, as ICU's
    CollationBuilder sets it: each element with a primary weight takes the case of the root's element of the string in
    its place, and the last takes mixed case where the root's elements past it differ; an element of a tertiary weight
    alone is uppercase; and any other has no case."""
    tailored = sum(1 for p, s, t in weights if p != 0)
    cases = []
    if tailored > 0:
        last = 0
        primaries = 0
        for p, s, t in root_data.elements(list(text)):
            if p == 0:
                continue
            primaries += 1
            case = UPPER if t & UPPER else 0
            if primaries < tailored:
                cases.append(case)
            elif primaries == tailored:
                last = case
            elif case != last:
                last = MIXED
                break
        if primaries >= tailored:
            cases.append(last)
    out = []
    for p, s, t in weights:
        t &= ~(UPPER | MIXED)
        if p != 0:
            t |= cases.pop(0) if cases else 0
        elif s == 0 and t != 0:
            t |= UPPER
        out.append((p, s, t))
    return out


def build_tables(builder):
    """Returns the tables of a built tailoring."""
    root_data = builder.root
    tables = Tables(root_data)
    # The strings without a prefix, and those after each prefix, as {first character: {the characters after it:
    # elements}}, the empty tuple for the character alone.
    plain = collections.defaultdict(dict)
    prefixed = collections.defaultdict(lambda: collections.defaultdict(dict))
    for (context, text), elements in builder.strings.items():
        weights = case_bits(root_data, text, [builder.element(n, 0) for n, _ in elements])
        if context:
            prefixed[text[0]][context][text[1:]] = weights
        else:
            plain[text[0]][text[1:]] = weights

    def with_root(cp, strings):
        """Returns `strings` of `cp`, with the root's contractions of `cp` that they do not replace, unless the
        tailoring suppresses them, and the root's elements of `cp` alone if they lack them."""
        out = dict(strings)
        if cp in root_data.contractions and cp not in builder.suppressed:
            for rest, elements in root_data.contractions[cp].items():
                out.setdefault(rest, root_data.wide(elements))
        out.setdefault((), root_data.single(cp))
        return out

    def value_of(strings):
        """Returns the value of a character's strings: its elements alone, and a block of its contractions."""
        value = tables.value(strings[()])
        entries = [(rest, tables.value(e)) for rest, e in strings.items() if rest]
        if entries:
            value = tables.block(TAILORED_CONTRACTION, value, entries)
        return value

    values = {}
    starters = set(plain) | set(prefixed) | {cp for cp in builder.suppressed if cp in root_data.contractions}
    contracted = [(cp,) + rest for cp in starters for strings in [with_root(cp, plain.get(cp, {}))] +
                  [with_root(cp, s) for s in prefixed.get(cp, {}).values()] for rest in strings if rest]
    tables.unsafe = unsafe_ascii(contracted)
    for cp in sorted(starters):
        value = value_of(with_root(cp, plain.get(cp, {})))
        if cp in prefixed:
            entries = []
            for context, strings in prefixed[cp].items():
                entries.append((tuple(reversed(context)), value_of(with_root(cp, strings))))
            value = tables.block(TAILORED_PREFIX, value, entries)
        values[cp] = value
    tables.characters = sorted(values.items())
    return tables


# ----------------------------------------------------------------------------------------------------------------------
# Files

ROOT_HEADER = """
// The root collation (UTS #35, "Root Collation"): each character's collation elements and the contractions that begin
// with it, from CLDR's allkeys_CLDR.txt, and the ranges whose characters take implicit weights (UTS #10, "Implicit
// Weights").

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A collation element in 30 bits, its weights as allkeys_CLDR.txt writes them: its primary weight in bits 14-29, its
// secondary in bits 5-13 and its tertiary in bits 0-4.
constexpr uint32_t kIntlCollationPrimaryShift = 14;
constexpr uint32_t kIntlCollationSecondaryShift = 5;
constexpr uint32_t kIntlCollationSecondaryMask = 0x1ff;
constexpr uint32_t kIntlCollationTertiaryMask = 0x1f;

// A character's value: 0 for none, a collation element if kIntlCollationIndirect is clear, a run of
// kIntlCollationElements if kIntlCollationIndirect alone is set, its offset above kIntlCollationOffsetShift and its
// length below, or the offset in kIntlCollationContractions of the contractions that begin with it if
// kIntlCollationContraction is set too.
constexpr uint32_t kIntlCollationIndirect = 0x80000000;
constexpr uint32_t kIntlCollationContraction = 0x40000000;
constexpr uint32_t kIntlCollationOffsetShift = 5;
constexpr uint32_t kIntlCollationLengthMask = 0x1f;

// Returns a character's value.
uint32_t intlCollationValue(uint32_t codePoint);

// The runs of collation elements that the values name.
extern const uint32_t kIntlCollationElements[%(elements)d];

// The contractions that begin with each character that begins one: the value of the character alone, the number of its
// contractions, and each contraction, the longest first: the number of the characters after the first, those
// characters, and the contraction's value, which is not a contraction's.
extern const uint32_t kIntlCollationContractions[%(contractions)d];

// A range of characters that take implicit weights, sorted. A range of Han characters' primary weight is its base plus
// a character's bits above 15, and its second element's primary weight a character's 15 bits below with bit 15 set.
// Another range's is its base, and its second element's the character's offset from `offset` with bit 15 set.
struct IntlCollationImplicit {
    uint32_t first;
    uint32_t last;
    uint32_t offset;
    uint16_t base;
    bool han;
};

// The ranges. A character in none takes the base 0xfbc0 as Han characters do.
constexpr uint32_t kIntlCollationImplicitCount = %(implicits)d;
extern const IntlCollationImplicit kIntlCollationImplicits[kIntlCollationImplicitCount];

// The weights that the root's secondary and tertiary weights map to, which leave room after each for the weights that
// tailorings put there.
extern const uint16_t kIntlCollationSecondaries[%(secondaries)d];
extern const uint16_t kIntlCollationTertiaries[%(tertiaries)d];

// The common secondary and tertiary weights, as the root's map them.
constexpr uint16_t kIntlCollationCommonSecondary = %(common_secondary)#x;
constexpr uint16_t kIntlCollationCommonTertiary = %(common_tertiary)#x;

// The ASCII code points that begin or continue a contraction of the root before its last, by bit.
constexpr uint64_t kIntlCollationUnsafe[2] = {%(unsafe0)#xull, %(unsafe1)#xull};

// The first and last primary weights of variable elements, as the runtime holds them: an element whose primary weight
// is between them is variable.
constexpr uint32_t kIntlCollationFirstVariable = %(first_variable)#x;
constexpr uint32_t kIntlCollationLastVariable = %(last_variable)#x;

// The primary weight of U+FFFE, which separates the parts of a string that weigh one after the other.
constexpr uint32_t kIntlCollationSeparator = %(separator)#x;

} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""

TAILORING_HEADER = """
// The tailorings of the root collation (UTS #35, "Collation Tailorings"), each built from a collation's rules, and the
// collations of each data locale: the types of its language's collations beside the standard and search collations,
// and the tailoring of each. A tailoring of a language that the build drops is null.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A tailored character's value: zero for a character that the tailoring does not change. A value with
// kIntlTailoredIndirect clear is an element of the common secondary and tertiary weights, whose primary weight is the
// value shifted up by one. Otherwise its kind says what it names: a run of the tailoring's elements, its offset above
// kIntlTailoredOffsetShift and its length below, or the offset in the tailoring's pool of a block of the contractions
// that begin with the character, or of the prefixes that it may follow. A block holds a value, the character's without
// any of its entries, the number of its entries, and each entry, the longest first: the number of its code points, its
// code points, and its value. A contraction's entries list the characters after the first, and their values name no
// block. A prefix's entries list the characters before it, the nearest first, and their values, as its first value, may
// name a block of contractions.
constexpr uint32_t kIntlTailoredBlockSize = %(block)d;
constexpr uint32_t kIntlTailoredIndirect = 0x80000000;
constexpr uint32_t kIntlTailoredKind = 0x60000000;
constexpr uint32_t kIntlTailoredRun = 0x00000000;
constexpr uint32_t kIntlTailoredContraction = 0x20000000;
constexpr uint32_t kIntlTailoredPrefix = 0x40000000;
constexpr uint32_t kIntlTailoredOffsetShift = 5;
constexpr uint32_t kIntlTailoredLengthMask = 0x1f;
constexpr uint32_t kIntlTailoredOffsetMask = 0x1fffffff;

// A range of primary weights that a tailoring's reordering moves: those from `first`, up to `end`, move by `delta`,
// modulo 2^32.
struct IntlCollationReorder {
    uint32_t first;
    uint32_t end;
    uint32_t delta;
};

// The characters of a tailoring whose primary weights step evenly, as those of the Han characters that it orders do: a
// character's rank, the leaf of `leaves` that `blocks` names for its run of kIntlTailoredBlockSize code points from
// `first`, with the bit of `high` for its place in the run above, if `high` is not null, gives its primary weight,
// `lower` plus `step` times the rank, and the common secondary and tertiary weights. A rank of zero is none.
struct IntlTailoredRanks {
    uint32_t lower;
    uint32_t step;
    uint32_t first;
    uint32_t blockCount;
    const uint16_t* blocks;
    const uint16_t* leaves;
    const uint32_t* PR_NULLABLE high;
};

// A tailoring: its characters' values, from the code point `first`, each run of kIntlTailoredBlockSize code points the
// leaf of `leaves` that `blocks` names, a code point outside the blocks having none, and the characters that `ranks`
// holds instead; its elements, each a primary
// weight in the upper 32 bits, a secondary weight and a tertiary weight; its pool of blocks; its reordering; the ASCII
// code points that begin or continue a contraction before its last, by bit; the most code points of a prefix that a
// character may follow; and its settings, a case first and an alternate of PrCaseFirst and PrIntlCollationAlternate,
// None and Default if the rules set none.
struct IntlTailoring {
    uint32_t first;
    uint32_t blockCount;
    const uint16_t* blocks;
    const uint32_t* leaves;
    const IntlTailoredRanks* PR_NULLABLE ranks;
    const uint64_t* elements;
    const uint32_t* pool;
    const IntlCollationReorder* PR_NULLABLE reorders;
    uint32_t reorderCount;
    uint64_t unsafe[2];
    uint8_t prefixLength;
    uint8_t caseFirst;
    uint8_t alternate;
    bool backwards;
    bool caseLevel;
    bool numeric;
};

// The tailorings, by index, and the index of the root collation, which none tailors.
constexpr uint32_t kIntlTailoringCount = %(tailorings)d;
extern const IntlTailoring* PR_NONNULL const kIntlTailorings[kIntlTailoringCount];
constexpr uint16_t kIntlTailoringRoot = 0xffff;

// A collation of a locale beside its standard one: its PrCollation, and its tailoring.
struct IntlLocaleCollation {
    uint8_t collation;
    uint16_t tailoring;
};

// The collations of the locales, each locale's run in the order of their types.
extern const IntlLocaleCollation kIntlCollationList[%(collations)d];

// The collations of each data locale, by the locale's index, and root's last, as kIntlRootLocale indexes it: the run
// of its collations in kIntlCollationList, and the tailorings of its standard collation and of its search collation.
struct IntlLocaleCollations {
    uint16_t offset;
    uint8_t count;
    uint16_t standard;
    uint16_t search;
};
extern const IntlLocaleCollations kIntlLocaleCollations[%(locales)d + 1];

// The collations that any locale has, in the order of their types.
constexpr uint32_t kIntlAvailableCollationCount = %(available)d;
extern const uint8_t kIntlAvailableCollations[kIntlAvailableCollationCount];

} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def root_files(root_data, generated):
    singles, contractions = root_data.singles, root_data.contractions

    def element(e):
        p, s, t, v = e
        assert p <= 0xFFFF and s <= 0x1FF and t <= 0x1F, e
        return p << 14 | s << 5 | t

    pool = []
    runs = {}

    def value(elements):
        if len(elements) == 1 and element(elements[0]) != 0:
            return element(elements[0])
        key = tuple(element(e) for e in elements)
        if key not in runs:
            runs[key] = len(pool)
            pool.extend(key)
        assert len(key) <= 0x1F and runs[key] < 1 << 25
        return 0x80000000 | runs[key] << 5 | len(key)

    values = [0] * (gen_unicode.MAX_CODE_POINT + 1)
    for cp, elements in singles.items():
        values[cp] = value(elements)
    contraction_pool = []
    for first in sorted(contractions):
        entries = sorted(contractions[first].items(), key=lambda e: (-len(e[0]), e[0]))
        at = len(contraction_pool)
        contraction_pool += [values[first], len(entries)]
        for rest, elements in entries:
            contraction_pool += [len(rest), *rest, value(elements)]
        values[first] = 0xC0000000 | at
    implicits = root_data.implicits
    root_unsafe = unsafe_ascii([(first,) + rest for first in contractions for rest in contractions[first]])
    header = [generated, ROOT_HEADER % {"elements": len(pool), "contractions": len(contraction_pool),
                                        "implicits": len(implicits), "last_variable": root_data.last_variable,
                                        "unsafe0": root_unsafe[0], "unsafe1": root_unsafe[1],
                                        "first_variable": root_data.first_variable,
                                        "separator": root_data.separator,
                                        "secondaries": ROOT_SECONDARIES, "tertiaries": ROOT_TERTIARIES,
                                        "common_secondary": root_data.common_secondary,
                                        "common_tertiary": root_data.common_tertiary}]
    leaf = (1 << gen_unicode.STAGE_LEAF_BITS) - 1
    middle = (1 << gen_unicode.STAGE_MIDDLE_BITS) - 1
    source = [generated, '\n#include "intl/src/intl_collation_root_data.h"\n\nnamespace pr_impl {\n\nnamespace {\n\n',
              gen_unicode.staged("CollationRoot", values, "uint32_t", "0x%x", 8),
              "\n} // namespace\n\nuint32_t intlCollationValue(uint32_t codePoint) {\n"
              "    uint32_t c = codePoint <= 0x%x ? codePoint : 0x%x;\n"
              "    uint32_t leaf = kCollationRootMiddle[uint32_t(kCollationRootTop[c >> %d]) << %d | (c >> %d & 0x%x)];\n"
              "    return kCollationRootLeaves[leaf << %d | (c & 0x%x)];\n}\n"
              % (gen_unicode.MAX_CODE_POINT, gen_unicode.MAX_CODE_POINT,
                 gen_unicode.STAGE_LEAF_BITS + gen_unicode.STAGE_MIDDLE_BITS, gen_unicode.STAGE_MIDDLE_BITS,
                 gen_unicode.STAGE_LEAF_BITS, middle, gen_unicode.STAGE_LEAF_BITS, leaf),
              gen_common.table("const uint32_t kIntlCollationElements[%d]" % len(pool), ["0x%x" % e for e in pool], 8),
              gen_common.table("const uint32_t kIntlCollationContractions[%d]" % len(contraction_pool),
                               ["0x%x" % e for e in contraction_pool], 8),
              gen_common.table("const IntlCollationImplicit kIntlCollationImplicits[kIntlCollationImplicitCount]",
                               ["{0x%x, 0x%x, 0x%x, 0x%x, %s}" % (a, b, o, base, "true" if han else "false")
                                for a, b, o, base, han in implicits], 2),
              gen_common.table("const uint16_t kIntlCollationSecondaries[%d]" % ROOT_SECONDARIES,
                               ["0x%x" % w for w in root_data.secondaries], 8),
              gen_common.table("const uint16_t kIntlCollationTertiaries[%d]" % ROOT_TERTIARIES,
                               ["0x%x" % w for w in root_data.tertiaries], 8),
              "\n} // namespace pr_impl\n"]
    print("root collation: %d characters, %d elements in runs, %d words of contractions, %d implicit ranges"
          % (len(singles), len(pool), len(contraction_pool), len(implicits)))
    return header, source


CASE_FIRST = {"upper": "PrCaseFirst_Upper", "lower": "PrCaseFirst_Lower", "off": "PrCaseFirst_Off"}
ALTERNATE = {"shifted": "PrIntlCollationAlternate_Shifted", "non-ignorable": "PrIntlCollationAlternate_NonIgnorable"}


# The fewest characters whose primary weights step evenly that a tailoring holds by rank (IntlTailoredRanks).
RANKED_MIN = 1024


def ranks_of(values):
    """Returns the characters of `values`, {code point: value}, whose values are elements of the common secondary and
    tertiary weights with primary weights that step evenly, as (lower, step, {code point: rank}) for the primary weight
    lower + step * rank, or None if fewer than RANKED_MIN do. The step is the most common between the primary weights,
    which a run of characters that the rules order one after another gives."""
    primaries = sorted({v << 1 for v in values.values() if not v & TAILORED_INDIRECT})
    steps = collections.Counter(b - a for a, b in zip(primaries, primaries[1:]))
    if not steps:
        return None
    step = steps.most_common(1)[0][0]
    lower = next(a - step for a, b in zip(primaries, primaries[1:]) if b - a == step)
    ranked = {}
    for cp, v in values.items():
        p = v << 1
        if not v & TAILORED_INDIRECT and p > lower and (p - lower) % step == 0 and (p - lower) // step < 1 << 17:
            ranked[cp] = (p - lower) // step
    return (lower, step, ranked) if len(ranked) >= RANKED_MIN else None


def staged_blocks(values):
    """Returns `values`, {code point: value}, by block of BLOCK_SIZE code points from the block of the first: (the first
    block's first code point, the leaf of each block, the leaves), each distinct leaf once and the empty leaf first."""
    if not values:
        return 0, [], [(0,) * BLOCK_SIZE]
    first = min(values) // BLOCK_SIZE * BLOCK_SIZE
    count = (max(values) - first) // BLOCK_SIZE + 1
    index = {(0,) * BLOCK_SIZE: 0}
    blocks = []
    for block in range(count):
        leaf = tuple(values.get(first + block * BLOCK_SIZE + i, 0) for i in range(BLOCK_SIZE))
        blocks.append(index.setdefault(leaf, len(index)))
    assert len(index) <= 0x10000
    return first, blocks, sorted(index, key=index.get)


def rank_tables(ranked):
    """Returns the staged tables of a tailoring's ranks, {code point: rank}: (the first block's first code point, the
    leaf of each block, the low 16 bits of the leaves' ranks, and the high bits of each leaf's ranks, or None if no
    rank needs one)."""
    first, blocks, leaves = staged_blocks(ranked)
    high = [sum(1 << i for i, r in enumerate(leaf) if r > 0xffff) for leaf in leaves]
    return first, tuple(blocks), tuple(r & 0xffff for leaf in leaves for r in leaf), tuple(high) if any(high) else None


def ranks_source(name, staged):
    """Returns the definitions of the staged tables of ranks (rank_tables), named `name`."""
    _, blocks, leaves, high = staged
    out = [gen_common.table("const uint16_t k%sBlocks[%d]" % (name, len(blocks)), [str(b) for b in blocks], 16),
           gen_common.table("const uint16_t k%sLeaves[%d]" % (name, len(leaves)), ["0x%x" % r for r in leaves], 8)]
    if high:
        out.append(gen_common.table("const uint32_t k%sHigh[%d]" % (name, len(high)), ["0x%x" % h for h in high], 8))
    return out


def tailoring_source(name, builder, tables, ranks):
    """Returns the definitions of a built tailoring's tables and of its IntlTailoring, named `name`. Its ranks are
    None, or (ranks_of, the staged tables that hold them, rank_tables, and the name of their definitions)."""
    out = []
    values = dict(tables.characters)
    if ranks is not None:
        (lower, step, ranked), staged, shared = ranks
        values = {cp: v for cp, v in values.items() if cp not in ranked}
        first, blocks, _, high = staged
        out.append("\nconst IntlTailoredRanks k%sRanks = {\n    .lower = 0x%x,\n    .step = 0x%x,\n    .first = 0x%x,\n"
                   "    .blockCount = %d,\n    .blocks = k%sBlocks,\n    .leaves = k%sLeaves,\n"
                   "    .high = %s,\n};\n" % (name, lower, step, first, len(blocks), shared, shared,
                                             "k%sHigh" % shared if high else "nullptr"))
    first, blocks, leaves = staged_blocks(values)
    out.append(gen_common.table("const uint16_t k%sBlocks[%d]" % (name, max(len(blocks), 1)),
                                [str(b) for b in blocks] or ["0"], 16))
    out.append(gen_common.table("const uint32_t k%sLeaves[%d]" % (name, len(leaves) * BLOCK_SIZE),
                                ["0x%x" % v for leaf in leaves for v in leaf], 8))
    count = len(blocks)
    elements = tables.elements or [0]
    out.append(gen_common.table("const uint64_t k%sElements[%d]" % (name, len(elements)),
                                ["0x%x" % e for e in elements], 4))
    pool = tables.pool or [0]
    out.append(gen_common.table("const uint32_t k%sPool[%d]" % (name, len(pool)), ["0x%x" % e for e in pool], 8))
    reorders = builder.reorder_ranges
    if reorders:
        out.append(gen_common.table("const IntlCollationReorder k%sReorders[%d]" % (name, len(reorders)),
                                    ["{0x%x, 0x%x, 0x%x}" % r for r in reorders], 2))
    s = builder.settings
    prefix = max((len(context) for context, _ in builder.strings), default=0)
    out.append("\nconst IntlTailoring k%s = {\n"
               "    .first = 0x%x,\n    .blockCount = %d,\n    .blocks = k%sBlocks,\n    .leaves = k%sLeaves,\n"
               "    .ranks = %s,\n"
               "    .elements = k%sElements,\n"
               "    .pool = k%sPool,\n    .reorders = %s,\n    .reorderCount = %d,\n    .unsafe = {%#x, %#x},\n"
               "    .prefixLength = %d,\n"
               "    .caseFirst = %s,\n    .alternate = %s,\n    .backwards = %s,\n    .caseLevel = %s,\n"
               "    .numeric = %s,\n};\n"
               % (name, first, count, name, name, "&k%sRanks" % name if ranks is not None else "nullptr", name, name,
                  "k%sReorders" % name if reorders else "nullptr",
                  len(reorders), tables.unsafe[0], tables.unsafe[1], prefix, CASE_FIRST.get(s.get("caseFirst"), "PrCaseFirst_None"),
                  ALTERNATE.get(s.get("alternate"), "PrIntlCollationAlternate_Default"),
                  "true" if s.get("backwards") else "false", "true" if s.get("caseLevel") else "false",
                  "true" if s.get("numeric") else "false"))
    return out


# ----------------------------------------------------------------------------------------------------------------------
# The collations of each locale

def collation_types(all_rules):
    """Returns the collations of each CLDR file beside its standard and search collations, as {file id: [BCP 47
    type]}: neither a private type nor a deprecated one."""
    deprecated = set()
    text = open(os.path.join(cldr.CLDR, "common", "bcp47", "collation.xml"), encoding="utf-8").read()
    body = re.search(r'<key name="co"[^>]*>(.*?)</key>', text, re.S).group(1)
    for attributes in re.findall(r"<type ([^>]*?)/?>", body):
        fields = dict(re.findall(r'(\w+)="([^"]*)"', attributes))
        if fields.get("deprecated") == "true":
            deprecated.add(fields["name"])
    names = set(bcp47_names().values())
    out = collections.defaultdict(list)
    for (file, kind) in sorted(all_rules):
        if kind in ("standard", "search") or kind.startswith("private-") or kind not in names or kind in deprecated:
            continue
        out[file].append(kind)
    return out


def collation_chain(name, parents):
    """Returns the CLDR ids whose collation data a locale takes, itself first and root last: each one's parent is the
    one that CLDR's parents of collations give, or else its truncation."""
    chain = [name]
    while chain[-1] != "root":
        last = chain[-1]
        chain.append(parents.get(last) or (last.rsplit("_", 1)[0] if "_" in last else "root"))
    return chain


def collation_parents():
    """Returns {CLDR id: parent} of the parents of collations that CLDR's supplemental data gives."""
    root = ElementTree.parse(os.path.join(cldr.SUPPLEMENTAL, "supplementalData.xml")).getroot()
    parents = {}
    for group in root.iter("parentLocales"):
        if group.get("component") == "collations":
            for entry in group.iter("parentLocale"):
                for locale in entry.get("locales").split():
                    parents[locale] = entry.get("parent")
    return parents


def build(root_data, nodes, groups, all_rules, key):
    """Returns the builder and the tables of the tailoring whose rules `key` names."""
    builder = Builder(root_data, nodes)
    builder.apply(resolve(all_rules, key))
    builder.spread()
    builder.reorder_ranges = reorder_ranges(groups, builder.reorder) if builder.reorder else []
    return builder, build_tables(builder)


def tailored_root(keys, all_rules):
    """Returns the root collation whose maps leave room for the weights of the tailorings that `keys` name."""
    measured = Root()
    groups = reorder_groups(measured)
    nodes = root_nodes(measured, groups)
    # Only spreading the weights measures; the tables are not needed.
    for key in keys:
        builder = Builder(measured, nodes)
        builder.apply(resolve(all_rules, key))
        builder.spread()
    secondaries, tertiaries = measured.maps()
    return Root(secondaries, tertiaries)


def files(data, generated, collation_index):
    """Returns the root collation's files and the tailorings' files, as ((header, source), (header, source)), for the
    data locales `data`, [(tag, CLDR id)]. `collation_index(type)` is a BCP 47 type's PrCollation."""
    all_rules = collation_rules()
    types = collation_types(all_rules)
    parents = collation_parents()
    defaults = collation_defaults()

    def first_with(chain, kind):
        for c in chain:
            if (c, kind) in all_rules and (kind != "standard" or all_rules[(c, kind)].strip()):
                return (c, kind)
        return None

    # Each data locale's collations, by the key of the rules that each takes.
    locales = []
    for tag, name in data:
        chain = collation_chain(name, parents)
        # The locale's default collation, which the nearest file of its chain that names one names.
        default = next((defaults[c] for c in chain if c in defaults), "standard")
        standard = first_with(chain, default)
        search = first_with(chain, "search") or ("root", "search")
        kinds = sorted({t for c in chain for t in types.get(c, [])})
        locales.append((standard, search, [(t, first_with(chain, t)) for t in kinds]))
    root_kinds = sorted(types.get("root", []))
    locales.append((None, ("root", "search"), [(t, ("root", t)) for t in root_kinds]))
    keys = sorted({k for s, q, ts in locales for k in [s, q] + [k for _, k in ts] if k is not None})
    index = {k: i for i, k in enumerate(keys)}
    root_data = tailored_root(keys, all_rules)
    groups = reorder_groups(root_data)
    nodes = root_nodes(root_data, groups)
    source = [generated, '\n#include "intl/src/intl_collation_data.h"\n\n#include "pr/intl_collator.h"\n'
              '#include "pr/locale_preferences.h"\n\nnamespace pr_impl {\n\nnamespace {\n']
    # The tailorings' sources, each written once its tailoring is built, so that the run keeps one builder at a time.
    tailorings = []
    # The staged tables of the tailorings' ranks, each distinct one once: the tailorings that order the same characters
    # alike, as those that import the radical-stroke order do, share them.
    shared = {}
    for i, key in enumerate(keys):
        builder, tables = build(root_data, nodes, groups, all_rules, key)
        ranks = ranks_of(dict(tables.characters))
        staged = rank_tables(ranks[2]) if ranks is not None else None
        if staged is not None:
            shared.setdefault(staged, "Ranks%d" % len(shared))
        tailorings.append("\n// %s, %s\n" % key)
        tailorings += tailoring_source("Tailoring%d" % i, builder, tables,
                                       (ranks, staged, shared[staged]) if ranks is not None else None)
        print("collation %s-%s: %d characters, %d elements, %d words of blocks, %d reorderings"
              % (key[0], key[1], len(tables.characters), len(tables.elements), len(tables.pool),
                 len(builder.reorder_ranges)))
    for staged, name in shared.items():
        source += ranks_source(name, staged)
    source += tailorings
    source.append("\n} // namespace\n\nconst IntlTailoring* PR_NONNULL const kIntlTailorings[kIntlTailoringCount] = {\n")
    source += ["    &kTailoring%d,\n" % i for i in range(len(keys))]
    source.append("};\n")
    collation_list = []
    runs = {}
    rows = []
    for (tag, _), (standard, search, kinds) in zip(list(data) + [("root", "root")], locales):
        run = tuple((collation_index(t), index[k]) for t, k in kinds)
        if run not in runs:
            runs[run] = len(collation_list)
            collation_list += run
        rows.append("    {%d, %d, %s, %d}, // %s\n" % (runs[run], len(run),
                                                     index[standard] if standard else "kIntlTailoringRoot",
                                                     index[search], tag))
    source.append("\nconst IntlLocaleCollation kIntlCollationList[%d] = {\n" % max(len(collation_list), 1))
    source += ["    {%d, %d},\n" % c for c in collation_list] or ["    {0, 0},\n"]
    source.append("};\n\nconst IntlLocaleCollations kIntlLocaleCollations[%d + 1] = {\n" % len(data))
    source += rows
    available = sorted({t for _, _, ts in locales for t, _ in ts}, key=collation_index)
    source.append("};\n\nconst uint8_t kIntlAvailableCollations[kIntlAvailableCollationCount] = {\n    %s,\n};\n"
                  % ", ".join(str(collation_index(t)) for t in available))
    source.append("\n} // namespace pr_impl\n")
    header = [generated, TAILORING_HEADER % {"block": BLOCK_SIZE, "tailorings": len(keys),
                                             "collations": max(len(collation_list), 1), "locales": len(data),
                                             "available": len(available)}]
    return root_files(root_data, generated), (header, source)
