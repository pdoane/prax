#!/usr/bin/env python3
"""Generates the data that Prax's shaper reads to shape the scripts whose syllables are reordered
(lib/text/backends/builtin): the class of each character, and an automaton for each grammar of their syllables.

The grammars are those of Microsoft's specifications of the shaping engines, which name the classes:

    universal   https://learn.microsoft.com/typography/script-development/use
    indic       https://learn.microsoft.com/typography/script-development/devanagari, and the other Indic scripts'
    khmer       https://learn.microsoft.com/typography/script-development/khmer
    myanmar     https://learn.microsoft.com/typography/script-development/myanmar

The specifications are loose, and fonts are made for what the engines do. Where the two differ, the grammars and the
classes here have the behavior that HarfBuzz found and records in its sources (src/hb-ot-shaper-*, src/gen-*-table.py).

The classes derive from the Unicode Character Database and, for the universal engine, from Microsoft's additions to it
(https://github.com/microsoft/font-tools/tree/main/USE).
"""

import argparse
import os
import re

from tools.gen import gen_common
from tools.gen import gen_unicode
from tools.gen import unicode_version

BANNER = gen_common.banner(__file__, unicode_version.UCD_URL + "IndicSyllabicCategory.txt",
                           unicode_version.UCD_URL + "IndicPositionalCategory.txt",
                           "https://github.com/microsoft/font-tools/tree/main/USE")

# ----------------------------------------------------------------------------------------------------------------------
# Grammars

# What a syllable is to the shaper, by its number in an automaton's table of accepting states, from one.
KINDS = [
    ("Syllable", "its glyphs are reordered"),
    ("Number", "joined to its neighbors by the topographical features, but not reordered"),
    ("Broken", "a syllable without its base, for which a dotted circle stands in"),
    ("Other", "a character or a sequence that has no syllable's rules"),
]

UNIVERSAL_CLASSES = """O B N GB CGJ ZWNJ WJ SUB H HN HVM R CS IS Sk RK G J SB SE HM HR
FAbv FBlw FPst MAbv MBlw MPst MPre CMAbv CMBlw VAbv VBlw VPst VPre VMAbv VMBlw VMPst VMPre SMAbv SMBlw
FMAbv FMBlw FMPst""".split()

AKSARA_CLASSES = """X C V N H ZWNJ ZWJ M SM SMPst A Placeholder DottedCircle RS MPst Repha Ra CM Symbol CS
VAbv VBlw VPre VPst Robatic Xgroup Ygroup As MH MR MW MY PT VS ML""".split()

