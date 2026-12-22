#!/usr/bin/env python3
"""Code generator for the Unicode character properties that the engine reads.

Reads the Unicode Character Database and emits:

    unicode_bidi_data.cpp
                        the properties that unicode_bidi.h declares: the bidirectional class of every code point, the
                        paired brackets, the mirrored glyphs and the mirrored characters
    unicode_line_break_data.cpp
                        the properties that unicode_line_break.h declares: the line breaking class of every code point
                        and the other properties that the rules read
    unicode_staged.h    the lookup that reads a property's value for a code point from its three stages
    unicode_data.cpp    the properties that unicode.h declares: grapheme breaks, emoji, case and mark properties,
                        scripts, joining types, vertical orientations, general categories, combining classes,
                        uppercase and lowercase mappings and case foldings
    unicode_normalization_data.cpp
                        the canonical and compatibility decompositions and primary composites that normalization
                        reads
    unicode_idna_data.cpp
                        the IDNA Mapping Table of UTS #46
    unicode_property_data.cpp
                        the properties that unicode_property.h declares: the code points of each property that
                        ECMAScript's property escapes name, by their names

Usage: python3 -m tools.gen.gen_unicode [--ucd DIR] [--out DIR]
"""

import argparse
import os
import re

from tools.gen import gen_common
from tools.gen import gen_locale
from tools.gen import unicode_version
from tools.gen.gen_common import namespaced, table, write

UCD_URL = unicode_version.UCD_URL
BANNER = gen_common.banner(__file__, UCD_URL + "extracted/DerivedBidiClass.txt",
                           UCD_URL + "BidiBrackets.txt", UCD_URL + "BidiMirroring.txt", UCD_URL + "UnicodeData.txt")

LINE_BREAK_BANNER = gen_common.banner(__file__, UCD_URL + "LineBreak.txt",
                                      UCD_URL + "EastAsianWidth.txt",
                                      UCD_URL + "extracted/DerivedGeneralCategory.txt",
                                      UCD_URL + "emoji/emoji-data.txt")

# The Line_Break values, in PrUnicodeLineBreakClass's order.
LINE_BREAK_CLASSES = ["BK", "CR", "LF", "NL", "SP", "ZW", "ZWJ", "CM", "WJ", "GL", "BA", "BB",
                      "B2", "HY", "HH", "CB", "CL", "CP", "EX", "IN", "NS", "OP", "QU", "IS", "NU",
                      "PO", "PR", "SY", "AI", "AK", "AL", "AP", "AS", "CJ", "EB", "EM", "H2", "H3",
                      "HL", "ID", "JL", "JV", "JT", "RI", "SA", "SG", "VF", "VI", "XX"]

# The flags stored beside a line breaking class, named as in PrUnicodeLineBreakFlags, mapped to their bit positions.
LINE_BREAK_FLAGS = {"InitialQuote": 0, "FinalQuote": 1, "EastAsian": 2, "Mark": 3,
                    "UnassignedPictographic": 4}

DATA_BANNER = gen_common.banner(__file__, UCD_URL + "auxiliary/GraphemeBreakProperty.txt",
                                UCD_URL + "emoji/emoji-data.txt",
                                UCD_URL + "DerivedCoreProperties.txt",
                                UCD_URL + "Scripts.txt", UCD_URL + "ScriptExtensions.txt",
                                UCD_URL + "PropertyValueAliases.txt",
                                UCD_URL + "extracted/DerivedJoiningType.txt",
                                UCD_URL + "UnicodeData.txt", UCD_URL + "SpecialCasing.txt",
                                UCD_URL + "VerticalOrientation.txt",
                                UCD_URL + "extracted/DerivedGeneralCategory.txt",
                                UCD_URL + "CaseFolding.txt", UCD_URL + "PropList.txt",
                                UCD_URL + "EastAsianWidth.txt")

NORMALIZATION_BANNER = gen_common.banner(__file__, UCD_URL + "UnicodeData.txt", UCD_URL + "CompositionExclusions.txt")

IDNA_URL = unicode_version.IDNA_URL
IDNA_BANNER = gen_common.banner(__file__, IDNA_URL + "IdnaMappingTable.txt")

# The Status values of the IDNA Mapping Table, in IdnaStatus's order.
IDNA_STATUS = ["valid", "ignored", "mapped", "deviation", "disallowed"]

GRAPHEME = ["Other", "CR", "LF", "Control", "Extend", "ZWJ", "Regional_Indicator", "Prepend",
            "SpacingMark", "L", "V", "T", "LV", "LVT"]
GRAPHEME_MEMBER = {name: "PrUnicodeGraphemeBreak_" + name.replace("_", "") for name in GRAPHEME}

# The Word_Break values, in PrUnicodeWordBreak's order.
WORD = ["Other", "CR", "LF", "Newline", "Extend", "ZWJ", "Format", "Katakana", "Hebrew_Letter", "ALetter", "Single_Quote",
        "Double_Quote", "MidNumLet", "MidLetter", "MidNum", "Numeric", "ExtendNumLet", "Regional_Indicator", "WSegSpace"]
WORD_MEMBER = {name: "PrUnicodeWordBreak_" + name.replace("_", "") for name in WORD}

# The Sentence_Break values, in PrUnicodeSentenceBreak's order.
SENTENCE = ["Other", "CR", "LF", "Extend", "Sep", "Format", "Sp", "Lower", "Upper", "OLetter", "Numeric", "ATerm",
            "STerm", "Close", "SContinue"]
SENTENCE_MEMBER = {name: "PrUnicodeSentenceBreak_" + name for name in SENTENCE}

INCB = {"None": "PrUnicodeIndicConjunctBreak_None", "Linker": "PrUnicodeIndicConjunctBreak_Linker",
        "Consonant": "PrUnicodeIndicConjunctBreak_Consonant", "Extend": "PrUnicodeIndicConjunctBreak_Extend"}

EMOJI_FLAGS = {"Emoji": "PrUnicodeFlag_Emoji", "Emoji_Presentation": "PrUnicodeFlag_EmojiPresentation",
               "Emoji_Modifier": "PrUnicodeFlag_EmojiModifier",
               "Emoji_Modifier_Base": "PrUnicodeFlag_EmojiModifierBase",
               "Emoji_Component": "PrUnicodeFlag_EmojiComponent",
               "Extended_Pictographic": "PrUnicodeFlag_ExtendedPictographic"}
FLAG_BITS = {"Emoji": 0, "Emoji_Presentation": 1, "Emoji_Modifier": 2, "Emoji_Modifier_Base": 3,
             "Emoji_Component": 4, "Extended_Pictographic": 5, "Lowercase": 6, "Uppercase": 7,
             "Default_Ignorable_Code_Point": 8, "Mark": 9, "Cased": 10, "Case_Ignorable": 11, "Soft_Dotted": 12,
             "Variation_Selector": 13, "East_Asian_Wide": 14, "ID_Start": 15, "ID_Continue": 16,
             "Canonical_Decomposition": 17}

MAX_CODE_POINT = 0x10FFFF

# The Bidi_Class values, by the short names that DerivedBidiClass.txt uses, in PrUnicodeBidiClass's order.
BIDI_CLASSES = ["L", "R", "AL", "EN", "ES", "ET", "AN", "CS", "NSM", "BN", "B", "S", "WS", "ON",
                "LRE", "LRO", "RLE", "RLO", "PDF", "LRI", "RLI", "FSI", "PDI"]

# The short names of the Bidi_Class values, keyed by the long names that @missing lines use.
BIDI_LONG = {"Left_To_Right": "L", "Right_To_Left": "R", "Arabic_Letter": "AL",
             "European_Number": "EN", "European_Terminator": "ET", "Arabic_Number": "AN",
             "Boundary_Neutral": "BN", "Other_Neutral": "ON", "Nonspacing_Mark": "NSM"}

# The Vertical_Orientation values (UAX50) as PrUnicodeVerticalOrientation members, in the enum's order.
VERTICAL = {"U": "PrUnicodeVerticalOrientation_Upright", "R": "PrUnicodeVerticalOrientation_Rotated",
            "Tu": "PrUnicodeVerticalOrientation_TransformedUpright",
            "Tr": "PrUnicodeVerticalOrientation_TransformedRotated"}

# The Joining_Type values as PrUnicodeJoiningType members, keyed by the short names that the data lines of
# DerivedJoiningType.txt use and the long name that its @missing line uses.
JOINING = {"U": "PrUnicodeJoiningType_NonJoining", "Non_Joining": "PrUnicodeJoiningType_NonJoining",
           "R": "PrUnicodeJoiningType_Right", "L": "PrUnicodeJoiningType_Left", "D": "PrUnicodeJoiningType_Dual",
           "C": "PrUnicodeJoiningType_JoinCausing", "T": "PrUnicodeJoiningType_Transparent"}

# The General_Category values, by their short names, in PrUnicodeGeneralCategory's order, each with the name of its
# member.
GENERAL_CATEGORIES = [
    ("Lu", "UppercaseLetter"), ("Ll", "LowercaseLetter"), ("Lt", "TitlecaseLetter"), ("Lm", "ModifierLetter"),
    ("Lo", "OtherLetter"), ("Mn", "NonspacingMark"), ("Mc", "SpacingMark"), ("Me", "EnclosingMark"),
    ("Nd", "DecimalNumber"), ("Nl", "LetterNumber"), ("No", "OtherNumber"), ("Pc", "ConnectorPunctuation"),
    ("Pd", "DashPunctuation"), ("Ps", "OpenPunctuation"), ("Pe", "ClosePunctuation"),
    ("Pi", "InitialPunctuation"), ("Pf", "FinalPunctuation"), ("Po", "OtherPunctuation"), ("Sm", "MathSymbol"),
    ("Sc", "CurrencySymbol"), ("Sk", "ModifierSymbol"), ("So", "OtherSymbol"), ("Zs", "SpaceSeparator"),
    ("Zl", "LineSeparator"), ("Zp", "ParagraphSeparator"), ("Cc", "Control"), ("Cf", "Format"),
    ("Cs", "Surrogate"), ("Co", "PrivateUse"), ("Cn", "Unassigned")]