# Each grammar: its classes, its definitions, and its syllables in order. The longest syllable that matches is taken,
# and the first of those that match the same characters. `any` is any class.
GRAMMARS = {
    "Universal": (UNIVERSAL_CLASSES, {
        "halant": "H | HVM | IS | Sk",
        "modifiers": "CMAbv* CMBlw* ((halant B | SUB) CMAbv* CMBlw*)*",
        "medials": "MPre? MAbv? MBlw? MPst?",
        "vowels": "VPre* VAbv* VBlw* VPst* | H",
        "vowel_modifiers": "HVM? VMPre* VMAbv* VMBlw* VMPst*",
        "finals": "FAbv* FBlw* FPst*",
        "final_modifiers": "FMAbv* FMBlw* | FMPst?",
        "start": "(R | CS)? (B | GB)",
        "middle": "modifiers medials vowels vowel_modifiers (Sk B)*",
        "standard_tail": "middle finals final_modifiers",
        "virama_tail": "modifiers (IS | RK)",
        "sakot_tail": "middle Sk",
        "symbol_tail": "SMAbv+ SMBlw* | SMBlw+",
        "joiner_tail": "(HN N)* HN",
        "numeral_tail": "(HN N)+",
        "tail": "standard_tail | sakot_tail | symbol_tail | virama_tail",
        "hieroglyph": "SB* G HR? HM? SE*",
    }, [
        ("Syllable", "start virama_tail ZWNJ?"),
        ("Syllable", "start sakot_tail ZWNJ?"),
        ("Syllable", "start standard_tail ZWNJ?"),
        ("Number", "N joiner_tail ZWNJ?"),
        ("Number", "N numeral_tail? ZWNJ?"),
        ("Syllable", "(O | GB | SB) tail? ZWNJ?"),
        ("Other", "hieroglyph (J SB* (G HR? HM? SE*)?)* ZWNJ?"),
        ("Other", "FMPst"),
        ("Broken", "R? (tail | joiner_tail | numeral_tail) ZWNJ?"),
        ("Other", "any"),
    ]),
    "Indic": (AKSARA_CLASSES, {
        "consonant": "C | Ra",
        "modifier": "(ZWNJ? RS)? (N N?)?",
        "joiner": "ZWJ | ZWNJ",
        "reph": "Ra H | Repha",
        "sign": "SM | SMPst",
        "letter": "consonant ZWJ? modifier?",
        "matra": "joiner* (M | sign? MPst) N? H?",
        "tail": "(joiner? sign sign? ZWNJ?)? A*",
        "halant": "(joiner? H (ZWJ N?)?)",
        "syllable": "(halant letter)* CM? (halant | H ZWNJ | matra*) tail",
    }, [
        ("Syllable", "(Repha | CS)? letter syllable"),
        ("Syllable", "reph? V modifier? (ZWJ | syllable)"),
        ("Syllable", "((Repha | CS)? Placeholder | reph? DottedCircle) modifier? syllable"),
        ("Other", "Symbol N? tail"),
        ("Other", "SMPst"),
        ("Broken", "reph? modifier? syllable"),
        ("Other", "any"),
    ]),
    "Khmer": (AKSARA_CLASSES, {
        "consonant": "C | Ra | V",
        "joiner": "ZWJ | ZWNJ",
        "letter": "consonant (joiner? Robatic)?",
        "signs": "(joiner* Xgroup)*",
        "matra": "VPre? signs VBlw? signs (joiner? VAbv)? signs VPst?",
        "tail": "signs matra signs (H consonant)? Ygroup*",
        "syllable": "Robatic? (H letter)* (H | tail)",
    }, [
        ("Syllable", "(letter | Placeholder | DottedCircle) syllable"),
        ("Broken", "syllable"),
        ("Other", "any"),
    ]),
    "Myanmar": (AKSARA_CLASSES, {
        "joiner": "ZWJ | ZWNJ",
        "kinzi": "Ra As H",
        "sign": "SM | SMPst",
        "consonant": "C | Ra",
        "medials": "MY? As? MR? ((MW MH? ML? | MH ML? | ML) As?)?",
        "vowels": "(VPre VS?)* VAbv* VBlw* A* (N As?)?",
        "post_vowels": "VPst MH? ML? As* VAbv* A* (N As?)?",
        "tones": "sign | PT A* N? As?",
        "complex": "As* medials vowels post_vowels* tones* joiner?",
        "tail": "(H (consonant | V) VS?)* (H | complex)",
    }, [
        ("Syllable", "(kinzi | CS)? (consonant | V | Placeholder | DottedCircle) VS? tail"),
        ("Other", "joiner | SMPst"),
        ("Broken", "kinzi? VS? tail"),
        ("Other", "any"),
    ]),
}


class Automaton:
    """The minimal deterministic automaton of a grammar. State 0 is the one that nothing leaves, and state 1 the start.
    `next` holds the state after each class from each state, and `accepts` the kind of the syllable that ends at each
    state, or 0."""

    def __init__(self, classes, definitions, syllables):
        self.classes = classes
        self.definitions = definitions
        # A nondeterministic automaton, whose states each have the states that no class leads to, and those of a class.
        self.free = []
        self.edges = []
        start = self.state()
        ends = {}
        for index, (kind, text) in enumerate(syllables):
            first, last = self.build(text)
            self.free[start].append(first)
            ends[last] = index
        kinds = [name for name, _ in KINDS]
        rank = [kinds.index(kind) + 1 for kind, _ in syllables]

        def closed(states):
            out = set(states)
            todo = list(states)
            while todo:
                for other in self.free[todo.pop()]:
                    if other not in out:
                        out.add(other)
                        todo.append(other)
            return frozenset(out)

        def kind_of(states):
            matched = [ends[s] for s in states if s in ends]
            return rank[min(matched)] if matched else 0

        # The sets of its states that are reached together, each a state of the deterministic automaton.
        numbers = {frozenset(): 0, closed([start]): 1}
        order = list(numbers)
        rows = []
        for states in order:
            row = []
            for cls in classes:
                reached = closed([to for s in states for by, to in self.edges[s] if by == cls])
                if reached not in numbers:
                    numbers[reached] = len(numbers)
                    order.append(reached)
                row.append(numbers[reached])
            rows.append(row)
        accepts = [kind_of(states) for states in order]
        accepts[1] = 0          # a syllable is not empty, though a broken one's grammar allows it
        self.minimize(rows, accepts)

    def minimize(self, rows, accepts):
        """Merges the states that the same classes lead from to the same kinds of syllable."""
        groups = list(accepts)
        while True:
            keys = [(groups[i],) + tuple(groups[to] for to in row) for i, row in enumerate(rows)]
            found = {}
            merged = [found.setdefault(key, len(found)) for key in keys]
            if len(found) == len(set(groups)):
                break
            groups = merged
        # The start keeps its number, since no state leads back to it or is the same as it.
        firsts = {}
        for i, group in enumerate(merged):
            firsts.setdefault(group, i)
        assert merged[0] == 0 and merged[1] == 1
        self.next = [[merged[to] for to in rows[firsts[group]]] for group in range(len(found))]
        self.accepts = [accepts[firsts[group]] for group in range(len(found))]
        assert self.accepts[1] == 0 and len(self.next) <= 256
        assert all(to == 0 for to in self.next[0]), "nothing leaves state 0"

    def state(self):
        self.free.append([])
        self.edges.append([])
        return len(self.free) - 1

    def build(self, text):
        """Returns the first and last states of a rule's text: names of classes and definitions, one after the other,
        with alternatives between bars, groups in parentheses, and ?, * and + after what they repeat."""
        tokens = re.findall(r"\w+|[()|?*+]", text)
        at = 0

        def alternatives():
            nonlocal at
            first, last = self.state(), self.state()
            while True:
                here = self.state()
                self.free[first].append(here)
                while at < len(tokens) and tokens[at] not in ")|":
                    begin, end = item()
                    self.free[here].append(begin)
                    here = end
                self.free[here].append(last)
                if at == len(tokens) or tokens[at] != "|":
                    return first, last
                at += 1

        def item():
            nonlocal at
            token = tokens[at]
            at += 1
            if token == "(":
                first, last = alternatives()
                assert tokens[at] == ")", text
                at += 1
            elif token in self.definitions:
                first, last = self.build(self.definitions[token])
            else:
                assert token == "any" or token in self.classes, "%s in %s" % (token, text)
                first, last = self.state(), self.state()
                self.edges[first] += [(cls, last) for cls in self.classes if token in ("any", cls)]
            while at < len(tokens) and tokens[at] in "?*+":
                begin, end = self.state(), self.state()
                self.free[begin].append(first)
                self.free[last].append(end)
                if tokens[at] in "?*":
                    self.free[begin].append(end)
                if tokens[at] in "*+":
                    self.free[last].append(first)
                first, last = begin, end
                at += 1
            return first, last

        built = alternatives()
        assert at == len(tokens), text
        return built


# ----------------------------------------------------------------------------------------------------------------------
# The classes of the universal engine

# The scripts that another engine shapes, whose characters have no class but O here.
OTHER_ENGINES = ("Arabic", "Lao", "Samaritan", "Syriac", "Thai")

# Characters whose categories the engine takes for others than the data's.
UNIVERSAL_CATEGORIES = [
    (0x0F18, 0x0F19, "Vowel_Dependent"), (0x0F3E, 0x0F3F, "Vowel_Dependent"),   # Tibetan signs, which the data omits
    (0x1CE2, 0x1CE8, "Cantillation_Mark"),                                      # Vedic signs, which the data omits
    (0x1CED, 0x1CED, "Tone_Mark"),
]
UNIVERSAL_POSITIONS = [(0x11302, 0x11303, "Top"), (0x114C1, 0x114C1, "Top")]

# The geometric shapes that stand for a base, as in a textbook.
SHAPES = (0x2015, 0x2022, 0x25FB, 0x25FC, 0x25FD, 0x25FE)
# The fillers and format controls that are default ignorable, but take part in no cluster.
FILLERS = (0x115F, 0x1160, 0x3164, 0xFFA0, 0x1BCA0, 0x1BCA1, 0x1BCA2, 0x1BCA3)