MISSING = re.compile(r"#\s*@missing:\s*([0-9A-F]+)\.\.([0-9A-F]+);\s*(\w+)")


def read(path):
    """Returns the Bidi_Class of every code point. The @missing defaults are applied first, in the order that the file
    gives them, from the widest to the narrowest, and then every listed range is applied over them."""
    classes = [None] * (MAX_CODE_POINT + 1)
    listed = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            missing = MISSING.match(line)
            if missing:
                first, last = int(missing.group(1), 16), int(missing.group(2), 16)
                value = BIDI_LONG.get(missing.group(3), missing.group(3))
                classes[first:last + 1] = [value] * (last - first + 1)
                continue
            data = line.split("#", 1)[0].strip()
            if not data:
                continue
            points, value = (part.strip() for part in data.split(";"))
            first, _, last = points.partition("..")
            listed.append((int(first, 16), int(last or first, 16), value))
    for first, last, value in listed:
        classes[first:last + 1] = [value] * (last - first + 1)
    if None in classes:
        raise SystemExit("gen_unicode: %s leaves U+%04X without a Bidi_Class"
                         % (path, classes.index(None)))
    return classes


def singletons(unicode_data):
    """Returns, for each code point that has a singleton canonical decomposition, the code point that it decomposes
    to."""
    out = {}
    with open(unicode_data, encoding="utf-8") as f:
        for line in f:
            fields = line.split(";")
            parts = fields[5].split()
            if len(parts) == 1 and not parts[0].startswith("<"):
                out[int(fields[0], 16)] = int(parts[0], 16)
    return out


def brackets(path, canonical):
    """Returns each paired bracket, in order: its code point, whether it opens, and the key that pairs it. The key is an
    opening bracket's closing bracket, or a closing bracket itself, canonically decomposed so that canonically
    equivalent brackets pair (UAX #9 BD16)."""
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            data = line.split("#", 1)[0].strip()
            if not data:
                continue
            point, pair, kind = (part.strip() for part in data.split(";"))
            code_point, pair = int(point, 16), int(pair, 16)
            opens = kind == "o"
            key = pair if opens else code_point
            out.append((code_point, opens, canonical.get(key, key)))
    return out


def mirrors(path):
    """Returns (code point, Bidi_Mirroring_Glyph) for each code point that BidiMirroring.txt pairs, in order."""
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            data = line.split("#", 1)[0].strip()
            if not data:
                continue
            point, mirror = (part.strip() for part in data.split(";"))
            out.append((int(point, 16), int(mirror, 16)))
    return sorted(out)


def mirrored(path):
    """Returns each code point whose Bidi_Mirrored property is Yes in UnicodeData.txt, in order."""
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            fields = line.split(";")
            if len(fields) > 9 and fields[9] == "Y":
                out.append(int(fields[0], 16))
    return sorted(out)


def emit_source(path, classes, bracket_list, mirror_list, mirrored_list):
    index = {name: i for i, name in enumerate(BIDI_CLASSES)}
    head = [BANNER, '\n#include "pr/unicode_bidi.h"\n\n#include "pr/count_of.h"\n'
            '#include "pr/search.h"\n\n#include "unicode/src/unicode_staged.h"\n']
    body = ["\nnamespace {\n",
            "\n" + enum_order(["PrUnicodeBidiClass_" + name for name in BIDI_CLASSES]),
            "\n// The class of every code point.\n",
            staged("BidiClass", [index[c] for c in classes], "uint8_t", "%d", 32),
            "\n// The paired brackets, in order, each with the key that pairs it above its "
            "code point.\n",
            table("constexpr uint32_t kBidiBrackets[]",
                  ["0x%06x" % cp for cp, _, _ in bracket_list], 8),
            table("constexpr uint32_t kBidiBracketKeys[]",
                  ["0x%06x << 1 | %d" % (key, 1 if opens else 0)
                   for _, opens, key in bracket_list], 5),
            "\n// The code points that have a Bidi_Mirroring_Glyph, in order, and the Bidi_Mirroring_Glyph of each.\n",
            table("constexpr uint32_t kBidiMirrored[]", ["0x%06x" % cp for cp, _ in mirror_list], 8),
            table("constexpr uint32_t kBidiMirrors[]", ["0x%06x" % mirror for _, mirror in mirror_list], 8),
            "\n// The code points whose Bidi_Mirrored property is Yes, in order.\n",
            table("constexpr uint32_t kBidiMirroredProperty[]", ["0x%06x" % cp for cp in mirrored_list], 8),
            "\n} // namespace\n",
            "\nPrUnicodeBidiClass prUnicodeBidiClass(uint32_t codePoint) {\n"
            "    return PrUnicodeBidiClass(unicodeStagedValue(kBidiClassTop, kBidiClassMiddle, kBidiClassLeaves, codePoint));\n}\n",
            "\nPrUnicodeBidiBracket prUnicodeBidiBracket(uint32_t codePoint, uint32_t* key) {\n"
            "    uint32_t at = lowerBound(Span(kBidiBrackets), codePoint);\n"
            "    if (at == countOf(kBidiBrackets) || kBidiBrackets[at] != codePoint)\n"
            "        return PrUnicodeBidiBracket_None;\n"
            "    *key = kBidiBracketKeys[at] >> 1;\n"
            "    return (kBidiBracketKeys[at] & 1) != 0 ? PrUnicodeBidiBracket_Open : PrUnicodeBidiBracket_Close;\n"
            "}\n",
            "\nuint32_t prUnicodeBidiMirror(uint32_t codePoint) {\n"
            "    uint32_t at = lowerBound(Span(kBidiMirrored), codePoint);\n"
            "    return at != countOf(kBidiMirrored) && kBidiMirrored[at] == codePoint ? kBidiMirrors[at] : codePoint;\n"
            "}\n",
            "\nbool prUnicodeBidiIsMirrored(uint32_t codePoint) {\n"
            "    uint32_t at = lowerBound(Span(kBidiMirroredProperty), codePoint);\n"
            "    return at != countOf(kBidiMirroredProperty) && kBidiMirroredProperty[at] == codePoint;\n"
            "}\n"]
    write(path, namespaced(head, body, public=True))


def ranges(path, field=None):
    """Returns (first, last, value) for each data line of a UCD file. The value is the second field. If the file holds
    several properties and `field` names one of them, the value is the third field of the lines that name that
    property."""
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            data = line.split("#", 1)[0].strip()
            if not data:
                continue
            parts = [part.strip() for part in data.split(";")]
            if field is not None:
                if parts[1] != field:
                    continue
                value = parts[2] if len(parts) > 2 else True
            else:
                value = parts[1]
            first, _, last = parts[0].partition("..")
            out.append((int(first, 16), int(last or first, 16), value))
    return out


def fill(default, spans):
    """Returns the value of every code point: `default`, overwritten by each span in turn."""
    values = [default] * (MAX_CODE_POINT + 1)
    for first, last, value in spans:
        values[first:last + 1] = [value] * (last - first + 1)
    return values


# A property's values for all code points are stored in three stages, so that looking up any code point takes three
# loads. The top stage, indexed by the code point's bits above the other two stages, names a middle block. The middle
# block, indexed by the next STAGE_MIDDLE_BITS, names a leaf block. The leaf block holds the values of
# 1 << STAGE_LEAF_BITS code points. Equal blocks are stored once.
STAGE_LEAF_BITS = 4
STAGE_MIDDLE_BITS = 5


def index_type(count):
    """Returns the narrowest unsigned type that can index `count` blocks."""
    return "uint8_t" if count <= 0x100 else "uint16_t" if count <= 0x10000 else "uint32_t"


def staged(prefix, values, value_type, value_format, per_line):
    """Returns the definitions of k<prefix>Top, k<prefix>Middle and k<prefix>Leaves, which hold `values`, one per code
    point, in the form that unicodeStagedValue reads."""
    leaf_size = 1 << STAGE_LEAF_BITS
    middle_size = 1 << STAGE_MIDDLE_BITS
    leaves = {}
    leaf_of = []
    for at in range(0, len(values), leaf_size):
        block = tuple(values[at:at + leaf_size])
        block += (block[-1],) * (leaf_size - len(block))
        leaf_of.append(leaves.setdefault(block, len(leaves)))
    middles = {}
    top = []
    for at in range(0, len(leaf_of), middle_size):
        block = tuple(leaf_of[at:at + middle_size])
        block += (block[-1],) * (middle_size - len(block))
        top.append(middles.setdefault(block, len(middles)))
    return "".join([
        table("constexpr %s k%sTop[]" % (index_type(len(middles)), prefix), top, 16),
        table("constexpr %s k%sMiddle[]" % (index_type(len(leaves)), prefix),
              [i for block in middles for i in block], 16),
        table("constexpr %s k%sLeaves[]" % (value_type, prefix),
              [value_format % v for block in leaves for v in block], per_line)])


# The header that the tables share, which reads a value from a property's stages.
STAGED_HEADER = (
    "\n#pragma once\n\n#include \"pr/base.h\"\n\nPR_ASSUME_NONNULL_BEGIN\n\nnamespace pr_impl {\n"
    "\n// Returns the value of the code point in a property's stages. A value past the last code point is the last "
    "code point's.\n"
    "template <typename Top, typename Middle, typename Leaf, size_t T, size_t M, size_t L>\n"
    "uint32_t unicodeStagedValue(const Top (&top)[T], const Middle (&middle)[M], const Leaf (&leaves)[L], "
    "uint32_t codePoint) {\n"
    "    uint32_t c = codePoint <= 0x%x ? codePoint : 0x%x;\n"
    "    uint32_t leaf = middle[uint32_t(top[c >> %d]) << %d | (c >> %d & 0x%x)];\n"
    "    return leaves[leaf << %d | (c & 0x%x)];\n}\n"
    % (MAX_CODE_POINT, MAX_CODE_POINT, STAGE_LEAF_BITS + STAGE_MIDDLE_BITS, STAGE_MIDDLE_BITS, STAGE_LEAF_BITS,
       (1 << STAGE_MIDDLE_BITS) - 1, STAGE_LEAF_BITS, (1 << STAGE_LEAF_BITS) - 1)
    + "\n} // namespace pr_impl\n\nPR_ASSUME_NONNULL_END\n")