# The suffix of a class for a position.
SUFFIXES = {
    "F": {"Top": "Abv", "Bottom": "Blw", "Right": "Pst"},
    "M": {"Top": "Abv", "Bottom": "Blw", "Bottom_And_Left": "Blw", "Bottom_And_Right": "Blw", "Right": "Pst",
          "Left": "Pre", "Top_And_Bottom_And_Left": "Pre"},
    "CM": {"Top": "Abv", "Bottom": "Blw", "Overstruck": "Blw"},
    "V": {"Top": "Abv", "Top_And_Bottom": "Abv", "Top_And_Bottom_And_Right": "Abv", "Top_And_Right": "Abv",
          "Bottom": "Blw", "Overstruck": "Blw", "Bottom_And_Right": "Blw", "Right": "Pst", "Left": "Pre",
          "Top_And_Left": "Pre", "Top_And_Left_And_Right": "Pre", "Left_And_Right": "Pre"},
    "VM": {"Top": "Abv", "Bottom": "Blw", "Overstruck": "Blw", "Right": "Pst", "Left": "Pre"},
    "SM": {"Top": "Abv", "Bottom": "Blw"},
    "FM": {"Top": "Abv", "Bottom": "Blw", "Not_Applicable": "Pst"},
}

# The classes that a syllabic category alone decides.
UNIVERSAL_BY_CATEGORY = {
    "Brahmi_Joining_Number": "N", "Consonant_Placeholder": "GB", "Consonant_Succeeding_Repha": "F",
    "Syllable_Modifier": "FM", "Consonant_Initial_Postfixed": "M", "Nukta": "CM", "Gemination_Mark": "CM",
    "Consonant_Killer": "CM", "Consonant_With_Stacker": "CS", "Virama": "H", "Number_Joiner": "HN",
    "Hieroglyph": "G", "Hieroglyph_Joiner": "J", "Hieroglyph_Mirror": "HR", "Hieroglyph_Modifier": "HM",
    "Hieroglyph_Mark_Begin": "SB", "Hieroglyph_Segment_Begin": "SB", "Hieroglyph_Mark_End": "SE",
    "Hieroglyph_Segment_End": "SE", "Invisible_Stacker": "IS", "Non_Joiner": "ZWNJ", "Reordering_Killer": "RK",
    "Consonant_Preceding_Repha": "R", "Consonant_Prefixed": "R", "Symbol_Modifier": "SM", "Pure_Killer": "V",
    "Tone_Mark": "VM", "Cantillation_Mark": "VM", "Register_Shifter": "VM", "Visarga": "VM", "Joiner": "CGJ",
    "Number": "B", "Consonant": "B", "Consonant_Head_Letter": "B", "Tone_Letter": "B", "Vowel_Independent": "B",
}
# The classes of the categories whose letters, of the general category Lo, are bases.
UNIVERSAL_OF_MARKS = {
    "Consonant_Final": "F", "Consonant_Medial": "M", "Consonant_Subjoined": "SUB", "Vowel": "V",
    "Vowel_Dependent": "V", "Bindu": "VM", "Avagraha": "O",
}


def universal_class(cp, category, position, general, ignorable, joins):
    """Returns the class of a character that the database assigns."""
    if cp == 0x0DCA:
        return "HVM"            # the Sinhala virama, which is also a vowel's sign
    if cp == 0x1A60:
        return "Sk"             # the Tai Tham stacker, after which a base ends the syllable
    base = UNIVERSAL_BY_CATEGORY.get(category)
    if base is None and category in UNIVERSAL_OF_MARKS:
        base = "B" if general == "Lo" else UNIVERSAL_OF_MARKS[category]
    if cp in SHAPES:
        base = "GB"
    elif joins and category != "Joiner":
        base = "B"
    elif base is None and ignorable and general in ("Mc", "Me", "Mn"):
        base = "CGJ"
    elif base is None and category == "Other" and ignorable and cp not in FILLERS:
        base = "WJ"
    if base not in SUFFIXES:
        return base or "O"
    assert position in SUFFIXES[base], "%04X is %s at %s" % (cp, base, position)
    return base + SUFFIXES[base][position]


def universal_classes(ucd, use):
    """Returns the class of every code point, as its index in UNIVERSAL_CLASSES."""
    def path(name):
        return os.path.join(ucd, name)

    renamed = {"Consonant_Final_Modifier": "Syllable_Modifier", "NA": "Not_Applicable"}

    def additions(name):
        return [(first, last, renamed.get(value, value))
                for first, last, value in gen_unicode.ranges(os.path.join(use, name))]

    categories = gen_unicode.fill("Other", gen_unicode.ranges(path("IndicSyllabicCategory.txt")) +
                                  additions("IndicSyllabicCategory-Additional.txt") + UNIVERSAL_CATEGORIES)
    positions = gen_unicode.fill("Not_Applicable", gen_unicode.ranges(path("IndicPositionalCategory.txt")) +
                                 additions("IndicPositionalCategory-Additional.txt") + UNIVERSAL_POSITIONS)
    general = gen_unicode.fill("Cn", gen_unicode.ranges(path("DerivedGeneralCategory.txt")))
    joining = gen_unicode.fill("U", gen_unicode.ranges(path("DerivedJoiningType.txt")))
    ignorable = gen_unicode.fill(False, [(first, last, True) for first, last, value in gen_unicode.ranges(
        path("DerivedCoreProperties.txt")) if value == "Default_Ignorable_Code_Point"])
    out = [0] * (gen_unicode.MAX_CODE_POINT + 1)
    index = {name: i for i, name in enumerate(UNIVERSAL_CLASSES)}
    for first, last, script in gen_unicode.ranges(path("Scripts.txt")):
        if script in OTHER_ENGINES:
            continue
        for cp in range(first, last + 1):
            if general[cp] not in ("Cn", "Co", "Cs"):
                out[cp] = index[universal_class(cp, categories[cp], positions[cp], general[cp], ignorable[cp],
                                                joining[cp] in ("C", "D", "L", "R"))]
    return out


# ----------------------------------------------------------------------------------------------------------------------
# The classes of the Indic, Khmer and Myanmar engines

# Where a character goes in its syllable, in order.
PLACES = """Start RaToBecomeReph PreMatra PreConsonant Base AfterMain Above BeforeSub Below AfterSub BeforePost Post
AfterPost Sign End""".split()

# The blocks of the scripts, and those of the signs and digits that text of all of them uses.
AKSARA_BLOCKS = [
    (0x0000, 0x00FF, None), (0x0900, 0x097F, "Deva"), (0x0980, 0x09FF, "Beng"), (0x0A00, 0x0A7F, "Guru"),
    (0x0A80, 0x0AFF, "Gujr"), (0x0B00, 0x0B7F, "Orya"), (0x0B80, 0x0BFF, "Taml"), (0x0C00, 0x0C7F, "Telu"),
    (0x0C80, 0x0CFF, "Knda"), (0x0D00, 0x0D7F, "Mlym"), (0x1000, 0x109F, "Mymr"), (0x1780, 0x17FF, "Khmr"),
    (0x1CD0, 0x1CFF, None), (0x2000, 0x209F, None), (0x25CC, 0x25CC, None), (0xA8E0, 0xA8FF, "Deva"),
    (0xA9E0, 0xA9FF, "Mymr"), (0xAA60, 0xAA7F, "Mymr"), (0x116D0, 0x116FF, "Mymr"),
]

AKSARA_BY_CATEGORY = {
    "Avagraha": "Symbol", "Bindu": "SM", "Brahmi_Joining_Number": "Placeholder", "Cantillation_Mark": "A",
    "Consonant": "C", "Consonant_Dead": "C", "Consonant_Final": "CM", "Consonant_Head_Letter": "C",
    "Consonant_Initial_Postfixed": "C", "Consonant_Killer": "M", "Consonant_Medial": "CM",
    "Consonant_Placeholder": "Placeholder", "Consonant_Preceding_Repha": "Repha", "Consonant_Subjoined": "CM",
    "Consonant_Succeeding_Repha": "CM", "Consonant_With_Stacker": "CS", "Gemination_Mark": "SM",
    "Invisible_Stacker": "H", "Joiner": "ZWJ", "Non_Joiner": "ZWNJ", "Nukta": "N", "Number": "Placeholder",
    "Number_Joiner": "Placeholder", "Pure_Killer": "M", "Register_Shifter": "RS", "Syllable_Modifier": "SM",
    "Tone_Mark": "N", "Virama": "H", "Visarga": "SM", "Vowel": "V", "Vowel_Dependent": "M", "Vowel_Independent": "V",
}