def enum_order(members):
    """Returns static assertions that the members of a hand-written enum have the values that the tables use."""
    return "".join("static_assert(%s == %d);\n" % (member, i) for i, member in enumerate(members))


def script_codes(path):
    """Returns the ISO 15924 code for the long name of each Script value."""
    codes = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            parts = [part.strip() for part in line.split("#", 1)[0].split(";")]
            if len(parts) >= 3 and parts[0] == "sc":
                codes[parts[2]] = parts[1]
    return codes


# The case mappings, as their fields of UnicodeData.txt and SpecialCasing.txt. An empty simple titlecase mapping is
# the simple uppercase mapping.
UPPERCASE = (12, 3)
LOWERCASE = (13, 1)
TITLECASE = (14, 2)


def case_mapping(unicode_data, special_casing, fields):
    """Returns the mapping to one case, UPPERCASE, LOWERCASE or TITLECASE, of every code point whose mapping differs
    from itself: its simple mapping, or the unconditional full mapping if SpecialCasing gives one."""
    simple, full = fields
    mappings = {}
    with open(unicode_data, encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\n").split(";")
            mapped = parts[simple] or (parts[UPPERCASE[0]] if fields == TITLECASE else "")
            if mapped:
                mappings[int(parts[0], 16)] = [int(mapped, 16)]
    with open(special_casing, encoding="utf-8") as f:
        for line in f:
            parts = [part.strip() for part in line.split("#", 1)[0].split(";")]
            if len(parts) < 5 or parts[4]:
                continue
            code_point = int(parts[0], 16)
            mapped = [int(x, 16) for x in parts[full].split()]
            if mapped != [code_point]:
                mappings[code_point] = mapped
            else:
                mappings.pop(code_point, None)
    return sorted(mappings.items())


def compatibility_forms(unicode_data):
    """Returns the full-width form of every code point that has one, as text-transform: full-width maps them
    (css-text-4/#valdef-text-transform-full-width): the code point whose <wide> decomposition is the code point, or
    the <narrow> decomposition of a half-width form."""
    forms = {}
    with open(unicode_data, encoding="utf-8") as f:
        for line in f:
            fields = line.split(";")
            parts = fields[5].split()
            if len(parts) != 2 or parts[0] not in ("<wide>", "<narrow>"):
                continue
            code_point, base = int(fields[0], 16), int(parts[1], 16)
            source, target = (base, code_point) if parts[0] == "<wide>" else (code_point, base)
            if forms.get(source, target) != target:
                raise SystemExit("gen_unicode: U+%04X has two full-width forms" % source)
            forms[source] = target
    return sorted(forms.items())


def small_kana(unicode_data):
    """Returns the full-size form of every small kana (css-text-4/#small-kana): the code point named as the small one
    is, without SMALL."""
    names = {}
    with open(unicode_data, encoding="utf-8") as f:
        for line in f:
            fields = line.split(";")
            names[fields[1]] = int(fields[0], 16)
    pattern = re.compile(r"^((?:HALFWIDTH )?(?:HIRAGANA|KATAKANA) LETTER )SMALL (.*)$")
    forms = {}
    for name, code_point in names.items():
        match = pattern.match(name)
        if match is None:
            continue
        target = names.get(match.group(1) + match.group(2))
        if target is None:
            raise SystemExit("gen_unicode: %s has no full-size form" % name)
        forms[code_point] = target
    return sorted(forms.items())


# The styles of the Mathematical Alphanumeric Symbols, in the order of PrUnicodeMathVariant, each with the prefixes of
# the names of its characters. The names of the letterlike symbols that fill the holes of the SMP's alphabets begin
# with the style alone, such as SCRIPT, BLACK-LETTER (fraktur) and DOUBLE-STRUCK CAPITAL. PLANCK CONSTANT is italic h.
# These are MathML's mathvariant mappings (mathml-core/#new-text-transform-mappings).
MATH_VARIANTS = [
    ("Bold", ["MATHEMATICAL BOLD "]),
    ("Italic", ["MATHEMATICAL ITALIC "]),
    ("BoldItalic", ["MATHEMATICAL BOLD ITALIC "]),
    ("Script", ["MATHEMATICAL SCRIPT ", "SCRIPT "]),
    ("BoldScript", ["MATHEMATICAL BOLD SCRIPT "]),
    ("Fraktur", ["MATHEMATICAL FRAKTUR ", "BLACK-LETTER "]),
    ("DoubleStruck", ["MATHEMATICAL DOUBLE-STRUCK ", "DOUBLE-STRUCK CAPITAL ", "ARABIC MATHEMATICAL DOUBLE-STRUCK "]),
    ("BoldFraktur", ["MATHEMATICAL BOLD FRAKTUR "]),
    ("SansSerif", ["MATHEMATICAL SANS-SERIF "]),
    ("BoldSansSerif", ["MATHEMATICAL SANS-SERIF BOLD "]),
    ("SansSerifItalic", ["MATHEMATICAL SANS-SERIF ITALIC "]),
    ("SansSerifBoldItalic", ["MATHEMATICAL SANS-SERIF BOLD ITALIC "]),
    ("Monospace", ["MATHEMATICAL MONOSPACE "]),
    ("Initial", ["ARABIC MATHEMATICAL INITIAL "]),
    ("Tailed", ["ARABIC MATHEMATICAL TAILED "]),
    ("Looped", ["ARABIC MATHEMATICAL LOOPED "]),
    ("Stretched", ["ARABIC MATHEMATICAL STRETCHED "]),
]


def math_variants(unicode_data):
    """Returns the mathematical alphanumeric form of every code point that has one, as (variant << 21 | code point,
    form) pairs in order, where variant indexes MATH_VARIANTS. A form is the code point whose <font> decomposition is
    the code point, in the style whose name prefix is the longest that the form's name begins with. A letterlike symbol
    that fills a hole maps only an ASCII letter, because DOUBLE-STRUCK CAPITAL GAMMA and PI are not forms of any
    mathvariant."""
    prefixes = sorted(((prefix, index) for index, (_, names) in enumerate(MATH_VARIANTS) for prefix in names),
                      key=lambda pair: -len(pair[0]))
    forms = {}
    with open(unicode_data, encoding="utf-8") as f:
        for line in f:
            fields = line.split(";")
            parts = fields[5].split()
            if len(parts) != 2 or parts[0] != "<font>":
                continue
            name = fields[1]
            code_point = int(fields[0], 16)
            source = int(parts[1], 16)
            # MathML Core's tables have no ligature.
            if " LIGATURE " in name:
                continue
            if name == "PLANCK CONSTANT":
                forms[1 << 21 | source] = code_point
                continue
            for prefix, index in prefixes:
                if name.startswith(prefix):
                    if prefix.startswith("MATHEMATICAL ") or prefix.startswith("ARABIC ") or source < 0x80:
                        forms[index << 21 | source] = code_point
                    break
    return sorted(forms.items())


def case_folding(path):
    """Returns the full case folding of every code point that does not fold to itself: the mappings of status C, which
    the simple and full foldings share, and those of status F, which only the full folding has."""
    mappings = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            parts = [part.strip() for part in line.split("#", 1)[0].split(";")]
            if len(parts) < 3 or parts[1] not in ("C", "F"):
                continue
            mappings[int(parts[0], 16)] = [int(x, 16) for x in parts[2].split()]
    if max(len(m) for m in mappings.values()) > 3:
        raise SystemExit("gen_unicode: %s folds a code point to more than three" % path)
    return sorted(mappings.items())


def simple_uppercase(unicode_data):
    """Returns the simple uppercase mapping of every code point that has one: UnicodeData's single code point."""
    mappings = {}
    with open(unicode_data, encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\n").split(";")
            if parts[UPPERCASE[0]]:
                mappings[int(parts[0], 16)] = int(parts[UPPERCASE[0]], 16)
    return sorted(mappings.items())


def simple_folding(path):
    """Returns the simple case folding of every code point that does not fold to itself: the mappings of status C and
    S."""
    mappings = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            parts = [part.strip() for part in line.split("#", 1)[0].split(";")]
            if len(parts) < 3 or parts[1] not in ("C", "S"):
                continue
            mappings[int(parts[0], 16)] = int(parts[2], 16)
    return sorted(mappings.items())


def case_orbits(simple_folds):
    """Returns, for every code point that shares its simple case folding with another, the next code point of that set
    in ascending order, the last leading back to the first."""
    sets = {}
    for code_point, folded in simple_folds:
        sets.setdefault(folded, {folded}).add(code_point)
    following = {}
    for members in sets.values():
        ordered = sorted(members)
        for i, code_point in enumerate(ordered):
            following[code_point] = ordered[(i + 1) % len(ordered)]
    return sorted(following.items())


def mapping_lookup(function, prefix):
    """Returns the definition of `function`, which writes the mapping of a code point from the tables <prefix>From and
    <prefix>To, or the code point itself if they do not hold it."""
    return ("\nuint32_t %s(uint32_t codePoint, uint32_t out[3]) {\n" % function
            + "    uint32_t at = lowerBound(Span(%sFrom), codePoint);\n" % prefix
            + "    if (at == countOf(%sFrom) || %sFrom[at] != codePoint) {\n" % (prefix, prefix)
            + "        out[0] = codePoint;\n        return 1;\n    }\n    uint32_t count = 0;\n"
            + "    while (count < 3 && %sTo[at][count] != 0) {\n" % prefix
            + "        out[count] = %sTo[at][count];\n        ++count;\n    }\n" % prefix
            + "    return count;\n}\n")




def single_lookup(function, prefix):
    """Returns the definition of `function`, which returns the mapping of a code point from the tables <prefix>From
    and <prefix>To, or the code point itself if they do not hold it."""
    return ("\nuint32_t %s(uint32_t codePoint) {\n" % function
            + "    uint32_t at = lowerBound(Span(%sFrom), codePoint);\n" % prefix
            + "    return at != countOf(%sFrom) && %sFrom[at] == codePoint ? %sTo[at] : codePoint;\n}\n"
            % (prefix, prefix, prefix))


def canonical(unicode_data):
    """Returns the canonical decomposition mapping of each code point that has one, one level deep, the compatibility
    decomposition mapping of each code point whose mapping is tagged, one level deep, and the Canonical_Combining_Class
    of each code point whose class is not zero."""
    decompositions = {}
    compatibility = {}
    classes = {}
    with open(unicode_data, encoding="utf-8") as f:
        for line in f:
            fields = line.split(";")
            code_point = int(fields[0], 16)
            if fields[3] != "0":
                classes[code_point] = int(fields[3])
            parts = fields[5].split()
            if parts and not parts[0].startswith("<"):
                decompositions[code_point] = [int(part, 16) for part in parts]
            elif parts:
                compatibility[code_point] = [int(part, 16) for part in parts[1:]]
    return decompositions, compatibility, classes


def emit_normalization(path, ucd):
    decompositions, compatibility, classes = canonical(os.path.join(ucd, "UnicodeData.txt"))

    def full(code_point):
        parts = decompositions.get(code_point)
        return [code_point] if parts is None else [c for part in parts for c in full(part)]

    def full_compatibility(code_point):
        parts = decompositions.get(code_point, compatibility.get(code_point))
        return [code_point] if parts is None else [c for part in parts for c in full_compatibility(part)]

    excluded = set()
    with open(os.path.join(ucd, "CompositionExclusions.txt"), encoding="utf-8") as f:
        for line in f:
            data = line.split("#", 1)[0].strip()
            if data:
                first, _, last = data.partition("..")
                excluded.update(range(int(first, 16), int(last or first, 16) + 1))
    # A primary composite has a canonical decomposition of two code points, the first a starter, and is not in
    # Full_Composition_Exclusion: an exclusion that the file lists, a singleton, or a non-starter decomposition.
    composites = sorted((parts[0] << 21 | parts[1], code_point) for code_point, parts in decompositions.items()
                        if len(parts) == 2 and code_point not in excluded and code_point not in classes
                        and parts[0] not in classes)
    decomposed = sorted(decompositions)
    starts = [0]
    pool = []
    for code_point in decomposed:
        pool += full(code_point)
        starts.append(len(pool))
    # The code points whose full compatibility decomposition is not their full canonical one: a tagged mapping, or one
    # that a tagged mapping in it changes.
    compatible = sorted(cp for cp in set(decompositions) | set(compatibility) if full_compatibility(cp) != full(cp))
    compatible_starts = [0]
    compatible_pool = []
    for code_point in compatible:
        compatible_pool += full_compatibility(code_point)
        compatible_starts.append(len(compatible_pool))
    head = [NORMALIZATION_BANNER, '\n#include "unicode/src/unicode_normalization.h"\n\n#include "pr/count_of.h"\n'
            '#include "pr/search.h"\n']
    body = ["\nnamespace {\n",
            "\n// The code points that have a canonical decomposition, in order, other than the Hangul syllables.\n",
            table("constexpr uint32_t kDecomposed[]", ["0x%05x" % cp for cp in decomposed], 8),
            "\n// Where the full canonical decomposition of each decomposed code point starts in kDecompositions. The "
            "next\n// start ends it.\n",
            table("constexpr uint16_t kDecompositionStarts[]", starts, 16),
            table("constexpr uint32_t kDecompositions[]", ["0x%05x" % cp for cp in pool], 8),
            "\n// The code points whose full compatibility decomposition differs from their full canonical one, in "
            "order, and\n// where each one's starts in kCompatibilityDecompositions. The next start ends it.\n",
            table("constexpr uint32_t kCompatibilityDecomposed[]", ["0x%05x" % cp for cp in compatible], 8),
            table("constexpr uint16_t kCompatibilityStarts[]", compatible_starts, 16),
            table("constexpr uint32_t kCompatibilityDecompositions[]", ["0x%05x" % cp for cp in compatible_pool], 8),
            "\n// The pairs that compose to a primary composite, as the first code point << 21 | the second, in order, "
            "and\n// the composite of each pair.\n",
            table("constexpr uint64_t kCompositionPairs[]", ["0x%011x" % key for key, _ in composites], 6),
            table("constexpr uint32_t kComposites[]", ["0x%05x" % cp for _, cp in composites], 8),
            "\n} // namespace\n",
            "\nuint32_t unicodeDecomposition(uint32_t codePoint, const uint32_t* PR_NULLABLE* PR_NONNULL out) {\n"
            "    uint32_t at = lowerBound(Span(kDecomposed), codePoint);\n"
            "    if (at == countOf(kDecomposed) || kDecomposed[at] != codePoint)\n"
            "        return 0;\n"
            "    *out = kDecompositions + kDecompositionStarts[at];\n"
            "    return uint32_t(kDecompositionStarts[at + 1] - kDecompositionStarts[at]);\n}\n",
            "\nuint32_t unicodeCompatibilityDecomposition(uint32_t codePoint, const uint32_t* PR_NULLABLE* PR_NONNULL "
            "out) {\n"
            "    uint32_t at = lowerBound(Span(kCompatibilityDecomposed), codePoint);\n"
            "    if (at == countOf(kCompatibilityDecomposed) || kCompatibilityDecomposed[at] != codePoint)\n"
            "        return unicodeDecomposition(codePoint, out);\n"
            "    *out = kCompatibilityDecompositions + kCompatibilityStarts[at];\n"
            "    return uint32_t(kCompatibilityStarts[at + 1] - kCompatibilityStarts[at]);\n}\n",
            "\nbool unicodeComposition(uint32_t first, uint32_t second, uint32_t* composite) {\n"
            "    uint64_t key = uint64_t(first) << 21 | second;\n"
            "    uint32_t at = lowerBound(Span(kCompositionPairs), key);\n"
            "    if (at == countOf(kCompositionPairs) || kCompositionPairs[at] != key)\n"
            "        return false;\n"
            "    *composite = kComposites[at];\n"
            "    return true;\n}\n"]
    write(path, namespaced(head, body))


def emit_idna(path, ucd):
    spans = []
    with open(os.path.join(ucd, "IdnaMappingTable.txt"), encoding="utf-8") as f:
        for line in f:
            data = line.split("#", 1)[0].strip()
            if not data:
                continue
            parts = [part.strip() for part in data.split(";")]
            first, _, last = parts[0].partition("..")
            status = parts[1]
            if status not in IDNA_STATUS:
                raise SystemExit("gen_unicode: an IDNA status that IdnaStatus lacks: %s" % status)
            mapping = tuple(int(c, 16) for c in parts[2].split()) if len(parts) > 2 else ()
            spans.append((int(first, 16), int(last or first, 16), status, mapping))
    # Adjacent spans with the same status and mapping are one range.
    merged = []
    for first, last, status, mapping in spans:
        if merged and merged[-1][1] + 1 == first and merged[-1][2:] == (status, mapping):
            merged[-1] = (merged[-1][0], last, status, mapping)
            continue
        if (merged[-1][1] + 1 if merged else 0) != first:
            raise SystemExit("gen_unicode: the IDNA Mapping Table skips U+%04X" % (merged[-1][1] + 1))
        merged.append((first, last, status, mapping))
    if merged[-1][1] != MAX_CODE_POINT:
        raise SystemExit("gen_unicode: the IDNA Mapping Table ends before U+10FFFF")
    offsets = {}
    pool = []
    entries = []
    for _, _, status, mapping in merged:
        if len(mapping) >= 32:
            raise SystemExit("gen_unicode: an IDNA mapping of %d code points" % len(mapping))
        if mapping not in offsets:
            offsets[mapping] = len(pool)
            pool += mapping
        entries.append(offsets[mapping] << 8 | len(mapping) << 3 | IDNA_STATUS.index(status))
    head = [IDNA_BANNER, '\n#include "unicode/src/unicode_idna.h"\n\n#include "pr/count_of.h"\n#include "pr/search.h"\n']
    body = ["\nnamespace {\n",
            "\n" + enum_order(["IdnaStatus_" + status.capitalize() for status in IDNA_STATUS]),
            "\n// The first code point of each range of the table, in order.\n",
            table("constexpr uint32_t kIdnaFirsts[]", ["0x%05x" % first for first, _, _, _ in merged], 8),
            "\n// Each range's entry: where its mapping starts in kIdnaMappings << 8 | the mapping's length << 3 | the "
            "status.\n",
            table("constexpr uint32_t kIdnaEntries[]", ["0x%07x" % entry for entry in entries], 8),
            table("constexpr uint32_t kIdnaMappings[]", ["0x%05x" % cp for cp in pool], 8),
            "\n} // namespace\n",
            "\nUnicodeIdnaMapping unicodeIdnaMapping(uint32_t codePoint) {\n"
            "    uint32_t at = upperBound(Span(kIdnaFirsts), codePoint) - 1;\n"
            "    uint32_t entry = kIdnaEntries[at];\n"
            "    UnicodeIdnaMapping mapping{};\n"
            "    mapping.status = IdnaStatus(entry & 7);\n"
            "    mapping.count = entry >> 3 & 31;\n"
            "    mapping.codePoints = kIdnaMappings + (entry >> 8);\n"
            "    return mapping;\n}\n"]
    write(path, namespaced(head, body))


def emit_line_break(path, ucd):
    classes = fill("XX", [])
    with open(os.path.join(ucd, "LineBreak.txt"), encoding="utf-8") as f:
        for line in f:
            missing = MISSING.match(line)
            if missing:
                first, last = int(missing.group(1), 16), int(missing.group(2), 16)
                classes[first:last + 1] = [missing.group(3)] * (last - first + 1)
    for first, last, value in ranges(os.path.join(ucd, "LineBreak.txt")):
        classes[first:last + 1] = [value] * (last - first + 1)
    unknown = set(classes) - set(LINE_BREAK_CLASSES)
    if unknown:
        raise SystemExit("gen_unicode: Line_Break values PrUnicodeLineBreakClass lacks: %s"
                         % ", ".join(sorted(unknown)))
    flags = [0] * (MAX_CODE_POINT + 1)
    categories = fill("Cn", ranges(os.path.join(ucd, "DerivedGeneralCategory.txt")))
    for code_point, category in enumerate(categories):
        if category == "Pi":
            flags[code_point] |= 1 << LINE_BREAK_FLAGS["InitialQuote"]
        elif category == "Pf":
            flags[code_point] |= 1 << LINE_BREAK_FLAGS["FinalQuote"]
        elif category in ("Mn", "Mc"):
            flags[code_point] |= 1 << LINE_BREAK_FLAGS["Mark"]
    for first, last, value in ranges(os.path.join(ucd, "EastAsianWidth.txt")):
        if value in ("F", "W", "H"):
            for code_point in range(first, last + 1):
                flags[code_point] |= 1 << LINE_BREAK_FLAGS["EastAsian"]
    emoji = os.path.join(ucd, "emoji", "emoji-data.txt")
    if not os.path.exists(emoji):
        emoji = os.path.join(ucd, "emoji-data.txt")
    for first, last, value in ranges(emoji):
        if value != "Extended_Pictographic":
            continue
        for code_point in range(first, last + 1):
            if categories[code_point] == "Cn":
                flags[code_point] |= 1 << LINE_BREAK_FLAGS["UnassignedPictographic"]
    index = {name: i for i, name in enumerate(LINE_BREAK_CLASSES)}
    head = [LINE_BREAK_BANNER, '\n#include "pr/unicode_line_break.h"\n\n#include "unicode/src/unicode_staged.h"\n']
    body = ["\nnamespace {\n",
            "\n" + enum_order(["PrUnicodeLineBreakClass_" + name for name in LINE_BREAK_CLASSES]),
            "\n// The class and flags of every code point, the flags above the six bits of the class.\n",
            staged("LineBreak", [index[c] | f << 6 for c, f in zip(classes, flags)], "uint16_t", "0x%03x", 16),
            "\n} // namespace\n",
            "\nPrUnicodeLineBreakClass prUnicodeLineBreakClass(uint32_t codePoint, PrUnicodeLineBreakFlags* flags) {\n"
            "    uint32_t value = unicodeStagedValue(kLineBreakTop, kLineBreakMiddle, kLineBreakLeaves, codePoint);\n"
            "    *flags = PrUnicodeLineBreakFlags(value >> 6);\n"
            "    return PrUnicodeLineBreakClass(value & 0x3f);\n}\n"]
    write(path, namespaced(head, body, public=True))


def emit_data(path, ucd):
    grapheme = fill("Other", ranges(os.path.join(ucd, "GraphemeBreakProperty.txt")))
    word = fill("Other", ranges(os.path.join(ucd, "WordBreakProperty.txt")))
    sentence = fill("Other", ranges(os.path.join(ucd, "SentenceBreakProperty.txt")))
    incb = fill("None", ranges(os.path.join(ucd, "DerivedCoreProperties.txt"), "InCB"))
    flags = [0] * (MAX_CODE_POINT + 1)
    for first, last, value in ranges(os.path.join(ucd, "emoji", "emoji-data.txt")
                                     if os.path.isdir(os.path.join(ucd, "emoji"))
                                     else os.path.join(ucd, "emoji-data.txt")):
        for code_point in range(first, last + 1):
            flags[code_point] |= 1 << FLAG_BITS[value]
    for case in ("Lowercase", "Uppercase", "Default_Ignorable_Code_Point", "Cased", "Case_Ignorable", "ID_Start",
                 "ID_Continue"):
        for first, last, _ in ranges(os.path.join(ucd, "DerivedCoreProperties.txt"), case):
            for code_point in range(first, last + 1):
                flags[code_point] |= 1 << FLAG_BITS[case]
    for prop in ("Soft_Dotted", "Variation_Selector"):
        for first, last, _ in ranges(os.path.join(ucd, "PropList.txt"), prop):
            for code_point in range(first, last + 1):
                flags[code_point] |= 1 << FLAG_BITS[prop]
    for first, last, category in ranges(os.path.join(ucd, "DerivedGeneralCategory.txt")):
        if category in ("Mn", "Mc", "Me"):
            for code_point in range(first, last + 1):
                flags[code_point] |= 1 << FLAG_BITS["Mark"]
    for first, last, width in ranges(os.path.join(ucd, "EastAsianWidth.txt")):
        if width in ("W", "F"):
            for code_point in range(first, last + 1):
                flags[code_point] |= 1 << FLAG_BITS["East_Asian_Wide"]
    # The code points that NFD changes (NFD_Quick_Check=No): those with a canonical decomposition, and the Hangul
    # syllables, which decompose by algorithm.
    decompositions, _, _ = canonical(os.path.join(ucd, "UnicodeData.txt"))
    for code_point in list(decompositions) + list(range(0xAC00, 0xD7A4)):
        flags[code_point] |= 1 << FLAG_BITS["Canonical_Decomposition"]
    codes = script_codes(os.path.join(ucd, "PropertyValueAliases.txt"))
    scripts = fill("Unknown", ranges(os.path.join(ucd, "Scripts.txt")))
    # The PrScript of each Script value: the position of its ISO 15924 code in the language generator's order.
    script_index = gen_locale.registry().script_index
    missing = sorted({codes[name] for name in set(scripts)} - set(script_index))
    if missing:
        raise SystemExit("gen_unicode: scripts that PrScript does not name: %s" % missing)
    # Script_Extensions. extension_sets holds each distinct set of scripts that the database lists. extension_of maps
    # each code point to one more than the index of its set, or to zero if the code point has no Script_Extensions
    # beyond its Script.
    extension_sets = []
    extension_of = [0] * (MAX_CODE_POINT + 1)
    for first, last, value in ranges(os.path.join(ucd, "ScriptExtensions.txt")):
        members = tuple(value.split())
        unknown = sorted(set(members) - set(script_index))
        if unknown:
            raise SystemExit("gen_unicode: Script_Extensions scripts that PrScript does not name: %s" % unknown)
        if members not in extension_sets:
            extension_sets.append(members)
        extension_of[first:last + 1] = [extension_sets.index(members) + 1] * (last - first + 1)
    extension_starts = [0]
    extension_scripts = []
    for members in extension_sets:
        extension_scripts.extend(script_index[code] for code in members)
        extension_starts.append(len(extension_scripts))
    joining = fill("Non_Joining", ranges(os.path.join(ucd, "DerivedJoiningType.txt")))
    vertical = fill("R", ranges(os.path.join(ucd, "VerticalOrientation.txt")))
    upper = case_mapping(os.path.join(ucd, "UnicodeData.txt"), os.path.join(ucd, "SpecialCasing.txt"), UPPERCASE)
    lower = case_mapping(os.path.join(ucd, "UnicodeData.txt"), os.path.join(ucd, "SpecialCasing.txt"), LOWERCASE)
    title = case_mapping(os.path.join(ucd, "UnicodeData.txt"), os.path.join(ucd, "SpecialCasing.txt"), TITLECASE)
    wide = compatibility_forms(os.path.join(ucd, "UnicodeData.txt"))
    kana = small_kana(os.path.join(ucd, "UnicodeData.txt"))
    variants = math_variants(os.path.join(ucd, "UnicodeData.txt"))
    folded = case_folding(os.path.join(ucd, "CaseFolding.txt"))
    simple_upper = simple_uppercase(os.path.join(ucd, "UnicodeData.txt"))
    simple_folded = simple_folding(os.path.join(ucd, "CaseFolding.txt"))
    orbits = case_orbits(simple_folded)
    category_index = {short: i for i, (short, _) in enumerate(GENERAL_CATEGORIES)}
    categories = fill("Cn", ranges(os.path.join(ucd, "DerivedGeneralCategory.txt")))
    unknown = set(categories) - set(category_index)
    if unknown:
        raise SystemExit("gen_unicode: General_Category values PrUnicodeGeneralCategory lacks: %s"
                         % ", ".join(sorted(unknown)))
    _, _, combining = canonical(os.path.join(ucd, "UnicodeData.txt"))
    classes = [0] * (MAX_CODE_POINT + 1)
    for code_point, value in combining.items():
        classes[code_point] = value

    grapheme_index = {name: i for i, name in enumerate(GRAPHEME)}
    word_index = {name: i for i, name in enumerate(WORD)}
    sentence_index = {name: i for i, name in enumerate(SENTENCE)}
    incb_index = {name: i for i, name in enumerate(INCB)}
    joining_members = list(dict.fromkeys(JOINING.values()))
    head = [DATA_BANNER, '\n#include "pr/unicode.h"\n\n#include "pr/count_of.h"\n'
            '#include "pr/search.h"\n\n#include "unicode/src/unicode_staged.h"\n']
    body = ["\nnamespace {\n",
            "\n" + enum_order([GRAPHEME_MEMBER[name] for name in GRAPHEME])
            + enum_order([WORD_MEMBER[name] for name in WORD])
            + enum_order([SENTENCE_MEMBER[name] for name in SENTENCE])
            + enum_order(list(INCB.values())) + enum_order(joining_members) + enum_order(list(VERTICAL.values()))
            + enum_order(["PrUnicodeGeneralCategory_" + name for _, name in GENERAL_CATEGORIES]),
            "\n// Each property's value for every code point.\n",
            staged("Grapheme", [grapheme_index[v] for v in grapheme], "uint8_t", "%d", 32),
            staged("Word", [word_index[v] for v in word], "uint8_t", "%d", 32),
            staged("Sentence", [sentence_index[v] for v in sentence], "uint8_t", "%d", 32),
            staged("IndicConjunct", [incb_index[v] for v in incb], "uint8_t", "%d", 32),
            staged("Flag", flags, "uint32_t", "0x%05x", 12),
            staged("Script", [script_index[codes[v]] for v in scripts], "uint8_t", "%d", 24),
            staged("ScriptExtension", extension_of, index_type(len(extension_sets) + 1), "%d", 32),
            staged("Joining", [joining_members.index(JOINING[v]) for v in joining], "uint8_t", "%d", 32),
            staged("Vertical", [list(VERTICAL).index(v) for v in vertical], "uint8_t", "%d", 32),
            staged("Combining", classes, "uint8_t", "%d", 32),
            staged("Category", [category_index[v] for v in categories], "uint8_t", "%d", 32),
            "\n// The sets of Script_Extensions. Each set runs from its start in kScriptExtensionScripts to the next set's start.\n",
            table("constexpr uint16_t kScriptExtensionStarts[]", extension_starts, 16),
            table("constexpr uint8_t kScriptExtensionScripts[]", extension_scripts, 24),
            "\nstatic_assert(%d <= kPrUnicodeMaxScriptExtensions, \"a set of Script_Extensions is past the most\");\n"
            % max(len(members) for members in extension_sets),
            "\n// Code points whose uppercase differs from themselves, in order, and what they map to: up to "
            "three code\n// points, padded with zeros.\n",
            table("constexpr uint32_t kUpperFrom[]", ["0x%06x" % cp for cp, _ in upper], 8),
            table("constexpr uint32_t kUpperTo[][3]",
                  ["{%s}" % ", ".join("0x%06x" % c for c in (m + [0, 0])[:3]) for _, m in upper],
                  3),
            "\n// Code points whose lowercase differs from themselves, in order, and what they map to: up to "
            "three code\n// points, padded with zeros.\n",
            table("constexpr uint32_t kLowerFrom[]", ["0x%06x" % cp for cp, _ in lower], 8),
            table("constexpr uint32_t kLowerTo[][3]",
                  ["{%s}" % ", ".join("0x%06x" % c for c in (m + [0, 0])[:3]) for _, m in lower],
                  3),
            "\n// Code points whose titlecase differs from themselves, in order, and what they map to: up to "
            "three code\n// points, padded with zeros.\n",
            table("constexpr uint32_t kTitleFrom[]", ["0x%06x" % cp for cp, _ in title], 8),
            table("constexpr uint32_t kTitleTo[][3]",
                  ["{%s}" % ", ".join("0x%06x" % c for c in (m + [0, 0])[:3]) for _, m in title],
                  3),
            "\n// Code points that have a full-width form, in order, and that form.\n",
            table("constexpr uint32_t kWideFrom[]", ["0x%06x" % cp for cp, _ in wide], 8),
            table("constexpr uint32_t kWideTo[]", ["0x%06x" % m for _, m in wide], 8),
            "\n// Small kana, in order, and their full-size forms.\n",
            table("constexpr uint32_t kKanaFrom[]", ["0x%06x" % cp for cp, _ in kana], 8),
            table("constexpr uint32_t kKanaTo[]", ["0x%06x" % m for _, m in kana], 8),
            "\n// The code points that have a mathematical alphanumeric form, each keyed by its PrUnicodeMathVariant in "
            "the bits\n// above its 21, in order, and that form.\n",
            table("constexpr uint32_t kMathFrom[]", ["0x%07x" % cp for cp, _ in variants], 8),
            table("constexpr uint32_t kMathTo[]", ["0x%06x" % m for _, m in variants], 8),
            "\n// Code points whose simple uppercase differs from themselves, in order, and that uppercase.\n",
            table("constexpr uint32_t kSimpleUpperFrom[]", ["0x%06x" % cp for cp, _ in simple_upper], 8),
            table("constexpr uint32_t kSimpleUpperTo[]", ["0x%06x" % m for _, m in simple_upper], 8),
            "\n// Code points that do not fold to themselves, in order, and their simple case foldings.\n",
            table("constexpr uint32_t kSimpleFoldFrom[]", ["0x%06x" % cp for cp, _ in simple_folded], 8),
            table("constexpr uint32_t kSimpleFoldTo[]", ["0x%06x" % m for _, m in simple_folded], 8),
            "\n// Code points that share their simple case folding with others, in order, and the next of them.\n",
            table("constexpr uint32_t kOrbitFrom[]", ["0x%06x" % cp for cp, _ in orbits], 8),
            table("constexpr uint32_t kOrbitTo[]", ["0x%06x" % m for _, m in orbits], 8),
            "\n// Code points that do not fold to themselves, in order, and their full case foldings: up to three code "
            "points,\n// padded with zeros.\n",
            table("constexpr uint32_t kFoldFrom[]", ["0x%06x" % cp for cp, _ in folded], 8),
            table("constexpr uint32_t kFoldTo[][3]",
                  ["{%s}" % ", ".join("0x%06x" % c for c in (m + [0, 0])[:3]) for _, m in folded],
                  3),
            "\n} // namespace\n",
            "\nPrUnicodeGraphemeBreak prUnicodeGraphemeBreak(uint32_t codePoint) {\n"
            "    return PrUnicodeGraphemeBreak(unicodeStagedValue(kGraphemeTop, kGraphemeMiddle, kGraphemeLeaves, codePoint));\n}\n",
            "\nPrUnicodeWordBreak prUnicodeWordBreak(uint32_t codePoint) {\n"
            "    return PrUnicodeWordBreak(unicodeStagedValue(kWordTop, kWordMiddle, kWordLeaves, codePoint));\n}\n",
            "\nPrUnicodeSentenceBreak prUnicodeSentenceBreak(uint32_t codePoint) {\n"
            "    return PrUnicodeSentenceBreak(unicodeStagedValue(kSentenceTop, kSentenceMiddle, kSentenceLeaves, "
            "codePoint));\n}\n",
            "\nPrUnicodeIndicConjunctBreak prUnicodeIndicConjunctBreak(uint32_t codePoint) {\n"
            "    return PrUnicodeIndicConjunctBreak(unicodeStagedValue(kIndicConjunctTop, kIndicConjunctMiddle, kIndicConjunctLeaves,\n"
            "                                          codePoint));\n}\n",
            "\nPrUnicodeFlags prUnicodeFlags(uint32_t codePoint) {\n"
            "    return PrUnicodeFlags(unicodeStagedValue(kFlagTop, kFlagMiddle, kFlagLeaves, codePoint));\n}\n",
            "\nPrScript prUnicodeScript(uint32_t codePoint) {\n"
            "    return PrScript(unicodeStagedValue(kScriptTop, kScriptMiddle, kScriptLeaves, codePoint));\n}\n",
            "\nuint32_t prUnicodeScriptExtensions(uint32_t codePoint, PrScript out[kPrUnicodeMaxScriptExtensions]) {\n"
            "    uint32_t set = unicodeStagedValue(kScriptExtensionTop, kScriptExtensionMiddle, kScriptExtensionLeaves, "
            "codePoint);\n"
            "    if (set == 0) {\n"
            "        out[0] = prUnicodeScript(codePoint);\n"
            "        return 1;\n"
            "    }\n"
            "    uint32_t count = 0;\n"
            "    for (uint32_t i = kScriptExtensionStarts[set - 1]; i < kScriptExtensionStarts[set]; ++i)\n"
            "        out[count++] = PrScript(kScriptExtensionScripts[i]);\n"
            "    return count;\n}\n",
            "\nPrUnicodeJoiningType prUnicodeJoiningType(uint32_t codePoint) {\n"
            "    return PrUnicodeJoiningType(unicodeStagedValue(kJoiningTop, kJoiningMiddle, kJoiningLeaves, codePoint));\n}\n",
            "\nPrUnicodeVerticalOrientation prUnicodeVerticalOrientation(uint32_t codePoint) {\n"
            "    return PrUnicodeVerticalOrientation(unicodeStagedValue(kVerticalTop, kVerticalMiddle, kVerticalLeaves, codePoint));\n"
            "}\n",
            "\nuint8_t prUnicodeCombiningClass(uint32_t codePoint) {\n"
            "    return uint8_t(unicodeStagedValue(kCombiningTop, kCombiningMiddle, kCombiningLeaves, codePoint));\n}\n",
            "\nPrUnicodeGeneralCategory prUnicodeGeneralCategory(uint32_t codePoint) {\n"
            "    return PrUnicodeGeneralCategory(unicodeStagedValue(kCategoryTop, kCategoryMiddle, kCategoryLeaves, codePoint));\n}\n",
            mapping_lookup("prUnicodeUppercase", "kUpper"),
            mapping_lookup("prUnicodeLowercase", "kLower"),
            mapping_lookup("prUnicodeTitlecase", "kTitle"),
            mapping_lookup("prUnicodeFold", "kFold"),
            single_lookup("prUnicodeFullWidth", "kWide"),
            single_lookup("prUnicodeSimpleUppercase", "kSimpleUpper"),
            single_lookup("prUnicodeSimpleFold", "kSimpleFold"),
            "\nconst uint32_t* prUnicodeSimpleFoldSources(uint32_t* count) {\n"
            "    *count = uint32_t(countOf(kSimpleFoldFrom));\n"
            "    return kSimpleFoldFrom;\n}\n",
            single_lookup("prUnicodeCaseOrbitNext", "kOrbit"),
            single_lookup("prUnicodeFullSizeKana", "kKana"),
            "\nuint32_t prUnicodeMathVariant(uint32_t codePoint, PrUnicodeMathVariant variant) {\n"
            "    uint32_t key = uint32_t(variant) << 21 | codePoint;\n"
            "    uint32_t at = lowerBound(Span(kMathFrom), key);\n"
            "    return at != countOf(kMathFrom) && kMathFrom[at] == key ? kMathTo[at] : codePoint;\n}\n"]
    write(path, namespaced(head, body, public=True))


EMOJI_URL = unicode_version.EMOJI_URL
PROPERTY_BANNER = gen_common.banner(__file__, UCD_URL + "PropList.txt", UCD_URL + "DerivedCoreProperties.txt",
                                    UCD_URL + "emoji/emoji-data.txt", UCD_URL + "DerivedNormalizationProps.txt",
                                    UCD_URL + "UnicodeData.txt", UCD_URL + "extracted/DerivedGeneralCategory.txt",
                                    UCD_URL + "Scripts.txt", UCD_URL + "ScriptExtensions.txt",
                                    UCD_URL + "PropertyValueAliases.txt", EMOJI_URL + "emoji-sequences.txt",
                                    EMOJI_URL + "emoji-zwj-sequences.txt")

# ECMAScript's properties of strings (ecma262/#table-binary-unicode-properties-of-strings), each a type of UTS #51's
# sequence files, in the order that their strings are stored. RGI_Emoji is all of them.
STRING_PROPERTIES = ["Basic_Emoji", "Emoji_Keycap_Sequence", "RGI_Emoji_Modifier_Sequence", "RGI_Emoji_Flag_Sequence",
                     "RGI_Emoji_Tag_Sequence", "RGI_Emoji_ZWJ_Sequence"]

# ECMAScript's binary properties (ecma262/#table-binary-unicode-properties), each with its alias and the UCD file that
# lists it. ASCII, Any and Assigned are defined by the table itself, and Bidi_Mirrored is read from UnicodeData.txt.
ECMA_BINARY = [
    ("ASCII", None, None), ("ASCII_Hex_Digit", "AHex", "PropList.txt"), ("Alphabetic", "Alpha", "DerivedCoreProperties.txt"),
    ("Any", None, None), ("Assigned", None, None), ("Bidi_Control", "Bidi_C", "PropList.txt"),
    ("Bidi_Mirrored", "Bidi_M", None), ("Case_Ignorable", "CI", "DerivedCoreProperties.txt"),
    ("Cased", None, "DerivedCoreProperties.txt"), ("Changes_When_Casefolded", "CWCF", "DerivedCoreProperties.txt"),
    ("Changes_When_Casemapped", "CWCM", "DerivedCoreProperties.txt"),
    ("Changes_When_Lowercased", "CWL", "DerivedCoreProperties.txt"),
    ("Changes_When_NFKC_Casefolded", "CWKCF", "DerivedNormalizationProps.txt"),
    ("Changes_When_Titlecased", "CWT", "DerivedCoreProperties.txt"),
    ("Changes_When_Uppercased", "CWU", "DerivedCoreProperties.txt"), ("Dash", None, "PropList.txt"),
    ("Default_Ignorable_Code_Point", "DI", "DerivedCoreProperties.txt"), ("Deprecated", "Dep", "PropList.txt"),
    ("Diacritic", "Dia", "PropList.txt"), ("Emoji", None, "emoji-data.txt"), ("Emoji_Component", "EComp", "emoji-data.txt"),
    ("Emoji_Modifier", "EMod", "emoji-data.txt"), ("Emoji_Modifier_Base", "EBase", "emoji-data.txt"),
    ("Emoji_Presentation", "EPres", "emoji-data.txt"), ("Extended_Pictographic", "ExtPict", "emoji-data.txt"),
    ("Extender", "Ext", "PropList.txt"), ("Grapheme_Base", "Gr_Base", "DerivedCoreProperties.txt"),
    ("Grapheme_Extend", "Gr_Ext", "DerivedCoreProperties.txt"), ("Hex_Digit", "Hex", "PropList.txt"),
    ("IDS_Binary_Operator", "IDSB", "PropList.txt"), ("IDS_Trinary_Operator", "IDST", "PropList.txt"),
    ("ID_Continue", "IDC", "DerivedCoreProperties.txt"), ("ID_Start", "IDS", "DerivedCoreProperties.txt"),
    ("Ideographic", "Ideo", "PropList.txt"), ("Join_Control", "Join_C", "PropList.txt"),
    ("Logical_Order_Exception", "LOE", "PropList.txt"), ("Lowercase", "Lower", "DerivedCoreProperties.txt"),
    ("Math", None, "DerivedCoreProperties.txt"), ("Noncharacter_Code_Point", "NChar", "PropList.txt"),
    ("Pattern_Syntax", "Pat_Syn", "PropList.txt"), ("Pattern_White_Space", "Pat_WS", "PropList.txt"),
    ("Quotation_Mark", "QMark", "PropList.txt"), ("Radical", None, "PropList.txt"),
    ("Regional_Indicator", "RI", "PropList.txt"), ("Sentence_Terminal", "STerm", "PropList.txt"),
    ("Soft_Dotted", "SD", "PropList.txt"), ("Terminal_Punctuation", "Term", "PropList.txt"),
    ("Unified_Ideograph", "UIdeo", "PropList.txt"), ("Uppercase", "Upper", "DerivedCoreProperties.txt"),
    ("Variation_Selector", "VS", "PropList.txt"), ("White_Space", "space", "PropList.txt"),
    ("XID_Continue", "XIDC", "DerivedCoreProperties.txt"), ("XID_Start", "XIDS", "DerivedCoreProperties.txt"),
]

# The General_Category values that group others (UAX #44, table 12).
CATEGORY_GROUPS = {"C": ["Cc", "Cf", "Cn", "Co", "Cs"], "L": ["Ll", "Lm", "Lo", "Lt", "Lu"], "LC": ["Ll", "Lt", "Lu"],
                   "M": ["Mc", "Me", "Mn"], "N": ["Nd", "Nl", "No"],
                   "P": ["Pc", "Pd", "Pe", "Pf", "Pi", "Po", "Ps"], "S": ["Sc", "Sk", "Sm", "So"],
                   "Z": ["Zl", "Zp", "Zs"]}


def merged(spans):
    """Returns the code points of `spans`, pairs of first and last, as disjoint ranges in order, none adjacent."""
    out = []
    for first, last in sorted(spans):
        if out and first <= out[-1][1] + 1:
            out[-1] = (out[-1][0], max(out[-1][1], last))
        else:
            out.append((first, last))
    return out


def value_aliases(path, prop):
    """Returns the names of each value of the property `prop` in PropertyValueAliases.txt: its short name first, then
    its long name and any other aliases."""
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            parts = [part.strip() for part in line.split("#", 1)[0].split(";")]
            if parts[0] == prop:
                # A value whose short name is its long name, such as the script Ahom, lists the name twice.
                out.append(list(dict.fromkeys(name for name in parts[1:] if name)))
    return out


def runs_by_value(values):
    """Returns the ranges of the code points that have each value of a per-code-point list, keyed by value. A value
    that is a tuple contributes to each of its members."""
    out = {}
    start = 0
    for cp in range(1, MAX_CODE_POINT + 2):
        if cp <= MAX_CODE_POINT and values[cp] == values[start]:
            continue
        members = values[start] if isinstance(values[start], tuple) else (values[start],)
        for member in members:
            spans = out.setdefault(member, [])
            if spans and spans[-1][1] + 1 == start:
                spans[-1] = (spans[-1][0], cp - 1)
            else:
                spans.append((start, cp - 1))
        start = cp
    return out


def leb128(value):
    out = []
    while True:
        byte = value & 0x7f
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return out


def encoded(spans):
    """Returns the bytes that hold `spans` as prUnicodePropertyRanges reads them: for each range, the gap from the end
    of the one before and its size less one, each in LEB128."""
    out = []
    next_cp = 0
    for first, last in spans:
        out += leb128(first - next_cp) + leb128(last - first)
        next_cp = last + 1
    return out


def name_table(declaration, entries):
    """Returns a table of names, each with its set, in the byte order that the lookup searches."""
    rows = sorted(entries, key=lambda entry: entry[0].encode("utf-8"))
    for (a, _), (b, _) in zip(rows, rows[1:]):
        if a == b:
            raise SystemExit("gen_unicode: the property name %s names two sets" % a)
    return table(declaration, ['{"%s", %d}' % (name, value) for name, value in rows], 3)


def emoji_sequences(ucd):
    """Returns each type of the emoji sequence files with its single code points, as spans, and its sequences of more
    than one, in the files' order."""
    singles = {name: [] for name in STRING_PROPERTIES}
    sequences = {name: [] for name in STRING_PROPERTIES}
    for name in ("emoji-sequences.txt", "emoji-zwj-sequences.txt"):
        with open(os.path.join(ucd, name), encoding="utf-8") as f:
            for line in f:
                parts = [part.strip() for part in line.split("#", 1)[0].split(";")]
                if len(parts) < 2:
                    continue
                kind = parts[1]
                if kind not in singles:
                    raise SystemExit("gen_unicode: an emoji sequence type that STRING_PROPERTIES lacks: %s" % kind)
                if ".." in parts[0]:
                    first, _, last = parts[0].partition("..")
                    singles[kind].append((int(first, 16), int(last, 16)))
                    continue
                code_points = [int(cp, 16) for cp in parts[0].split()]
                if len(code_points) == 1:
                    singles[kind].append((code_points[0], code_points[0]))
                else:
                    sequences[kind].append(code_points)
    return singles, sequences


def emit_properties(path, ucd):
    sets = []        # each set's ranges, in the order of its identifier

    def add(spans):
        sets.append(merged(spans))
        return len(sets) - 1

    lone = []
    files = {}
    for name, alias, source in ECMA_BINARY:
        if name == "ASCII":
            spans = [(0, 0x7f)]
        elif name == "Any":
            spans = [(0, MAX_CODE_POINT)]
        elif name == "Assigned":
            spans = [(first, last) for first, last, value in
                     ranges(os.path.join(ucd, "DerivedGeneralCategory.txt")) if value != "Cn"]
        elif name == "Bidi_Mirrored":
            spans = [(cp, cp) for cp in mirrored(os.path.join(ucd, "UnicodeData.txt"))]
        else:
            if source not in files:
                files[source] = ranges(os.path.join(ucd, source))
            spans = [(first, last) for first, last, value in files[source] if value == name]
            if not spans:
                raise SystemExit("gen_unicode: %s lists no %s" % (source, name))
        index = add(spans)
        lone += [(name, index)] + ([(alias, index)] if alias else [])

    # General_Category: each value, then each group of values.
    categories = runs_by_value(fill("Cn", ranges(os.path.join(ucd, "DerivedGeneralCategory.txt"))))
    category_sets = {}
    for value in sorted(categories):
        category_sets[value] = add(categories[value])
    for group, members in sorted(CATEGORY_GROUPS.items()):
        category_sets[group] = add([span for member in members for span in categories.get(member, [])])
    category_names = []
    for names in value_aliases(os.path.join(ucd, "PropertyValueAliases.txt"), "gc"):
        if names[0] not in category_sets:
            raise SystemExit("gen_unicode: a General_Category value without code points: %s" % names[0])
        category_names += [(name, category_sets[names[0]]) for name in names]
    lone += category_names

    # Script and Script_Extensions, which share their values' names. A code point that Scripts.txt does not list is
    # Unknown (Zzzz), and one that ScriptExtensions.txt does not list extends to its Script alone.
    script_values = value_aliases(os.path.join(ucd, "PropertyValueAliases.txt"), "sc")
    short = {}
    for names in script_values:
        for name in names:
            short[name] = names[0]
    scripts = fill("Zzzz", [(first, last, short[value])
                            for first, last, value in ranges(os.path.join(ucd, "Scripts.txt"))])
    extensions = [(script,) for script in scripts]
    for first, last, value in ranges(os.path.join(ucd, "ScriptExtensions.txt")):
        members = tuple(sorted(short[name] for name in value.split()))
        extensions[first:last + 1] = [members] * (last - first + 1)
    listed = {short[value] for _, _, value in ranges(os.path.join(ucd, "Scripts.txt"))}
    script_runs = runs_by_value(scripts)
    extension_runs = runs_by_value(extensions)
    script_names = []
    script_long_names = []
    script_sets = []
    extension_sets = []
    for index, names in enumerate(script_values):
        script_sets.append(add(script_runs.get(names[0], [])))
        extension_sets.append(add(extension_runs.get(names[0], [])))
        script_names += [(name, index) for name in names]
        # The long name follows the short one, which a script whose names are the same lists once.
        if names[0] in listed:
            script_long_names.append((names[1] if len(names) > 1 else names[0], index))

    # The properties of strings: each one's single code points as a set, and its longer strings in kStrings, where each
    # is its count of code points and then the code points, and RGI_Emoji's are all of them.
    singles, sequences = emoji_sequences(ucd)
    strings = []
    string_sets = []
    for name in STRING_PROPERTIES:
        start = len(strings)
        for code_points in sequences[name]:
            strings += [len(code_points)] + code_points
        string_sets.append((add(singles[name]), start, len(strings)))
        lone.append((name, string_sets[-1][0]))
    string_sets.append((add([span for name in STRING_PROPERTIES for span in singles[name]]), 0, len(strings)))
    lone.append(("RGI_Emoji", string_sets[-1][0]))

    if len(sets) > 0x10000:
        raise SystemExit("gen_unicode: more property sets than PrUnicodePropertySet holds")
    stream = []
    starts = []
    for spans in sets:
        starts.append(len(stream))
        stream += encoded(spans)
    starts.append(len(stream))

    head = [PROPERTY_BANNER, '\n#include "pr/unicode_property.h"\n\n#include "pr/count_of.h"\n'
            '#include "pr/search.h"\n#include "pr/string_ops.h"\n']
    body = ["\nnamespace {\n",
            "\n// A name of a property's value, or of a binary property, and what it names.\n"
            "struct PropertyName {\n    const char* name;\n    uint16_t value;\n};\n",
            "\n// The names that \\p{name} reads alone: the binary properties and the General_Category values, each "
            "with its set.\n",
            name_table("constexpr PropertyName kLoneNames[]", lone),
            "\n// The names of the General_Category values, each with its set.\n",
            name_table("constexpr PropertyName kCategoryNames[]", category_names),
            "\n// The names of the Script values, each with the value's index in kScriptSets and kExtensionSets.\n",
            name_table("constexpr PropertyName kScriptNames[]", script_names),
            "\n// The long name of each Script value that Scripts.txt lists, with its index in kScriptSets.\n",
            name_table("constexpr PropertyName kScriptLongNames[]", script_long_names),
            "\n// The set of each Script value, and of the Script_Extensions that hold it.\n",
            table("constexpr uint16_t kScriptSets[]", [str(i) for i in script_sets], 16),
            table("constexpr uint16_t kExtensionSets[]", [str(i) for i in extension_sets], 16),
            "\n// The strings of the properties of strings: each its count of code points, then the code points.\n",
            table("constexpr uint32_t kStrings[]", ["0x%x" % v for v in strings], 12),
            "\n// Each property of strings: its set, and where its strings start and end in kStrings.\n"
            "struct StringSet {\n    uint16_t set;\n    uint32_t start;\n    uint32_t end;\n};\n",
            table("constexpr StringSet kStringSets[]", ["{%d, %d, %d}" % entry for entry in string_sets], 4),
            "\n// Where each set's ranges start in kSetRanges, with the end of the last.\n",
            table("constexpr uint32_t kSetStarts[]", [str(i) for i in starts], 12),
            "\n// The ranges of each set, as encoded() writes them.\n",
            table("constexpr uint8_t kSetRanges[]", ["0x%02x" % b for b in stream], 16),
            "\n// Finds `name` in a table of names.\n"
            "bool findName(Span<const PropertyName> names, PrStringView name, uint16_t* out) {\n"
            "    uint32_t at = partitionPoint(0, names.count(),\n"
            "        [&](uint32_t i) { return prStringCompare(names[i].name, name) < 0; });\n"
            "    if (at == names.count() || prStringCompare(names[at].name, name) != 0)\n"
            "        return false;\n"
            "    *out = names[at].value;\n"
            "    return true;\n}\n",
            "\n// Reads a LEB128 number at `*at`, and moves past it.\n"
            "uint32_t readNumber(uint32_t* at) {\n"
            "    uint32_t value = 0;\n"
            "    for (uint32_t shift = 0;; shift += 7) {\n"
            "        uint8_t byte = kSetRanges[(*at)++];\n"
            "        value |= uint32_t(byte & 0x7f) << shift;\n"
            "        if ((byte & 0x80) == 0)\n"
            "            return value;\n"
            "    }\n}\n",
            "\n// The property of strings whose code points are `set`, or null.\n"
            "const StringSet* PR_NULLABLE stringSetOf(PrUnicodePropertySet set) {\n"
            "    for (const StringSet& s : kStringSets) {\n"
            "        if (s.set == set)\n"
            "            return &s;\n"
            "    }\n"
            "    return nullptr;\n}\n",
            "\n} // namespace\n",
            "\nbool prUnicodePropertyFind(PrStringView name, PrStringView value, PrUnicodePropertySet* out) {\n"
            "    if (value.data == nullptr)\n"
            "        return findName(Span(kLoneNames), name, out);\n"
            "    if (name == \"General_Category\" || name == \"gc\")\n"
            "        return findName(Span(kCategoryNames), value, out);\n"
            "    bool extensions = name == \"Script_Extensions\" || name == \"scx\";\n"
            "    uint16_t script = 0;\n"
            "    if ((!extensions && name != \"Script\" && name != \"sc\") || !findName(Span(kScriptNames), value, &script))\n"
            "        return false;\n"
            "    *out = extensions ? kExtensionSets[script] : kScriptSets[script];\n"
            "    return true;\n}\n",
            "\nbool prUnicodeScriptFind(PrStringView name, PrUnicodePropertySet* out) {\n"
            "    uint16_t script = 0;\n"
            "    if (!findName(Span(kScriptLongNames), name, &script))\n"
            "        return false;\n"
            "    *out = kScriptSets[script];\n"
            "    return true;\n}\n",
            "\nuint32_t prUnicodePropertyRanges(PrUnicodePropertySet set, PrUnicodeRange* PR_NULLABLE out, uint32_t "
            "capacity) {\n"
            "    PR_ASSERT(set + 1u < countOf(kSetStarts));\n"
            "    uint32_t count = 0;\n"
            "    uint32_t next = 0;\n"
            "    for (uint32_t at = kSetStarts[set]; at < kSetStarts[set + 1]; ++count) {\n"
            "        uint32_t first = next + readNumber(&at);\n"
            "        uint32_t last = first + readNumber(&at);\n"
            "        if (count < capacity)\n"
            "            out[count] = {first, last};\n"
            "        next = last + 1;\n"
            "    }\n"
            "    return count;\n}\n",
            "\nbool prUnicodePropertyHasStrings(PrUnicodePropertySet set) {\n"
            "    return stringSetOf(set) != nullptr;\n}\n",
            "\nuint32_t prUnicodePropertyStrings(PrUnicodePropertySet set, uint32_t* PR_NULLABLE out, uint32_t capacity) {\n"
            "    const StringSet* strings = stringSetOf(set);\n"
            "    if (strings == nullptr)\n"
            "        return 0;\n"
            "    uint32_t count = strings->end - strings->start;\n"
            "    for (uint32_t i = 0; i < count && i < capacity; ++i)\n"
            "        out[i] = kStrings[strings->start + i];\n"
            "    return count;\n}\n"]
    write(path, namespaced(head, body, public=True))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ucd", default=os.path.join(gen_common.ROOT, "third_party", unicode_version.DIRECTORY))
    ap.add_argument("--out", default=os.path.join(gen_common.ROOT, "lib", "unicode", "src"))
    args = ap.parse_args()

    classes = read(os.path.join(args.ucd, "DerivedBidiClass.txt"))
    unknown = set(classes) - set(BIDI_CLASSES)
    if unknown:
        raise SystemExit("gen_unicode: Bidi_Class values PrUnicodeBidiClass lacks: %s"
                         % ", ".join(sorted(unknown)))
    canonical = singletons(os.path.join(args.ucd, "UnicodeData.txt"))
    gen_common.write(os.path.join(args.out, "unicode_staged.h"), [gen_common.banner(__file__), STAGED_HEADER])
    emit_source(os.path.join(args.out, "unicode_bidi_data.cpp"), classes,
                brackets(os.path.join(args.ucd, "BidiBrackets.txt"), canonical),
                mirrors(os.path.join(args.ucd, "BidiMirroring.txt")),
                mirrored(os.path.join(args.ucd, "UnicodeData.txt")))
    emit_line_break(os.path.join(args.out, "unicode_line_break_data.cpp"), args.ucd)
    emit_data(os.path.join(args.out, "unicode_data.cpp"), args.ucd)
    emit_normalization(os.path.join(args.out, "unicode_normalization_data.cpp"), args.ucd)
    emit_idna(os.path.join(args.out, "unicode_idna_data.cpp"), args.ucd)
    emit_properties(os.path.join(args.out, "unicode_property_data.cpp"), args.ucd)


if __name__ == "__main__":
    main()