# The characters that the engines class otherwise than their categories do, by class.
AKSARA_OVERRIDES = {
    # The letter ra of each script, which has forms of its own, and the consonants that form the Myanmar kinzi.
    "Ra": (0x0930, 0x09B0, 0x09F0, 0x0A30, 0x0AB0, 0x0B30, 0x0BB0, 0x0C30, 0x0CB0, 0x0D30, 0x179A, 0x1004, 0x101B,
           0x105A),
    # Gurmukhi's iri and ura, which carry vowels, and a Myanmar symbol that takes marks.
    "C": (0x0A72, 0x0A73, 0x104E),
    "Placeholder": SHAPES + (0x09FC, 0x0C80, 0x0D04, 0x17D9, 0x104A),
    "DottedCircle": (0x25CC,),
    # Accents, Shan tones, and the Grantha signs that Tamil text borrows.
    "SM": (0x0953, 0x0954, 0x11301, 0x11302, 0x11303, 0x1038, 0x1087, 0x1088, 0x1089, 0x108A, 0x108B, 0x108C, 0x108D,
           0x108F, 0x109A, 0x109B, 0x109C),
    "N": (0x1133B, 0x1133C, 0x0AFB, 0x0B55),
    "M": (0x0A51,),
    # The Gurmukhi vowel sign ii, which a bindi may come before.
    "MPst": (0x0A40,),
    "A": (0x1CE2, 0x1CE3, 0x1CE4, 0x1CE5, 0x1CE6, 0x1CE7, 0x1CE8, 0x1CED, 0x1032, 0x1036),
    # Vedic signs that take marks as an avagraha does.
    "Symbol": (0xA8F2, 0xA8F3, 0xA8F4, 0xA8F5, 0xA8F6, 0xA8F7, 0x1CE9, 0x1CEA, 0x1CEB, 0x1CEC, 0x1CEE, 0x1CEF, 0x1CF0,
               0x1CF1),
    "VS": tuple(range(0xFE00, 0xFE10)),
    "Robatic": (0x17C9, 0x17CA, 0x17CC),
    "Xgroup": (0x17C6, 0x17CB, 0x17CD, 0x17CE, 0x17CF, 0x17D0, 0x17D1),
    "Ygroup": (0x17C7, 0x17C8, 0x17D3, 0x17DD),
    "As": (0x103A,),
    "MY": (0x103B, 0x105E, 0x105F),
    "MR": (0x103C,),
    "MW": (0x103D, 0x1082),
    "MH": (0x103E,),
    "ML": (0x1060,),
    "PT": (0x1063, 0x1064, 0x1069, 0x106A, 0x106B, 0x106C, 0x106D, 0xAA7B),
}

# The side of its base that a character is on: for a vowel sign that splits, the side of its last part.
SIDES = {
    "Left": "Left", "Top": "Top", "Bottom": "Bottom", "Right": "Right", "Bottom_And_Right": "Right",
    "Left_And_Right": "Right", "Top_And_Bottom": "Bottom", "Top_And_Bottom_And_Left": "Bottom",
    "Top_And_Bottom_And_Right": "Right", "Top_And_Left": "Top", "Top_And_Left_And_Right": "Right",
    "Top_And_Right": "Right",
}
SIDE_CLASSES = {"Left": "VPre", "Top": "VAbv", "Bottom": "VBlw", "Right": "VPst"}

# Where the vowel signs above, below and after the base go in each script. Those before the base go before all of it.
MATRA_PLACES = {
    "Deva": ("AfterSub", "AfterSub", "AfterSub"), "Beng": ("AfterSub", "AfterSub", "AfterPost"),
    "Guru": ("AfterPost", "AfterPost", "AfterPost"), "Gujr": ("AfterSub", "AfterPost", "AfterPost"),
    "Orya": ("AfterMain", "AfterSub", "AfterPost"), "Taml": ("AfterSub", "AfterPost", "AfterPost"),
    "Telu": ("BeforeSub", "BeforeSub", "BeforeSub"), "Knda": ("BeforeSub", "BeforeSub", "BeforeSub"),
    "Mlym": ("AfterSub", "AfterPost", "AfterPost"), None: ("AfterSub", "AfterSub", "AfterSub"),
}
# The long vowel signs of Telugu and Kannada that come after the forms below the base.
AFTER_SUB = tuple(range(0x0C43, 0x0C80)) + tuple(range(0x0CC3, 0x0CD7))
BASES = ("C", "CS", "Ra", "CM", "V", "Placeholder", "DottedCircle")
SIGNS = ("SM", "SMPst", "A", "Symbol")


def aksara_values(ucd):
    """Returns the value of every code point: the index of its class in AKSARA_CLASSES, and of its place in PLACES above
    the low eight bits."""
    categories = dict_of(os.path.join(ucd, "IndicSyllabicCategory.txt"))
    positions = dict_of(os.path.join(ucd, "IndicPositionalCategory.txt"))
    overrides = {cp: cls for cls, points in AKSARA_OVERRIDES.items() for cp in points}
    scripts = {cp: script for first, last, script in AKSARA_BLOCKS for cp in range(first, last + 1)}
    classes = {name: i for i, name in enumerate(AKSARA_CLASSES)}
    places = {name: i for i, name in enumerate(PLACES)}
    out = [classes["X"] | places["End"] << 8] * (gen_unicode.MAX_CODE_POINT + 1)
    for cp in sorted(set(scripts) & (set(categories) | set(positions)) | set(overrides)):
        script = scripts.get(cp)
        position = positions.get(cp, "Not_Applicable")
        cls = AKSARA_BY_CATEGORY.get(categories.get(cp), "X")
        if cls == "SM" and position == "Not_Applicable":
            cls = "SMPst"
        cls = overrides.get(cp, cls)
        side = SIDES.get(position)
        place = "End"
        if cls in BASES:
            place = "Base"
        elif cls in SIGNS:
            place = "Sign"
        elif cls in ("M", "MPst") and script in ("Khmr", "Mymr"):
            cls = SIDE_CLASSES[side]
        elif cp == 0x0A51:
            place = "Below"             # the Gurmukhi udaat
        elif cls in ("M", "MPst"):
            if side == "Left":
                place = "PreMatra"
            else:
                place = MATRA_PLACES[script][("Top", "Bottom", "Right").index(side)]
                if side == "Right" and cp in AFTER_SUB:
                    place = "AfterSub"
        if cp == 0x0B01:
            place = "BeforeSub"         # the Oriya candrabindu
        out[cp] = classes[cls] | places[place] << 8
    return out


def dict_of(path):
    return {cp: value for first, last, value in gen_unicode.ranges(path) for cp in range(first, last + 1)}


def invalid_sequences(path):
    """Returns the sequences that look as another character does, and are not to be shaped as if they were it: a letter
    and the character before which a dotted circle shows that the sequence is a mistake, with the one between them or
    zero."""
    pairs = []
    longer = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            points = [int(p, 16) for p in line.split("#")[0].split(";")[0].split()]
            if len(points) == 2:
                pairs.append((points[0], 0, points[1]))
            elif points:
                assert len(points) == 3, line
                longer.append(tuple(points))
    # A pair that a longer sequence begins with is a mistake already.
    return sorted(pairs + [s for s in longer if (s[0], 0, s[1]) not in pairs])


# ----------------------------------------------------------------------------------------------------------------------
# The files

HEADER = """
// The classes of characters that the shaping of syllables reads, and the automata that find the syllables. The classes
// have the names of Microsoft's specifications of the shaping engines, which define them.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The classes of the Universal Shaping Engine (https://learn.microsoft.com/typography/script-development/use).
enum {
%(universal)s    OtUniversal_Count,
};
typedef uint8_t OtUniversal;

// The classes of the engines of the Indic scripts, Khmer and Myanmar, each of which uses those of its specification.
enum {
%(aksara)s    OtAksara_Count,
};
typedef uint8_t OtAksara;

// Where a character goes in a syllable of an Indic script or Myanmar, in order.
enum {
%(places)s};
typedef uint8_t OtPlace;

// What a syllable is.
enum {
    OtSyllable_None,
%(kinds)s};
typedef uint8_t OtSyllable;

// The automaton of a grammar's syllables. State 1 is the start, and nothing leaves state 0.
struct OtGrammar {
    const uint8_t* next;                // the state after each class, by state and then class
    const OtSyllable* accepts;          // by state: the syllable that ends there, or OtSyllable_None
    uint32_t classCount;
};

extern const OtGrammar kOtUniversalGrammar;
extern const OtGrammar kOtIndicGrammar;
extern const OtGrammar kOtKhmerGrammar;
extern const OtGrammar kOtMyanmarGrammar;

// Returns the class of a character in the Universal Shaping Engine.
OtUniversal otUniversalClass(uint32_t codePoint);

// Returns the class of a character in the engines of the Indic scripts, Khmer and Myanmar, with its OtPlace above the
// low eight bits.
uint32_t otAksaraClass(uint32_t codePoint);

// A sequence of characters that is a mistake for another character, which it looks like: a dotted circle goes before
// its last. `middle` is zero in a sequence of two.
struct OtInvalidSequence {
    uint32_t first;
    uint32_t middle;
    uint32_t last;
};

constexpr uint32_t kOtInvalidSequenceCount = %(invalid)d;

// The sequences, sorted. Each has a mark after its first character.
extern const OtInvalidSequence kOtInvalidSequences[kOtInvalidSequenceCount];

} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def main():
    third_party = os.path.join(gen_common.ROOT, "third_party")
    ap = argparse.ArgumentParser()
    ap.add_argument("--ucd", default=os.path.join(third_party, unicode_version.DIRECTORY))
    ap.add_argument("--use", default=os.path.join(third_party, "microsoft-use"))
    args = ap.parse_args()
    out = os.path.join(gen_common.ROOT, "lib", "text", "backends", "builtin", "src", "ot_syllable_data")

    invalid = invalid_sequences(os.path.join(args.use, "IndicShapingInvalidCluster.txt"))

    def members(prefix, names):
        return "".join("    %s_%s,\n" % (prefix, name) for name in names)

    header = HEADER % {
        "universal": members("OtUniversal", UNIVERSAL_CLASSES), "aksara": members("OtAksara", AKSARA_CLASSES),
        "places": members("OtPlace", PLACES), "invalid": len(invalid),
        "kinds": "".join(gen_common.enum_members([("OtSyllable_" + name, text) for name, text in KINDS])),
    }
    gen_common.write(out + ".h", [BANNER, header])

    body = ["\nnamespace {\n",
            gen_unicode.staged("Universal", universal_classes(args.ucd, args.use), "uint8_t", "%d", 16),
            gen_unicode.staged("Aksara", aksara_values(args.ucd), "uint16_t", "0x%04x", 12)]
    grammars = []
    for name, grammar in GRAMMARS.items():
        automaton = Automaton(*grammar)
        body.append(gen_common.table("constexpr uint8_t k%sNext[]" % name, [to for row in automaton.next for to in row],
                                     len(automaton.classes)))
        body.append(gen_common.table("constexpr OtSyllable k%sAccepts[]" % name, automaton.accepts, 32))
        grammars.append("\nconst OtGrammar kOt%sGrammar = {k%sNext, k%sAccepts, %d};\n" %
                        (name, name, name, len(automaton.classes)))
        print("%s: %d states" % (name, len(automaton.next)))
    body.append("\n} // namespace\n")
    body += grammars
    body.append(gen_common.table("const OtInvalidSequence kOtInvalidSequences[kOtInvalidSequenceCount]",
                                 ["{0x%04x, 0x%04x, 0x%04x}" % s for s in invalid], 4))
    for function, result, name in (("otUniversalClass", "OtUniversal", "Universal"), ("otAksaraClass", "uint32_t", "Aksara")):
        body.append("\n%s %s(uint32_t codePoint) {\n    return %s(unicodeStagedValue(k%sTop, k%sMiddle, k%sLeaves, "
                    "codePoint));\n}\n" % (result, function, result, name, name, name))
    head = [BANNER, '\n#include "text/backends/builtin/src/ot_syllable_data.h"\n\n'
            '#include "unicode/src/unicode_staged.h"\n']
    gen_common.write(out + ".cpp", gen_common.namespaced(head, body))


if __name__ == "__main__":
    main()
