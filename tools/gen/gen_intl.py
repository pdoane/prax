#!/usr/bin/env python3
"""Code generator for the locale data of lib/intl, which its build runs for the languages that the build keeps
(PR_INTL_LANGUAGES).

Reads Unicode CLDR at its pinned version, resolved as tools/gen/cldr.py resolves it, with the Unihan database for the
radical-stroke collation, and emits into lib/intl/src:

    intl_locale_data.h, .cpp         the locales whose data lib/intl holds, and the tags that name them
    intl_plural_data.h, .cpp         the plural rules of each locale, compiled, and its plural ranges
    intl_number_data.h, .cpp         each locale's number symbols and patterns, and the numbering systems' digits
    intl_currency_data.h, .cpp       the currencies' digits, and each locale's symbols and names of them
    intl_unit_data.h, .cpp           each locale's patterns of units
    intl_region_data.h, .cpp         each region's calendars, hour cycle and week
    intl_calendar_data.h, .cpp       the first day of each Japanese era
    intl_date_data.h, .cpp           each locale's names and patterns of dates in each calendar, and its day periods
    intl_zone_data.h, .cpp           each locale's names of time zones and metazones
    intl_display_data.h, .cpp        each locale's names of languages, scripts, regions, currencies and the rest
    intl_relative_data.h, .cpp       each locale's patterns of relative times
    intl_list_data.h, .cpp           each locale's patterns of lists
    intl_time_zone_data.h, .cpp      the region of each time zone of lib/date_time
    intl_collation_root_data.h, .cpp the root collation
    intl_collation_data.h, .cpp      the collations of each locale

Each service's data is a file of its own, so that a program links only the data of the services that it calls.

Usage: python3 -m tools.gen.generate intl --languages en,fr,... (tools/gen/generate.py)
"""

import argparse
import collections
import functools
import gc
import html
import os
import re
import xml.etree.ElementTree as ElementTree

from tools.gen import cldr
from tools.gen import gen_collation
from tools.gen import gen_common
from tools.gen import gen_locale
from tools.gen import perfect_hash
from tools.gen import gen_time_zone

ROOT = gen_common.ROOT

# Where the tables' files go.
OUT = os.path.join(gen_common.ROOT, "lib", "intl", "src")


def generated():
    return gen_common.banner(__file__, "CLDR")


# ----------------------------------------------------------------------------------------------------------------------
# Locales

def cldr_tag(name):
    """Returns the BCP 47 tag of a CLDR locale id, such as `zh-Hant-TW` for `zh_Hant_TW` and `ca-ES-valencia` for
    `ca_ES_VALENCIA`, as (language, script or None, region or None, variants)."""
    parts = name.split("_")
    language, script, region, variants = parts[0], None, None, []
    for part in parts[1:]:
        if len(part) == 4 and part.isalpha() and script is None and region is None and not variants:
            script = part.title()
        elif (len(part) == 2 and part.isalpha() or len(part) == 3 and part.isdigit()) and region is None and not variants:
            region = part.upper()
        else:
            variants.append(part.lower())
    return language, script, region, variants


def join(language, script, region, variants=()):
    return "-".join([language] + [p for p in (script, region) if p] + list(variants))


def minimize(likely, language, script, region):
    """Returns UTS #35's "Remove Likely Subtags" of a locale, favoring the region, as lib/locale minimizes it."""
    maximal = likely.maximize(language, script, region)
    for trial in ((maximal[0], None, None), (maximal[0], None, maximal[2]), (maximal[0], maximal[1], None)):
        if likely.maximize(*trial) == maximal:
            return trial
    return maximal


def locales(languages=None):
    """Returns the data locales, as sorted (tag, CLDR id): CLDR's locales of `languages`, a set of language subtags, or
    of every language where it is None, and each locale that one inherits from, root aside; and the available locales,
    as sorted (tag, index of its data locale): each data locale by its tag, and by its minimal tag where that names no
    other data locale. The language of FALLBACK_TAG is always among them."""
    kept = set()
    for name in cldr.locales():
        if languages is None or language_of(name) in languages or name == FALLBACK_TAG.replace("-", "_"):
            while name is not None and name not in kept:
                kept.add(name)
                name = cldr.parent(name)
    if languages is not None:
        unknown = sorted(set(languages) - {language_of(name) for name in kept})
        if unknown:
            raise SystemExit("locales: CLDR has no locale of %s" % ", ".join(unknown))
    parsed = {}
    for name in cldr.locales():
        if name == "root" or name not in kept:
            continue
        parsed[join(*cldr_tag(name))] = (name, cldr_tag(name))
    data = sorted((tag, name) for tag, (name, _) in parsed.items())
    index = {tag: i for i, (tag, _) in enumerate(data)}
    likely = gen_locale.Likely(None)
    available = dict(index)
    # Of the locales that share a minimal tag, the tag names the one with the most subtags, which the others fall back
    # to: `zh-TW` names `zh-Hant-TW` rather than `zh-Hant`.
    for tag, _ in sorted(data, key=lambda entry: (-entry[0].count("-"), entry[0])):
        language, script, region, variants = parsed[tag][1]
        if variants:
            continue
        minimal = join(*minimize(likely, language, script, region))
        if minimal not in available:
            available[minimal] = index[tag]
    return data, sorted(available.items())


def days_from_civil(year, month, day):
    """Returns the days from 1970-01-01 to a date of the proleptic Gregorian calendar."""
    year -= month <= 2
    era = year // 400
    of_era = year - era * 400
    of_year = (153 * (month + (-3 if month > 2 else 9)) + 2) // 5 + day - 1
    of_era_days = of_era * 365 + of_era // 4 - of_era // 100 + of_year
    return era * 146097 + of_era_days - 719468


def truncations(name):
    """Returns a CLDR id and each shorter id that its subtags begin, the longest first, then root."""
    parts = name.split("_")
    return ["_".join(parts[:n]) for n in range(len(parts), 0, -1)] + ["root"]


LOCALE_HEADER = """
// The locales whose data lib/intl holds (ECMA-402 #sec-available-locales), and the tags that name them.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The data locales, the build's locales of CLDR, by their tags in canonical form, sorted. A service's data is by data locale.
constexpr uint32_t kIntlDataLocaleCount = %(data)d;
extern const char* PR_NONNULL const kIntlDataLocaleTags[kIntlDataLocaleCount];

// An available locale: a tag, and the index of the data locale that it names.
struct IntlAvailableLocale {
    const char* tag;
    uint16_t data;
};

// The available locales, sorted by tag: each data locale, and its minimal tag (UTS #35, "Remove Likely Subtags") where that names no other data locale, so that `zh-TW` names
// `zh-Hant-TW`.
extern const uint32_t kIntlAvailableLocaleCount;
extern const IntlAvailableLocale kIntlAvailableLocales[];

// The parent of each data locale (UTS #35, "Parent Locales"), by index: another data locale, or kIntlRootLocale for root.
// A table that holds only what each locale changes of its parent's data is read through the parents, root last, which
// such a table indexes as kIntlRootLocale.
constexpr uint16_t kIntlRootLocale = kIntlDataLocaleCount;
extern const uint16_t kIntlDataParents[kIntlDataLocaleCount];

// The available locale of the fallback tag, %(fallback)s, which ECMA-402's DefaultLocale takes where the host's
// languages name none (#sec-defaultlocale).
constexpr uint32_t kIntlFallbackLocale = %(fallback_index)d;

} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


# The tag that ECMA-402's DefaultLocale falls back to where the host's languages name no available locale.
FALLBACK_TAG = "en-US"


def locale_files(data, available):
    tags = [tag for tag, _ in available]
    if FALLBACK_TAG not in tags:
        raise SystemExit("locales: no available locale is %s" % FALLBACK_TAG)
    header = [generated(), LOCALE_HEADER % {"data": len(data), "fallback": FALLBACK_TAG,
                                            "fallback_index": tags.index(FALLBACK_TAG)}]
    source = [generated(), '\n#include "intl/src/intl_locale_data.h"\n\n#include "pr/count_of.h"\n\n'
              'namespace pr_impl {\n']
    source.append("\nconst char* PR_NONNULL const kIntlDataLocaleTags[] = {\n")
    source += ["    %s,\n" % gen_common.c_string(tag) for tag, _ in data]
    source.append("};\n\nconst IntlAvailableLocale kIntlAvailableLocales[] = {\n")
    for tag, i in available:
        source.append("    {%s, %d},\n" % (gen_common.c_string(tag), i))
    source.append("};\n\nconst uint32_t kIntlAvailableLocaleCount = uint32_t(countOf(kIntlAvailableLocales));\n")
    source.append("\nconst uint16_t kIntlDataParents[] = {\n")
    index = {name: i for i, (_, name) in enumerate(data)}
    for tag, name in data:
        parent = cldr.parent(name)
        source.append("    %d, // %s\n" % (index.get(parent, len(data)), tag))
    source.append("};\n\n} // namespace pr_impl\n")
    return header, source


# ----------------------------------------------------------------------------------------------------------------------
# Strings

class Strings:
    """A pool of UTF-8 strings, each kept once, which a table names by its offset in the pool, shifted left by
    `size_bits`, and its size in bytes: IntlText, of 8 bits of size, or a text of a LocaleTable, of
    LOCALE_TEXT_SIZE_BITS."""

    def __init__(self, size_bits=8):
        self.pool = bytearray()
        self.offsets = {}
        self.size_bits = size_bits

    def text(self, value):
        data = value.encode("utf-8")
        if len(data) >= 1 << self.size_bits:
            raise SystemExit("a string of %d bytes is too long for the pool: %r" % (len(data), value))
        if not data:
            return 0
        if data not in self.offsets:
            self.offsets[data] = len(self.pool)
            self.pool += data
        return self.offsets[data] << self.size_bits | len(data)

    def source(self, name):
        """Returns the lines of the pool's definition: its text as UTF-8 in literals of whole characters, with a quote,
        a backslash and a control character escaped, a control character in octal of three digits, which no digit after
        it continues."""
        lines = ["\nconst char %s[] =\n" % name]
        text = self.pool.decode("utf-8")
        line = []
        width = 0
        for c in text:
            if c in '"\\':
                piece = "\\" + c
            elif ord(c) < 0x20:
                piece = "\\%03o" % ord(c)
            else:
                piece = c
            if width + len(piece) > 100:
                lines.append('    "%s"\n' % "".join(line))
                line = []
                width = 0
            line.append(piece)
            width += len(piece)
        if line or not self.pool:
            lines.append('    "%s"\n' % "".join(line))
        lines.append("    ;\n")
        return lines



# The bits of a text of a LocaleTable that hold its size in bytes, below its offset.
LOCALE_TEXT_SIZE_BITS = 9


def language_of(name):
    """Returns the language of a data locale by its CLDR id, or root."""
    return name.split("_")[0]


class LocaleTable:
    """A table of texts that each data locale holds (intl_entry.h): its strings, `common` among them, which no locale
    holds and the table's own data names, and each data locale's run of entries.

    `own` is each locale's entries, by its CLDR id, in the order of the data locales, each as [(key, text)], an
    empty text being none. A text names its offset in the strings shifted left by LOCALE_TEXT_SIZE_BITS, and its size
    in bytes."""

    def __init__(self, prefix, own, common=()):
        self.prefix = prefix
        self.strings = Strings(LOCALE_TEXT_SIZE_BITS)
        for text in common:
            self.strings.text(text)
        self.entries = []
        self.runs = []
        for name, entries in own.items():
            first = len(self.entries)
            self.entries += [(key, self.strings.text(text), name) for key, text in entries]
            self.runs.append((first, len(self.entries) - first, name))
        assert len(self.strings.pool) << LOCALE_TEXT_SIZE_BITS < 1 << 32, prefix

    def common_text(self, value):
        """Returns the value that names a text that `common` gave the table."""
        assert value.encode("utf-8") in self.strings.offsets
        return self.strings.text(value)

    def keys(self):
        """Returns the keys of the entries, sorted, whose indexes the entries hold."""
        keys = sorted({key for key, _, _ in self.entries})
        assert len(keys) <= 1 << 16, self.prefix
        return keys

    def header(self):
        return "extern const IntlLocaleTable %sTable;\n" % self.prefix

    def source(self):
        keys = self.keys()
        rank = {key: i for i, key in enumerate(keys)}
        out = self.strings.source(self.prefix + "Strings")
        out.append(gen_common.table("const uint32_t %sKeys[]" % self.prefix, ["0x%08x" % key for key in keys], 9))
        seed, buckets, displace, slots = perfect_hash.displace_keys(keys)
        out.append(gen_common.table("const uint16_t %sDisplace[]" % self.prefix, displace, 16))
        out.append(gen_common.table("const uint16_t %sSlots[]" % self.prefix, slots, 16))
        # Each locale's entries, after its name.
        for array, kind, value, per_line in (("EntryKeys", "uint16_t", lambda key, text: "%d" % rank[key], 16),
                                             ("Texts", "uint32_t", lambda key, text: "0x%08x" % text, 9)):
            out.append("\nconst %s %s%s[] = {\n" % (kind, self.prefix, array))
            for first, count, name in self.runs:
                if not count:
                    continue
                values = [value(key, text) for key, text, _ in self.entries[first:first + count]]
                out.append("    // %s\n" % name)
                out += ["    %s,\n" % ", ".join(values[at:at + per_line]) for at in range(0, len(values), per_line)]
            if not self.entries:
                out.append("    0,\n")
            out.append("};\n")
        out.append("\nconst uint32_t %sRuns[] = {\n" % self.prefix)
        for first, count, name in self.runs:
            out.append("    %d, // %s\n" % (first, name))
        out.append("    %d,\n" % len(self.entries))
        out.append(("};\n\nconst IntlLocaleTable %(p)sTable = {\n    %(p)sRuns, %(p)sEntryKeys, %(p)sTexts, "
                    "%(p)sStrings, %(p)sKeys, %(p)sDisplace, %(p)sSlots, 0x%(s)016xull, %(b)d, %(m)d,\n};\n") % {
            "p": self.prefix, "s": seed, "b": buckets - 1, "m": len(slots) - 1})
        return out

    def summary(self):
        return "%d entries, %d bytes of strings" % (len(self.entries), len(self.strings.pool))


# ----------------------------------------------------------------------------------------------------------------------
# Plural rules (UTS #35, "Language Plural Rules")

CATEGORIES = ["zero", "one", "two", "few", "many", "other"]
OPERANDS = "nivwftce"


def plural_sets(file, kind):
    """Returns the rule sets of a supplemental file of `kind`, cardinal or ordinal, as [(CLDR ids, {category: condition
    text})]. A condition is the text of a rule before its samples."""
    tree = ElementTree.parse(os.path.join(cldr.SUPPLEMENTAL, file))
    out = []
    for plurals in tree.getroot().iter("plurals"):
        if plurals.get("type") != kind:
            continue
        for rules in plurals.iter("pluralRules"):
            conditions = {}
            for rule in rules.iter("pluralRule"):
                conditions[rule.get("count")] = (rule.text or "").split("@", 1)[0].strip()
            out.append((rules.get("locales").split(), conditions))
    return out


def compile_condition(text):
    """Returns the words of a condition's program: the number of its alternatives (or), then each alternative's number
    of relations (and), then each relation's operand, negation and number of ranges in one word, its modulus or zero,
    and its ranges as pairs of bounds."""
    tokens = re.findall(r"\.\.|!=|=|%|,|[a-z]+|\d+", text)
    at = 0

    def take(expected=None):
        nonlocal at
        token = tokens[at]
        if expected is not None and token != expected:
            raise SystemExit("plural rule %r: expected %s at %s" % (text, expected, token))
        at += 1
        return token

    alternatives = [[]]
    while at < len(tokens):
        operand = take()
        if operand not in OPERANDS:
            raise SystemExit("plural rule %r: no operand %s" % (text, operand))
        modulus = 0
        if at < len(tokens) and tokens[at] == "%":
            take("%")
            modulus = int(take())
        relation = take()
        if relation not in ("=", "!="):
            raise SystemExit("plural rule %r: no relation %s" % (text, relation))
        ranges = []
        while True:
            low = int(take())
            high = low
            if at < len(tokens) and tokens[at] == "..":
                take("..")
                high = int(take())
            ranges.append((low, high))
            if at < len(tokens) and tokens[at] == ",":
                take(",")
                continue
            break
        alternatives[-1].append((OPERANDS.index(operand), relation == "!=", modulus, ranges))
        if at < len(tokens):
            joiner = take()
            if joiner == "or":
                alternatives.append([])
            elif joiner != "and":
                raise SystemExit("plural rule %r: no conjunction %s" % (text, joiner))
    words = [len(alternatives)]
    for relations in alternatives:
        words.append(len(relations))
        for operand, negated, modulus, ranges in relations:
            words += [operand | (1 << 4 if negated else 0) | len(ranges) << 8, modulus]
            for low, high in ranges:
                words += [low, high]
    return words


def plural_ranges():
    """Returns CLDR's plural ranges, as [(CLDR ids, {(start, end): result})]."""
    tree = ElementTree.parse(os.path.join(cldr.SUPPLEMENTAL, "pluralRanges.xml"))
    out = []
    for ranges in tree.getroot().iter("pluralRanges"):
        table = {(r.get("start"), r.get("end")): r.get("result") for r in ranges.iter("pluralRange")}
        out.append((ranges.get("locales").split(), table))
    return out


def by_locale(sets, name):
    """Returns the index of the set whose locales hold `name` or the longest id that its subtags begin, or of root's."""
    owners = {}
    for index, (ids, _) in enumerate(sets):
        for owner in ids:
            owners.setdefault(owner, index)
    for candidate in truncations(name):
        if candidate in owners:
            return owners[candidate]
    return None


PLURAL_HEADER = """
// The plural rules of each data locale (UTS #35, "Language Plural Rules"), compiled, and its plural ranges.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The operands of a rule, in the order of their numbers in a program.
enum {
    IntlPluralOperand_N,
    IntlPluralOperand_I,
    IntlPluralOperand_V,
    IntlPluralOperand_W,
    IntlPluralOperand_F,
    IntlPluralOperand_T,
    IntlPluralOperand_C,
    IntlPluralOperand_E,
};
typedef uint8_t IntlPluralOperand;

// The programs of the rules' conditions. A program is the number of its alternatives, which it holds if any holds, then
// each alternative: the number of its relations, which it holds if all hold, then each relation. A relation is a word of
// its operand in bits 0-3, whether it is negated in bit 4, and the number of its ranges from bit 8, then its modulus,
// zero for none, then each range as its least and greatest values.
constexpr uint32_t kIntlPluralCodeCount = %(code)d;
extern const uint32_t kIntlPluralCode[kIntlPluralCodeCount];

// A locale's rules of one type: the program of each category but other, which holds where no other does, by its offset
// in kIntlPluralCode plus one, or zero for a category that the rules lack; and the categories, as bits.
struct IntlPluralRuleSet {
    uint16_t programs[5];
    uint8_t categories;
};

// The rule sets, which the locales share.
constexpr uint32_t kIntlPluralRuleSetCount = %(sets)d;
extern const IntlPluralRuleSet kIntlPluralRuleSets[kIntlPluralRuleSetCount];

// A locale's plural ranges: the category of each range by its start's and its end's categories, as 6 by 6 indices.
struct IntlPluralRangeSet {
    uint8_t results[36];
};

// The range sets, which the locales share.
constexpr uint32_t kIntlPluralRangeSetCount = %(ranges)d;
extern const IntlPluralRangeSet kIntlPluralRangeSets[kIntlPluralRangeSetCount];

// The rules of each data locale, by its index: its cardinal and ordinal rule sets and its range set.
struct IntlPluralLocale {
    uint8_t cardinal;
    uint8_t ordinal;
    uint8_t ranges;
};

// The rules of the data locales, by index.
extern const IntlPluralLocale kIntlPluralLocales[%(locales)d];

} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def plural_files(data):
    code = []
    programs = {}
    rule_sets = []
    set_index = {}

    def rule_set(conditions):
        entry = []
        mask = 1 << 5
        for category in CATEGORIES[:5]:
            text = conditions.get(category)
            if text is None:
                entry.append(0)
                continue
            words = tuple(compile_condition(text))
            if words not in programs:
                programs[words] = len(code)
                code.extend(words)
            entry.append(programs[words] + 1)
            mask |= 1 << CATEGORIES.index(category)
        key = (tuple(entry), mask)
        if key not in set_index:
            set_index[key] = len(rule_sets)
            rule_sets.append(key)
        return set_index[key]

    cardinals = [(ids, rule_set(c)) for ids, c in plural_sets("plurals.xml", "cardinal")]
    ordinals = [(ids, rule_set(c)) for ids, c in plural_sets("ordinals.xml", "ordinal")]
    other = rule_set({})
    range_sets = []
    range_index = {}
    ranges = []
    for ids, table in plural_ranges():
        results = []
        for start in CATEGORIES:
            for end in CATEGORIES:
                results.append(CATEGORIES.index(table.get((start, end), end)))
        key = tuple(results)
        if key not in range_index:
            range_index[key] = len(range_sets)
            range_sets.append(key)
        ranges.append((ids, range_index[key]))
    # Where CLDR gives no ranges, a range takes its end's category.
    default_range = tuple(CATEGORIES.index(end) for _ in CATEGORIES for end in CATEGORIES)
    if default_range not in range_index:
        range_index[default_range] = len(range_sets)
        range_sets.append(default_range)

    rows = []
    for _, name in data:
        c = by_locale(cardinals, name)
        o = by_locale(ordinals, name)
        r = by_locale(ranges, name)
        rows.append((cardinals[c][1] if c is not None else other, ordinals[o][1] if o is not None else other,
                     ranges[r][1] if r is not None else range_index[default_range]))

    header = [generated(), PLURAL_HEADER % {"code": len(code), "sets": len(rule_sets), "ranges": len(range_sets),
                                            "locales": len(data)}]
    source = [generated(), '\n#include "intl/src/intl_plural_data.h"\n\nnamespace pr_impl {\n']
    source.append("\nconst uint32_t kIntlPluralCode[] = {\n")
    for start in range(0, len(code), 16):
        source.append("    %s,\n" % ", ".join(str(w) for w in code[start:start + 16]))
    source.append("};\n\nconst IntlPluralRuleSet kIntlPluralRuleSets[] = {\n")
    for programs_of, mask in rule_sets:
        source.append("    {{%s}, %d},\n" % (", ".join(str(p) for p in programs_of), mask))
    source.append("};\n\nconst IntlPluralRangeSet kIntlPluralRangeSets[] = {\n")
    for results in range_sets:
        source.append("    {{%s}},\n" % ", ".join(str(r) for r in results))
    source.append("};\n\nconst IntlPluralLocale kIntlPluralLocales[] = {\n")
    for (tag, _), row in zip(data, rows):
        source.append("    {%d, %d, %d}, // %s\n" % (row + (tag,)))
    source.append("};\n\n} // namespace pr_impl\n")
    print("plural rules: %d sets, %d words of programs, %d range sets" % (len(rule_sets), len(code), len(range_sets)))
    return header, source


# ----------------------------------------------------------------------------------------------------------------------
# Numbers (UTS #35, "Number Formats")

# The tokens of a pattern's affixes that stand for a symbol: the minus and plus signs, the percent and per mille signs,
# and the currency.
AFFIX_MINUS, AFFIX_PLUS, AFFIX_PERCENT, AFFIX_PER_MILLE, AFFIX_CURRENCY = "\x01", "\x02", "\x03", "\x04", "\x05"
AFFIX_TOKENS = {"-": AFFIX_MINUS, "+": AFFIX_PLUS, "%": AFFIX_PERCENT, "‰": AFFIX_PER_MILLE,
                "¤": AFFIX_CURRENCY}

# The components of a locale's number data (IntlNumberComponent), and those that are compact sets.
COMPONENTS = 6
COMPACT = (2, 3, 4, 5)

SYMBOLS = ["decimal", "group", "percentSign", "plusSign", "minusSign", "exponential", "infinity", "nan",
           "approximatelySign", "perMille", "timeSeparator"]

NUMBER_CHARACTERS = set("0123456789#@.,")


def numbering_systems():
    """Returns the numbering systems that lib/locale names (PrNumberingSystem), in its order, with None first, each as
    (type, its ten digits as code points, or None for one that is not numeric)."""
    text = open(os.path.join(cldr.SUPPLEMENTAL, "numberingSystems.xml"), encoding="utf-8").read()
    digits = {n: html.unescape(d)
              for n, d in re.findall(r'<numberingSystem id="(\w+)" type="numeric" digits="([^"]+)"', text)}
    out = [("", None)]
    for name, _ in gen_locale.bcp47_types("nu"):
        d = digits.get(name)
        out.append((name, [ord(c) for c in d] if d is not None else None))
    return out


def split_pattern(text):
    """Returns a pattern's subpatterns, split at its unquoted semicolon."""
    quoted = False
    for i, c in enumerate(text):
        if c == "'":
            quoted = not quoted
        elif c == ";" and not quoted:
            return text[:i], text[i + 1:]
    return text, None


def affix(text):
    """Returns the tokens of an affix: its literal text unquoted, with its symbols as AFFIX tokens."""
    out = []
    i = 0
    while i < len(text):
        c = text[i]
        if c == "'":
            end = text.find("'", i + 1)
            if end == i + 1:
                out.append("'")
                i += 2
                continue
            out.append(text[i + 1:end])
            i = end + 1
            continue
        if c == "¤":
            while i < len(text) and text[i] == "¤":
                i += 1
            out.append(AFFIX_CURRENCY)
            continue
        out.append(AFFIX_TOKENS.get(c, c))
        i += 1
    return "".join(out)


def number_body(text):
    """Returns the prefix, the number and the suffix of a subpattern, split where its number begins and ends outside
    quotes."""
    quoted = False
    first = last = None
    i = 0
    while i < len(text):
        c = text[i]
        if c == "'":
            quoted = not quoted
        elif not quoted and (c in NUMBER_CHARACTERS or (c == "E" and first is not None)):
            if first is None:
                first = i
            last = i
            if c == "E":
                while i + 1 < len(text) and text[i + 1] in "+0":
                    i += 1
                    last = i
        i += 1
    return text[:first], text[first:last + 1], text[last + 1:]


def grouping(number):
    """Returns the primary and secondary grouping sizes of a pattern's number, zero where it is not grouped."""
    integer = number.split(".")[0].split("E")[0]
    groups = integer.split(",")
    if len(groups) < 2:
        return 0, 0
    primary = len(groups[-1])
    secondary = len(groups[-2]) if len(groups) > 2 else primary
    return primary, secondary


@functools.lru_cache(maxsize=None)
def step_attributes(step):
    """Returns the attributes of a step of a CLDR path, as {name: value}. The caller does not change them."""
    return dict(re.findall(r"@(\w+)='([^']*)'", step))


@functools.lru_cache(maxsize=None)
def parse_pattern(text):
    """Returns a pattern as (prefix, suffix, negative prefix, negative suffix, primary grouping, secondary grouping,
    exponent digits). A pattern without a negative subpattern takes the positive one's affixes after a minus sign."""
    positive, negative = split_pattern(text)
    prefix, number, suffix = number_body(positive)
    if negative is not None:
        negative_prefix, _, negative_suffix = number_body(negative)
        negative_prefix, negative_suffix = affix(negative_prefix), affix(negative_suffix)
    else:
        negative_prefix, negative_suffix = AFFIX_MINUS + affix(prefix), affix(suffix)
    primary, secondary = grouping(number)
    exponent = number.split("E", 1)[1].lstrip("+").count("0") if "E" in number else 0
    return affix(prefix), affix(suffix), negative_prefix, negative_suffix, primary, secondary, exponent


@functools.lru_cache(maxsize=None)
def compact_pattern(text):
    """Returns a compact pattern as (number of zeros, prefix, suffix), or None for `0`, which does not compact."""
    if text.replace("\u00a4", "").strip("\u00a0 ") == "0" or "0" not in text:
        return None
    prefix, number, suffix = number_body(text)
    return number.count("0"), affix(prefix), affix(suffix)


@functools.lru_cache(maxsize=None)
def compact_key(step):
    """Returns the (magnitude, plural category, whether it is the alphaNextToNumber form) of a compact pattern's step,
    or None for a step that is not a compact pattern of a plural category."""
    attributes = step_attributes(step)
    count = attributes.get("count")
    if count not in CATEGORIES or step.split("[")[0] != "pattern":
        return None
    alt = attributes.get("alt")
    if alt not in (None, "alphaNextToNumber"):
        return None
    return len(attributes["type"]) - 1, CATEGORIES.index(count), alt is not None


def number_components(name, system):
    """Returns number_components_of for `name` and `system`, as `name`'s holder of number data has them."""
    return number_components_of(cldr.holder(name, "numbers"), system)


@functools.lru_cache(maxsize=None)
def number_components_of(name, system):
    """Returns the components of a locale's number data for a numbering system: its symbols; its patterns, which are
    the decimal, percent and scientific patterns, the currency patterns, standard and accounting, each in its form for a
    currency that does not end in a symbol next to the number (alt="alphaNextToNumber"), and the patterns of a
    currency's name by plural category; its short and long compact patterns; and the short compact patterns of a
    currency, in their two forms."""
    def resolve(*path):
        return cldr.resolve(name, ("numbers",) + path)

    symbols = tuple(resolve("symbols[@numberSystem='%s']" % system, s) or "" for s in SYMBOLS)

    def pattern(kind):
        text = resolve("%sFormats[@numberSystem='%s']" % (kind, system), "%sFormatLength" % kind,
                       "%sFormat" % kind, "pattern")
        return parse_pattern(text) if text is not None else None

    def currency(kind, alt):
        last = "pattern[@alt='alphaNextToNumber']" if alt else "pattern"
        text = resolve("currencyFormats[@numberSystem='%s']" % system, "currencyFormatLength",
                       "currencyFormat[@type='%s']" % kind, last)
        return parse_pattern(text) if text is not None else None

    names = tuple(resolve("currencyFormats[@numberSystem='%s']" % system, "unitPattern[@count='%s']" % c) or ""
                  for c in CATEGORIES)
    range_pattern = resolve("miscPatterns[@numberSystem='%s']" % system, "pattern[@type='range']") or "{0}\u2013{1}"
    patterns = (pattern("decimal"), pattern("percent"), pattern("scientific"), currency("standard", False),
                currency("standard", True), currency("accounting", False), currency("accounting", True), names,
                range_pattern)

    def compact(prefix, alt):
        entries = []
        for path, text in cldr.children(name, prefix).items():
            key = compact_key(path[-1])
            if key is not None and key[2] == alt:
                entries.append((key[0], key[1], compact_pattern(text)))
        return tuple(sorted(entries, key=lambda e: (e[0], e[1])))

    def decimal(length):
        return ("numbers", "decimalFormats[@numberSystem='%s']" % system, "decimalFormatLength[@type='%s']" % length,
                "decimalFormat")

    money = ("numbers", "currencyFormats[@numberSystem='%s']" % system, "currencyFormatLength[@type='short']",
             "currencyFormat[@type='standard']")
    return (symbols, patterns, compact(decimal("short"), False), compact(decimal("long"), False),
            compact(money, False), compact(money, True))


NUMBER_HEADER = """
// Each data locale's number symbols and patterns (UTS #35, "Number Formats"), and the digits of the numbering systems.
//
// A text is an offset into kIntlNumberStrings, shifted left by 8, and a size in bytes: IntlText. An affix's text holds
// literal text and, as single bytes, the symbols that it places: 1 for the minus sign, 2 for the plus sign, 3 for the
// percent sign, 4 for the per mille sign and 5 for the currency.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A text of the strings: its offset into kIntlNumberStrings, shifted left by 8, and its size in bytes.
typedef uint32_t IntlText;

// The strings that the tables' texts are in, UTF-8.
extern const char kIntlNumberStrings[];

// The symbols of a numbering system in a locale, in the order of IntlNumberSymbol.
enum {
    IntlNumberSymbol_Decimal,
    IntlNumberSymbol_Group,
    IntlNumberSymbol_PercentSign,
    IntlNumberSymbol_PlusSign,
    IntlNumberSymbol_MinusSign,
    IntlNumberSymbol_Exponential,
    IntlNumberSymbol_Infinity,
    IntlNumberSymbol_Nan,
    IntlNumberSymbol_ApproximatelySign,
    IntlNumberSymbol_PerMille,
    IntlNumberSymbol_TimeSeparator,
    IntlNumberSymbol_Count,
};
typedef uint8_t IntlNumberSymbol;

// The symbols of a numbering system in a locale, by IntlNumberSymbol.
struct IntlNumberSymbols {
    IntlText symbols[IntlNumberSymbol_Count];
};

// A pattern's affixes, for positive and negative numbers, and the sizes of the groups of its integer digits: the
// primary group is the last, nearest the decimal separator, and zero where the pattern does not group.
struct IntlNumberPattern {
    IntlText prefix;
    IntlText suffix;
    IntlText negativePrefix;
    IntlText negativeSuffix;
    uint8_t primaryGroup;
    uint8_t secondaryGroup;
    uint8_t exponentDigits;     // the least digits of a scientific pattern's exponent
    bool present;               // false for a pattern that the locale lacks
};

// The patterns of a numbering system in a locale: the decimal, percent and scientific patterns; the currency patterns,
// standard and accounting, each with its form for a currency whose text next to the number is no symbol; and the
// patterns of a currency's name, "{0}" for the number and "{1}" for the name, by plural category; and the pattern of a
// range.
struct IntlNumberPatterns {
    IntlNumberPattern decimal;
    IntlNumberPattern percent;
    IntlNumberPattern scientific;
    IntlNumberPattern currency;
    IntlNumberPattern currencyAlpha;
    IntlNumberPattern accounting;
    IntlNumberPattern accountingAlpha;
    IntlText currencyNames[6];
    IntlText range;             // the pattern of a range, "{0}" its start and "{1}" its end
};

// A compact pattern of a magnitude and a plural category: the zeros of the pattern's number, which the exponent of the
// number written is the magnitude less one fewer than, and its affixes. No zeros is a magnitude that does not compact.
struct IntlCompactPattern {
    uint8_t magnitude;
    uint8_t category;           // a PrIntlPluralCategory
    uint8_t zeros;
    IntlText prefix;
    IntlText suffix;
};

// The compact patterns of a length or of a currency, in order of magnitude, then category.
struct IntlCompactSet {
    const IntlCompactPattern* PR_NULLABLE patterns;
    uint16_t count;
};

// The components of a locale's number data, each an index into its table.
enum {
    IntlNumberComponent_Symbols,
    IntlNumberComponent_Patterns,
    IntlNumberComponent_CompactShort,
    IntlNumberComponent_CompactLong,
    IntlNumberComponent_CompactCurrency,
    IntlNumberComponent_CompactCurrencyAlpha,
    IntlNumberComponent_Count,
};
typedef uint8_t IntlNumberComponent;

// A data locale's numbers: its default numbering system, the least digits of an integer that it groups, and its
// components for the Latin digits (latn).
struct IntlNumberLocale {
    uint8_t numbering;          // a PrNumberingSystem
    uint8_t minimumGrouping;
    uint16_t components[IntlNumberComponent_Count];
};

// The component that a numbering system other than latn takes where no override names it: kIntlNumberLatin for the
// locale's own component for latn, or an index into the component's table.
constexpr uint16_t kIntlNumberLatin = 0xffff;

// A component of a locale for a numbering system that differs from what kIntlNumberRoot gives, sorted by locale, then
// numbering system, then component.
struct IntlNumberOverride {
    uint16_t locale;
    uint8_t numbering;
    uint8_t component;
    uint16_t index;
};

// The number of numbering systems: PrNumberingSystem's values, None among them.
constexpr uint32_t kIntlNumberingSystemCount = %(systems)d;

// The tables of the components, and each data locale's numbers by its index, and root's last, as kIntlRootLocale
// indexes it.
extern const IntlNumberSymbols kIntlNumberSymbols[%(symbols)d];
extern const IntlNumberPatterns* PR_NONNULL const kIntlNumberPatterns[%(patterns)d];
extern const IntlCompactSet kIntlCompactSets[%(compactSets)d];
extern const IntlNumberLocale kIntlNumberLocales[%(locales)d];

// The component that each numbering system takes where no override names it, by PrNumberingSystem.
extern const uint16_t kIntlNumberRoot[kIntlNumberingSystemCount][IntlNumberComponent_Count];

// The overrides of the components.
constexpr uint32_t kIntlNumberOverrideCount = %(overrides)d;
extern const IntlNumberOverride kIntlNumberOverrides[kIntlNumberOverrideCount];

// The digits of each numbering system, by PrNumberingSystem, as code points from zero to nine, all zero for a system
// that is not numeric.
extern const uint32_t kIntlNumberingDigits[kIntlNumberingSystemCount][10];

} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def number_files(data):
    strings = Strings()
    systems = numbering_systems()
    numeric = [i for i, (_, digits) in enumerate(systems) if digits is not None]
    system_index = {name: i for i, (name, _) in enumerate(systems)}
    latin = system_index["latn"]

    tables = [[], [], [], [], [], []]
    indices = [{}, {}, {}, {}, {}, {}]
    compact_patterns = []

    def intern(component, value):
        if value not in indices[component]:
            indices[component][value] = len(tables[component])
            tables[component].append(value)
        return indices[component][value]

    def root_rule(system, component, root_value, root_latin):
        if root_value == root_latin:
            return 0xffff
        return intern(component, root_value)

    root_latin = number_components("root", "latn")
    root_rules = []
    for i, (name, _) in enumerate(systems):
        if i == 0 or i not in numeric:
            root_rules.append([0xffff] * COMPONENTS)
            continue
        values = number_components("root", name)
        root_rules.append([root_rule(name, c, values[c], root_latin[c]) for c in range(COMPONENTS)])

    rows = []
    overrides = []
    for index, (tag, name) in enumerate(list(data) + [("root", "root")]):
        own = number_components(name, "latn")
        components = [intern(c, own[c]) for c in range(COMPONENTS)]
        default = cldr.resolve(name, ("numbers", "defaultNumberingSystem")) or "latn"
        grouping_digits = int(cldr.resolve(name, ("numbers", "minimumGroupingDigits")) or "1")
        rows.append((system_index.get(default, latin), grouping_digits, components, tag))
        for system in numeric:
            if system == latin:
                continue
            values = number_components(name, systems[system][0])
            for c in range(COMPONENTS):
                rule = root_rules[system][c]
                predicted = own[c] if rule == 0xffff else tables[c][rule]
                if values[c] != predicted:
                    overrides.append((index, system, c, intern(c, values[c])))

    header = [generated(), NUMBER_HEADER % {
        "systems": len(systems), "symbols": len(tables[0]), "patterns": len(tables[1]),
        "compactSets": sum(len(tables[c]) for c in COMPACT),
        "locales": len(data) + 1, "overrides": len(overrides)}]

    def pattern_row(p):
        present = p is not None
        if p is None:
            p = ("", "", AFFIX_MINUS, "", 0, 0, 0)
        prefix, suffix, negative_prefix, negative_suffix, primary, secondary, exponent = p
        return "{%d, %d, %d, %d, %d, %d, %d, %s}" % (strings.text(prefix), strings.text(suffix),
                                                     strings.text(negative_prefix), strings.text(negative_suffix),
                                                     primary, secondary, exponent, "true" if present else "false")

    body = ["\nconst IntlNumberSymbols kIntlNumberSymbols[] = {\n"]
    for symbols in tables[0]:
        body.append("    {{%s}},\n" % ", ".join(str(strings.text(s)) for s in symbols))
    body.append("};\n")

    for i, patterns in enumerate(tables[1]):
        names = "{%s}" % ", ".join(str(strings.text(n)) for n in patterns[-2])
        body.append("\nconst IntlNumberPatterns kPatterns%d = {%s, %s, %d};\n" % (
            i, ", ".join(pattern_row(p) for p in patterns[:-2]), names, strings.text(patterns[-1])))
    body.append("\nconst IntlNumberPatterns* PR_NONNULL const kIntlNumberPatterns[] = {\n")
    for i in range(len(tables[1])):
        body.append("    &kPatterns%d,\n" % i)
    body.append("};\n")
    # The compact sets of both lengths share one table of patterns, the short sets' indices first.
    sets = []
    offsets = {}
    for c in COMPACT:
        offsets[c] = len(sets)
        sets += [None] * len(tables[c])
    sets = []
    for c in COMPACT:
        for i, entries in enumerate(tables[c]):
            name = "kCompact%d" % len(sets)
            sets.append((name, len(entries)))
            if not entries:
                continue
            body.append("\nconst IntlCompactPattern %s[] = {\n" % name)
            for magnitude, category, pattern in entries:
                zeros, prefix, suffix = pattern if pattern is not None else (0, "", "")
                compact_patterns.append(None)
                body.append("    {%d, %d, %d, %d, %d},\n" % (magnitude, category, zeros, strings.text(prefix),
                                                            strings.text(suffix)))
            body.append("};\n")
    body.append("\nconst IntlCompactSet kIntlCompactSets[] = {\n")
    for name, count in sets:
        body.append("    {nullptr, 0},\n" if count == 0 else "    {%s, %d},\n" % (name, count))
    def component_index(c, i):
        return i + offsets[c] if c in offsets and i != 0xffff else i

    body.append("};\n\nconst IntlNumberLocale kIntlNumberLocales[] = {\n")
    for system, grouping_digits, components, tag in rows:
        body.append("    {%d, %d, {%s}}, // %s\n" % (system, grouping_digits,
                                                    ", ".join(str(component_index(c, i))
                                                              for c, i in enumerate(components)), tag))
    body.append("};\n\nconst uint16_t kIntlNumberRoot[][IntlNumberComponent_Count] = {\n")
    for rules in root_rules:
        body.append("    {%s},\n" % ", ".join(str(component_index(c, i)) for c, i in enumerate(rules)))
    body.append("};\n\nconst IntlNumberOverride kIntlNumberOverrides[] = {\n")
    for locale, system, c, i in sorted(overrides):
        body.append("    {%d, %d, %d, %d},\n" % (locale, system, c, component_index(c, i)))
    body.append("};\n\nconst uint32_t kIntlNumberingDigits[][10] = {\n")
    for _, digits in systems:
        body.append("    {%s},\n" % ", ".join("0x%x" % d for d in (digits or [0] * 10)))
    body.append("};\n")

    source = [generated(), '\n#include "intl/src/intl_number_data.h"\n\n'
              'namespace pr_impl {\n']
    source += strings.source("kIntlNumberStrings")
    source += body
    source.append("\n} // namespace pr_impl\n")
    print("numbers: %d symbol sets, %d pattern sets, %d compact sets of %d patterns, %d overrides, %d bytes of strings"
          % (len(tables[0]), len(tables[1]), len(sets), len(compact_patterns), len(overrides), len(strings.pool)))
    return header, source


# ----------------------------------------------------------------------------------------------------------------------
# What a locale changes of its parent's data

def changes(data, resolve):
    """Returns the entries of a table that holds what each locale changes of its parent's data, sorted, as (locale
    index, key, text): every entry of root's, as kIntlRootLocale, and each entry of a data locale whose text differs
    from its parent's. `resolve(name)` returns a locale's resolved data as {key: text}."""
    index = {name: i for i, (_, name) in enumerate(data)}
    resolved = {name: resolve(name) for _, name in data}
    resolved["root"] = resolve("root")
    out = [(len(data), key, text) for key, text in resolved["root"].items()]
    for _, name in data:
        own = resolved[name]
        parent = resolved.get(cldr.parent(name), resolved["root"])
        for key, text in own.items():
            if parent.get(key) != text:
                out.append((index[name], key, text))
    return sorted(out)


def table_entries(data, entries, key_of):
    """Returns the entries of changes() as LocaleTable takes them: each locale's, by its CLDR id, in the order of the
    data locales and root last, each entry's key as `key_of(key)` returns it, or None for an entry the table leaves
    out."""
    names = [name for _, name in data] + ["root"]
    out = {name: [] for name in names}
    for locale, key, text in entries:
        packed = key_of(key)
        if packed is not None:
            out[names[locale]].append((packed, text))
    for rows in out.values():
        rows.sort()
    return out


# ----------------------------------------------------------------------------------------------------------------------
# Currencies

# The fields of a currency's data, in the order of IntlCurrencyField: its symbol, its narrow symbol, its name, and its
# name by plural category.
CURRENCY_FIELDS = ["symbol", "narrow", "name"] + ["name-" + c for c in CATEGORIES]


def currency_digits():
    """Returns the digits of each currency's minor unit that CLDR gives, and the default for the others."""
    text = open(os.path.join(cldr.SUPPLEMENTAL, "supplementalData.xml"), encoding="utf-8").read()
    fractions = text[text.index("<fractions>"):text.index("</fractions>")]
    digits = {code: int(d) for code, d in re.findall(r'<info iso4217="(\w+)" digits="(\d+)"', fractions)}
    return digits, digits.pop("DEFAULT")


# The English names of currencies that CLDR's supplemental data lists, and so Intl.supportedValuesOf, but that CLDR
# does not name yet, each as ISO 4217 names it, with CLDR's forms of its names by plural category.
MISSING_CURRENCY_NAMES = {
    # ISO 4217, amendment 179 (2025): the Arab Monetary Fund's unit of account.
    "XAD": {"name": "Arab Accounting Dinar", "name-one": "Arab accounting dinar", "name-other": "Arab accounting dinars"},
}


def currency_data(name):
    """Returns a locale's resolved currency data, as {(code, field): text}, English with the names that CLDR lacks
    (MISSING_CURRENCY_NAMES)."""
    out = {}
    if name == "en":
        for code, fields in MISSING_CURRENCY_NAMES.items():
            if cldr.children(name, ("numbers", "currencies", "currency[@type='%s']" % code)):
                raise SystemExit("currency %s: CLDR names it now, and MISSING_CURRENCY_NAMES is stale" % code)
            out.update({(code, field): text for field, text in fields.items()})
    for path, text in cldr.children(name, ("numbers", "currencies")).items():
        code = re.match(r"currency\[@type='(\w+)'\]", path[2])
        if code is None or len(path) != 4:
            continue
        attributes = step_attributes(path[3])
        element = path[3].split("[")[0]
        if element == "symbol" and "alt" not in attributes:
            field = "symbol"
        elif element == "symbol" and attributes.get("alt") == "narrow":
            field = "narrow"
        elif element == "displayName" and not attributes:
            field = "name"
        elif element == "displayName" and set(attributes) == {"count"} and attributes["count"] in CATEGORIES:
            field = "name-" + attributes["count"]
        else:
            continue
        out[(code.group(1), field)] = text
    return out


CURRENCY_HEADER = """
// The currencies: the digits of each one's minor unit, and each data locale's symbols and names of them, which a table
// holds only where a locale changes its parent's (kIntlDataParents).

#pragma once

#include "pr/base.h"

#include "intl/src/intl_entry.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The currencies that the data names, by their ISO 4217 codes, sorted, and the digits of each one's minor unit.
constexpr uint32_t kIntlCurrencyCount = %(currencies)d;
extern const char kIntlCurrencyCodes[kIntlCurrencyCount][3];
extern const uint8_t kIntlCurrencyDigits[kIntlCurrencyCount];

// The digits of the minor unit of a currency that the data does not name.
constexpr uint8_t kIntlCurrencyDefaultDigits = %(default)d;

// What a locale's entry for a currency holds.
enum {
    IntlCurrencyField_Symbol,
    IntlCurrencyField_NarrowSymbol,
    IntlCurrencyField_Name,
    IntlCurrencyField_NameZero,     // and then the name of each later plural category, through Other
};
typedef uint8_t IntlCurrencyField;

// The table of the currencies' texts (intl_entry.h). An entry's key is the currency from bit 4, and the field.
%(table)s
} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def currency_files(data):
    digits, default = currency_digits()
    entries = changes(data, currency_data)
    codes = sorted({key[0] for _, key, _ in entries} | set(digits))
    codes = [c for c in codes if re.fullmatch(r"[A-Z]{3}", c)]
    code_index = {c: i for i, c in enumerate(codes)}
    table = LocaleTable("kIntlCurrency", table_entries(data, entries, lambda key: code_index[key[0]] << 4 |
                                                  CURRENCY_FIELDS.index(key[1]) if key[0] in code_index else None))
    header = [generated(), CURRENCY_HEADER % {"currencies": len(codes), "default": default, "table": table.header()}]
    body = ["\nconst char kIntlCurrencyCodes[][3] = {\n"]
    body += ["    {'%s', '%s', '%s'},\n" % tuple(c) for c in codes]
    body.append("};\n\nconst uint8_t kIntlCurrencyDigits[] = {\n")
    body += ["    %d, // %s\n" % (digits.get(c, default), c) for c in codes]
    body.append("};\n")
    source = [generated(), '\n#include "intl/src/intl_currency_data.h"\n\n'
              'namespace pr_impl {\n']
    source += body
    source += table.source()
    source.append("\n} // namespace pr_impl\n")
    print("currencies: %d codes, %s" % (len(codes), table.summary()))
    return header, source


# ----------------------------------------------------------------------------------------------------------------------
# Units

# The units that ECMA-402 sanctions (ECMA-402 #table-sanctioned-single-unit-identifiers), in the order of PrIntlUnit.
UNITS = [
    "acre", "bit", "byte", "celsius", "centimeter", "day", "degree", "fahrenheit", "fluid-ounce", "foot", "gallon",
    "gigabit", "gigabyte", "gram", "hectare", "hour", "inch", "kilobit", "kilobyte", "kilogram", "kilometer", "liter",
    "megabit", "megabyte", "meter", "microsecond", "mile", "mile-scandinavian", "milliliter", "millimeter",
    "millisecond", "minute", "month", "nanosecond", "ounce", "percent", "petabyte", "pound", "second", "stone",
    "terabit", "terabyte", "week", "yard", "year",
]
UNIT_LENGTHS = ["short", "narrow", "long"]
# The fields of a unit's data, in the order of IntlUnitField: its pattern by plural category, its pattern after "per",
# and its name.
UNIT_FIELDS = ["pattern-" + c for c in CATEGORIES] + ["per", "name"]


def unit_types():
    """Returns CLDR's type of each sanctioned unit, and the compound units that CLDR names whole, each a numerator and
    denominator of sanctioned units with its type, as ({unit: type}, [(numerator, denominator, type)])."""
    types = {}
    compounds = []
    for path in cldr.children("en", ("units", "unitLength[@type='long']")):
        found = re.match(r"unit\[@type='([a-z]+)-([a-z-]+)'\]", path[2]) if len(path) > 2 else None
        if found is None:
            continue
        unit = found.group(2)
        if unit in UNITS:
            types[unit] = found.group(1) + "-" + unit
        elif "-per-" in unit:
            numerator, denominator = unit.split("-per-", 1)
            if numerator in UNITS and denominator in UNITS:
                compounds.append((numerator, denominator, found.group(1) + "-" + unit))
    missing = [u for u in UNITS if u not in types]
    if missing:
        raise SystemExit("CLDR names no unit for %s" % ", ".join(missing))
    return types, sorted(set(compounds))


def unit_data(name, types):
    """Returns a locale's resolved unit data, as {(unit, length, field): text} (unit_key), as its holder of unit data
    has it. `types` is a tuple."""
    return unit_data_of(cldr.holder(name, "units"), types)


@functools.lru_cache(maxsize=None)
def unit_data_of(name, types):
    out = {}
    for path, text in cldr.children(name, ("units",)).items():
        key = unit_key(path, types)
        if key is not None:
            out[key] = text
    return out


@functools.lru_cache(maxsize=None)
def unit_key(path, types):
    """Returns the (unit, length, field) of a path of unit data, with each compound unit's index past the sanctioned
    units, and the pattern that joins units by "per" as the unit kIntlUnitPer; or None for a path that the table leaves
    out. `types` is the units' CLDR types in the order of their indices."""
    if len(path) < 3:
        return None
    length = re.match(r"unitLength\[@type='(\w+)'\]", path[1])
    if length is None or length.group(1) not in UNIT_LENGTHS:
        return None
    length = UNIT_LENGTHS.index(length.group(1))
    if path[2] == "compoundUnit[@type='per']" and path[-1] == "compoundUnitPattern":
        return 0xff, length, 0
    unit = re.match(r"unit\[@type='([a-z-]+)'\]", path[2])
    if unit is None or unit.group(1) not in types or len(path) != 4:
        return None
    attributes = step_attributes(path[3])
    element = path[3].split("[")[0]
    if element == "unitPattern" and "case" not in attributes and attributes.get("count") in CATEGORIES:
        field = "pattern-" + attributes["count"]
    elif element == "perUnitPattern" and not attributes:
        field = "per"
    elif element == "displayName" and not attributes:
        field = "name"
    else:
        return None
    return types.index(unit.group(1)), length, UNIT_FIELDS.index(field)


UNIT_HEADER = """
// The units that numbers are formatted with: each data locale's patterns of them, which a table holds only where a
// locale changes its parent's (kIntlDataParents).

#pragma once

#include "pr/base.h"

#include "intl/src/intl_entry.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The compound units that the data names whole, a numerator and a denominator of PrIntlUnit, by their index less the
// number of sanctioned units.
struct IntlCompoundUnit {
    uint8_t numerator;
    uint8_t denominator;
};

// The numbers of the sanctioned units and the compound units, and the compound units.
constexpr uint32_t kIntlSanctionedUnitCount = %(units)d;
constexpr uint32_t kIntlCompoundUnitCount = %(compounds)d;
extern const IntlCompoundUnit kIntlCompoundUnits[kIntlCompoundUnitCount];

// The unit of the entries that hold the pattern joining two units by "per", "{0}" for the numerator and "{1}" for the
// denominator.
constexpr uint8_t kIntlUnitPer = 0xff;

// What a locale's entry for a unit and a length holds: its pattern by plural category, "{0}" for the number, its
// pattern after "per", and its name.
enum {
    IntlUnitField_PatternZero,      // and then the pattern of each later plural category, through Other
    IntlUnitField_Per = 6,
    IntlUnitField_Name,
};
typedef uint8_t IntlUnitField;

// The table of the units' texts (intl_entry.h). An entry's key is the unit's index (its PrIntlUnit less one, or a
// compound unit's index, or kIntlUnitPer) from bit 8, the length (PrIntlUnitDisplay) from bit 4, and the field.
%(table)s
} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def unit_files(data):
    types, compounds = unit_types()
    ordered = tuple([types[u] for u in UNITS] + [t for _, _, t in compounds])
    entries = changes(data, lambda name: unit_data(name, ordered))
    table = LocaleTable("kIntlUnit", table_entries(data, entries, lambda key: key[0] << 8 | key[1] << 4 | key[2]))
    header = [generated(), UNIT_HEADER % {"units": len(UNITS), "compounds": len(compounds), "table": table.header()}]
    body = ["\nconst IntlCompoundUnit kIntlCompoundUnits[] = {\n"]
    body += ["    {%d, %d}, // %s\n" % (UNITS.index(n) + 1, UNITS.index(d) + 1, t) for n, d, t in compounds]
    body.append("};\n")
    source = [generated(), '\n#include "intl/src/intl_unit_data.h"\n\n'
              'namespace pr_impl {\n']
    source += body
    source += table.source()
    source.append("\n} // namespace pr_impl\n")
    print("units: %d compound units, %s" % (len(compounds), table.summary()))
    return header, source


# ----------------------------------------------------------------------------------------------------------------------
# Regions' conventions: calendars, hour cycles and weeks (UTS #35, "Supplemental Data")

WEEKDAYS = ["sun", "mon", "tue", "wed", "thu", "fri", "sat"]
# The hour cycles of timeData's symbols, as PrHourCycle numbers them: h11 K, h12 h, h23 H, h24 k.
HOUR_CYCLES = {"K": 1, "h": 2, "H": 3, "k": 4}


def hour_cycles(entry):
    """Returns the hour cycles of a timeData entry packed as IntlRegionConventions holds them: the preferred cycle in
    bits 0-2, bit 3 where the first 12-hour cycle allowed is h11 rather than h12, and bit 4 where the first 24-hour
    cycle allowed is h24 rather than h23."""
    allowed = [HOUR_CYCLES[symbol[0]] for symbol in entry.get("allowed").split()]
    twelve = next((c for c in allowed if c <= 2), 2)
    twenty_four = next((c for c in allowed if c >= 3), 3)
    return HOUR_CYCLES[entry.get("preferred")[0]] | (twelve == 1) << 3 | (twenty_four == 4) << 4


@functools.lru_cache(maxsize=None)
def supplemental_root():
    return ElementTree.parse(os.path.join(cldr.SUPPLEMENTAL, "supplementalData.xml")).getroot()


def region_data():
    """Returns each region's calendars in order of preference, by region subtag, "001" the default; the hour cycle that
    each region, or a language in a region, prefers, by "region" or "language_region"; and each region's week, as
    {region: (first day, weekend start, weekend end, minimal days)}, each day an index of WEEKDAYS. The hour cycles are
    packed as hour_cycles packs them."""
    root = supplemental_root()
    calendars = {}
    for entry in root.iter("calendarPreference"):
        for region in entry.get("territories").split():
            calendars[region] = entry.get("ordering").split()
    hours = {}
    for entry in root.iter("hours"):
        for key in entry.get("regions").split():
            hours[key] = hour_cycles(entry)
    week = {}

    def days(element, attribute):
        out = {}
        for entry in root.iter(element):
            if entry.get("alt") is not None:
                continue
            for region in entry.get("territories").split():
                out[region] = entry.get(attribute)
        return out

    first = days("firstDay", "day")
    start = days("weekendStart", "day")
    end = days("weekendEnd", "day")
    minimum = days("minDays", "count")
    for region in set(first) | set(start) | set(end) | set(minimum) | {"001"}:
        week[region] = (WEEKDAYS.index(first.get(region, first["001"])),
                        WEEKDAYS.index(start.get(region, start["001"])),
                        WEEKDAYS.index(end.get(region, end["001"])),
                        int(minimum.get(region, minimum["001"])))
    return calendars, hours, week


REGION_HEADER = """
// The conventions of each region, by its PrRegion (UTS #35, "Supplemental Data"): its calendars in order of preference,
// the hour cycle that it prefers, and its week. A region that the data does not name takes the world's (001).

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The calendars of the regions, as PrCalendar values, each region's run in order of preference, which regions that
// prefer the same calendars share.
extern const uint8_t kIntlRegionCalendarList[%(calendars)d];

// A region's conventions: its calendars, by the offset and number of their run in kIntlRegionCalendarList; its hour
// cycles: the one that it prefers, a PrHourCycle, in bits 0-2, bit 3 where its 12-hour clocks keep h11 rather than h12,
// and bit 4 where its 24-hour clocks keep h24 rather than h23; and its week, its days as PrDateTimeWeekday values.
struct IntlRegionConventions {
    uint16_t region;
    uint16_t calendars;
    uint8_t calendarCount;
    uint8_t hourCycles;
    uint8_t firstDay;
    uint8_t weekendStart;
    uint8_t weekendEnd;
    uint8_t minimalDays;
};

// The conventions of the regions that the data names, sorted by region, the world's (001) among them.
constexpr uint32_t kIntlRegionConventionCount = %(regions)d;
extern const IntlRegionConventions kIntlRegionConventions[kIntlRegionConventionCount];

// The hour cycles of a language in a region, packed as IntlRegionConventions packs them, where they differ from the
// region's own, by the language from bit 16 and the region, sorted.
struct IntlLocaleHourCycle {
    uint32_t key;
    uint8_t hourCycles;
};

// The hour cycles of the languages in regions.
constexpr uint32_t kIntlLocaleHourCycleCount = %(hours)d;
extern const IntlLocaleHourCycle kIntlLocaleHourCycles[kIntlLocaleHourCycleCount];

} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def region_files():
    reg = gen_locale.registry()
    calendars, hours, week = region_data()
    calendar_types = [t for t, _ in gen_locale.bcp47_types("ca")]
    # timeData and calendarPreference name calendars as CLDR's calendar types, which BCP 47 aliases.
    long_names = {"gregorian": "gregory", "ethiopic-amete-alem": "ethioaa"}

    def calendar_value(name):
        name = long_names.get(name, name)
        return calendar_types.index(name) + 1

    # A region that the engine does not name, such as a user-assigned code, is left out.
    regions = sorted((set(calendars) | {k for k in hours if "_" not in k} | set(week)) & set(reg.region_index),
                     key=lambda r: reg.region_index[r])
    calendar_list = []
    runs = {}
    rows = []
    for region in regions:
        ordering = calendars.get(region, calendars["001"])
        values = tuple(calendar_value(c) for c in ordering)
        if values not in runs:
            runs[values] = len(calendar_list)
            calendar_list += values
        offset = runs[values]
        hour = hours.get(region, hours["001"])
        first, start, end, minimum = week.get(region, week["001"])
        rows.append("    {%d, %d, %d, %d, %d, %d, %d, %d}, // %s\n" % (
            reg.region_index[region], offset, len(ordering), hour, first, start, end, minimum, region))
    locale_rows = []
    for key, hour in hours.items():
        if "_" not in key:
            continue
        language, region = key.split("_")
        # A language that keeps its region's own hour cycles there needs no entry.
        if reg.language(language) is None or region not in reg.region_index or hour == hours.get(region, hours["001"]):
            continue
        locale_rows.append((reg.language_index[reg.language(language)] << 16 | reg.region_index[region], hour, key))
    locale_rows.sort()
    header = [generated(), REGION_HEADER % {"calendars": len(calendar_list), "regions": len(rows),
                                            "hours": len(locale_rows)}]
    source = [generated(), '\n#include "intl/src/intl_region_data.h"\n\nnamespace pr_impl {\n']
    source.append("\nconst uint8_t kIntlRegionCalendarList[] = {\n")
    for start in range(0, len(calendar_list), 24):
        source.append("    %s,\n" % ", ".join(str(c) for c in calendar_list[start:start + 24]))
    source.append("};\n\nconst IntlRegionConventions kIntlRegionConventions[] = {\n")
    source += rows
    source.append("};\n\nconst IntlLocaleHourCycle kIntlLocaleHourCycles[] = {\n")
    source += ["    {0x%x, %d}, // %s\n" % row for row in locale_rows]
    source.append("};\n\n} // namespace pr_impl\n")
    return header, source


# ----------------------------------------------------------------------------------------------------------------------
# Time zones

def time_zone_regions():
    """Returns the region of each zone of lib/date_time (gen_time_zone.py), in the order of their PrTimeZone values: the
    region whose subtag begins the key of its type in CLDR's BCP 47 data, or None for a zone of no region, such as UTC
    and Etc/GMT+5."""
    reg = gen_locale.registry()
    zones, links = gen_time_zone.read_database()
    primaries, _ = gen_time_zone.zone_names(zones, links)
    text = open(os.path.join(cldr.CLDR, "common", "bcp47", "timezone.xml"), encoding="utf-8").read()
    regions = {}
    for attributes in re.findall(r"<type ([^>]*?)/?>", text):
        fields = dict(re.findall(r'(\w+)="([^"]*)"', attributes))
        if fields.get("deprecated") == "true" or "alias" not in fields:
            continue
        region = fields["name"][:2].upper()
        if region in reg.region_index and fields["name"] not in ("utc", "gmt"):
            regions[fields.get("iana") or fields["alias"].split()[0]] = region
    return [regions.get(name) for name in primaries]


TIME_ZONE_HEADER = """
// The region of each time zone (pr/time_zone.h), as CLDR's BCP 47 data of zones gives it.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The regions of the zones, by PrTimeZone: a PrRegion, or None for a zone of no region.
constexpr uint32_t kIntlTimeZoneCount = %(zones)d;
extern const uint16_t kIntlTimeZoneRegions[kIntlTimeZoneCount];

} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def time_zone_files():
    reg = gen_locale.registry()
    regions = time_zone_regions()
    header = [generated(), TIME_ZONE_HEADER % {"zones": len(regions)}]
    source = [generated(), '\n#include "intl/src/intl_time_zone_data.h"\n\nnamespace pr_impl {\n']
    source.append(gen_common.table("extern const uint16_t kIntlTimeZoneRegions[kIntlTimeZoneCount]",
                                   [str(reg.region_index[r] if r else 0) for r in regions], 16))
    source.append("\n} // namespace pr_impl\n")
    return header, source


# ----------------------------------------------------------------------------------------------------------------------
# Calendars

CALENDAR_HEADER = """
// The data of the calendars (pr/intl_calendar.h): the first day of each Japanese era, in days from 1970-01-01, in the
// order that CLDR numbers the eras.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The Japanese eras' first days, sorted, by CLDR's number of the era less the number of the first. The days before them
// are in the Gregorian calendar's eras.
constexpr uint32_t kIntlJapaneseEraFirst = %(first)d;
constexpr uint32_t kIntlJapaneseEraCount = %(eras)d;
extern const int64_t kIntlJapaneseEraStarts[kIntlJapaneseEraCount];

} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def calendar_files():
    root = supplemental_root()
    japanese = next(c for c in root.iter("calendar") if c.get("type") == "japanese")
    starts = []
    for era in japanese.iter("era"):
        year, month, day = (int(part) for part in era.get("start").split("-"))
        starts.append((int(era.get("type")), days_from_civil(year, month, day)))
    starts.sort()
    first = starts[0][0]
    assert [number for number, _ in starts] == list(range(first, first + len(starts)))
    assert japanese.find("inheritEras").get("calendar") == "gregorian"
    assert all(a[1] < b[1] for a, b in zip(starts, starts[1:]))
    header = [generated(), CALENDAR_HEADER % {"first": first, "eras": len(starts)}]
    source = [generated(), '\n#include "intl/src/intl_calendar_data.h"\n\nnamespace pr_impl {\n',
              gen_common.table("extern const int64_t kIntlJapaneseEraStarts[kIntlJapaneseEraCount]",
                               [str(days) for _, days in starts], 8),
              "\n} // namespace pr_impl\n"]
    return header, source


# ----------------------------------------------------------------------------------------------------------------------
# Dates: each locale's names and patterns of each calendar (UTS #35, "Dates")

# The calendars whose data the tables hold, by their BCP 47 types, and the CLDR types of their data. The generic
# calendar, whose patterns write the era, and the Islamic calendar are held for the calendars that read them
# (DATE_FALLBACKS), the generic calendar under None.
DATE_CALENDARS = {
    "generic": "generic", "islamic": "islamic",
    "gregory": "gregorian", "buddhist": "buddhist", "coptic": "coptic", "ethiopic": "ethiopic",
    "ethioaa": "ethiopic-amete-alem", "hebrew": "hebrew", "indian": "indian", "islamic-civil": "islamic-civil",
    "islamic-tbla": "islamic-tbla", "iso8601": "iso8601", "japanese": "japanese", "persian": "persian", "roc": "roc",
}

# The calendars whose data a calendar reads after its own, in order, as CLDR's root aliases a calendar's data to theirs.
DATE_FALLBACKS = {
    "gregory": [], "generic": ["gregory"], "islamic": ["generic", "gregory"], "iso8601": ["gregory"],
    "islamic-civil": ["islamic", "generic", "gregory"], "islamic-tbla": ["islamic", "generic", "gregory"],
    "ethioaa": ["ethiopic", "generic", "gregory"],
}
DATE_DEFAULT_FALLBACKS = ["generic", "gregory"]
# The kinds of names, which a calendar reads from the Gregorian calendar and not the generic one, whose names are
# placeholders, as CLDR's root aliases them.
DATE_NAME_KINDS = ("Month", "Day", "DayPeriod", "Era")

DATE_KINDS = ["Month", "Day", "DayPeriod", "Era", "DateFormat", "TimeFormat", "DateTimeFormat", "AtTimeFormat",
              "Available", "Append", "Interval", "IntervalFallback", "ZoneFormat"]
# The formats of time zones' names that a ZoneFormat entry holds, by its index, as CLDR names them.
ZONE_FORMATS = ["gmtFormat", "gmtZeroFormat", "hourFormat", "regionFormat", "regionFormat[@type='daylight']",
                "regionFormat[@type='standard']", "fallbackFormat"]
CONTEXTS = ["format", "stand-alone"]
MONTH_WIDTHS = ["abbreviated", "narrow", "wide"]
DAY_WIDTHS = ["abbreviated", "narrow", "short", "wide"]
WEEKDAY_TYPES = ["sun", "mon", "tue", "wed", "thu", "fri", "sat"]
PERIOD_WIDTHS = ["abbreviated", "narrow", "wide"]
PERIODS = ["am", "pm", "midnight", "noon", "morning1", "morning2", "afternoon1", "afternoon2", "evening1", "evening2",
           "night1", "night2"]
ERA_WIDTHS = ["eraAbbr", "eraNarrow", "eraNames"]
LENGTHS = ["full", "long", "medium", "short"]
APPEND_REQUESTS = ["Era", "Year", "Quarter", "Month", "Week", "Day", "Day-Of-Week", "Hour", "Minute", "Second",
                   "Timezone", "Date-Timezone", "Time-Day-Of-Week"]
# The fields that an interval pattern's greatest difference names, in the order of their numbers in a key.
INTERVAL_FIELDS = "GyMdaBhHms"
# The month of the Hebrew calendar that a leap year names apart, and the number of that name in a key.
LEAP_MONTH = 7
LEAP_MONTH_NAME = 14


# The kinds of a calendar's data that are patterns, rather than names.
PATTERN_KINDS = ("DateFormat", "TimeFormat", "DateTimeFormat", "AtTimeFormat", "Available", "Append",
                 "IntervalFallback", "Interval")


@functools.lru_cache(maxsize=None)
def calendar_key(steps):
    """Returns the (kind, index) of a calendar's path, its steps after the calendar's, an index of an available format
    or an interval being its skeleton, or its skeleton and field, in place of a number; or None for a path that the
    tables leave out."""
    attrs = [step_attributes(step) for step in steps]
    part = steps[0]
    if any("alt" in a for a in attrs) or any("count" in a for a in attrs):
        return None
    if part == "months" and len(steps) == 4:
        month = int(attrs[3]["type"])
        if attrs[3].get("yeartype") == "leap":
            if month != LEAP_MONTH:
                return None
            month = LEAP_MONTH_NAME
        return "Month", CONTEXTS.index(attrs[1]["type"]) * 45 + MONTH_WIDTHS.index(attrs[2]["type"]) * 15 + month
    if part == "days" and len(steps) == 4:
        return "Day", (CONTEXTS.index(attrs[1]["type"]) * 28 + DAY_WIDTHS.index(attrs[2]["type"]) * 7 +
                       WEEKDAY_TYPES.index(attrs[3]["type"]))
    if part == "dayPeriods" and len(steps) == 4:
        if attrs[3]["type"] not in PERIODS:
            return None
        return "DayPeriod", (CONTEXTS.index(attrs[1]["type"]) * 36 + PERIOD_WIDTHS.index(attrs[2]["type"]) * 12 +
                             PERIODS.index(attrs[3]["type"]))
    if part == "eras" and len(steps) == 3:
        return "Era", ERA_WIDTHS.index(steps[1]) * 256 + int(attrs[2]["type"])
    if part in ("dateFormats", "timeFormats") and len(steps) == 4 and steps[3] == "pattern":
        return "DateFormat" if part == "dateFormats" else "TimeFormat", LENGTHS.index(attrs[1]["type"])
    if part == "dateTimeFormats" and len(steps) == 4 and steps[1].startswith("dateTimeFormatLength") and \
            steps[3] == "pattern":
        variant = attrs[2].get("type")
        if variant not in (None, "atTime"):
            return None
        return "DateTimeFormat" if variant is None else "AtTimeFormat", LENGTHS.index(attrs[1]["type"])
    if part == "dateTimeFormats" and len(steps) == 3 and steps[1] == "availableFormats":
        return "Available", attrs[2]["id"]
    if part == "dateTimeFormats" and len(steps) == 3 and steps[1] == "appendItems":
        return "Append", APPEND_REQUESTS.index(attrs[2]["request"])
    if part == "dateTimeFormats" and len(steps) == 3 and steps[2] == "intervalFormatFallback":
        return "IntervalFallback", 0
    if part == "dateTimeFormats" and len(steps) == 4 and steps[2].startswith("intervalFormatItem"):
        field = attrs[3]["id"]
        if field not in INTERVAL_FIELDS:
            return None
        return "Interval", (attrs[2]["id"], field)
    return None


def calendar_data(name, cldr_type):
    """Returns a locale's resolved data of a calendar, as {(kind, index): text} (calendar_key). A pattern's narrow
    no-break space (U+202F), as CLDR writes before a day period, is a space, as the web's implementations of ECMA-402
    write it, which pages and their tests compare formatted times against."""
    out = {}
    prefix = ("dates", "calendars", "calendar[@type='%s']" % cldr_type)
    for path, text in cldr.children(name, prefix).items():
        key = calendar_key(path[3:])
        if key is not None:
            out[key] = text.replace("\u202f", " ") if key[0] in PATTERN_KINDS else text
    return out


def day_period_rules():
    """Returns the rule sets of the day periods that a time of day writes as (the format rules of dayPeriods.xml), as
    a list of (24 periods by hour, whether it has noon), and the rule set of each locale or language that CLDR names,
    by its CLDR id. Midnight is left out: it could be the day's start or its end."""
    root = ElementTree.parse(os.path.join(cldr.SUPPLEMENTAL, "dayPeriods.xml")).getroot()
    rule_set = next(r for r in root.iter("dayPeriodRuleSet") if r.get("type") is None)
    sets = []
    by_locale = {}
    for rules in rule_set.iter("dayPeriodRules"):
        hours = [None] * 24
        noon = False
        for rule in rules.iter("dayPeriodRule"):
            period = rule.get("type")
            if rule.get("at") is not None:
                noon = noon or period == "noon"
                continue
            start = int(rule.get("from").split(":")[0])
            end = int(rule.get("before").split(":")[0])
            hour = start
            while True:
                hours[hour] = PERIODS.index(period)
                hour = (hour + 1) % 24
                if hour == end % 24:
                    break
        assert None not in hours, rules.get("locales")
        entry = (tuple(hours), noon)
        if entry not in sets:
            sets.append(entry)
        for locale in rules.get("locales").split():
            by_locale[locale] = sets.index(entry)
    return sets, by_locale


DATE_HEADER = """
// The dates of each data locale (UTS #35, "Dates"): its names of the months, days, day periods and eras of each
// calendar, its patterns, the patterns of the skeletons that it formats, and the patterns of its intervals. A locale's
// entries hold what it changes of its parent's data (kIntlDataParents). A calendar has an entry only where its data is
// not that of the calendars that a lookup reads after its own, as CLDR's root aliases them: the tabular Islamic
// calendars read the Islamic calendar's, Ethiopic's Amete Alem calendar reads Ethiopic's, ISO 8601 reads the
// Gregorian calendar's, and every other calendar reads the generic calendar's, under None, and then the Gregorian
// calendar's. The generic calendar has no names, and a lookup of a name passes over it.

#pragma once

#include "pr/base.h"

#include "intl/src/intl_entry.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The table of the dates' texts (intl_entry.h), whose strings hold the skeletons' texts too.
%(table)s
// What an entry holds, and its index:
//
// - Month: a month's name, by its context (format, stand-alone) * 45, its width (abbreviated, narrow, wide) * 15, and
//   CLDR's number of it, or 14 for the name of the Hebrew month 7 in a leap year.
// - Day: a weekday's name, by its context * 28, its width (abbreviated, narrow, short, wide) * 7, and its weekday,
//   Sunday 0.
// - DayPeriod: a day period's name, by its context * 36, its width (abbreviated, narrow, wide) * 12, and the period
//   (IntlDayPeriod).
// - Era: an era's name, by its width (abbreviated, narrow, wide) * 256, and CLDR's number of it.
// - DateFormat, TimeFormat, DateTimeFormat and AtTimeFormat: the pattern of a length (full, long, medium, short), the
//   last a date and time's that joins them with a word, as "at".
// - Available: the pattern of a skeleton, by its index in kIntlDateSkeletons.
// - Append: the pattern that appends a field that a skeleton's pattern lacks, by the field (IntlDateAppend).
// - Interval: the pattern of an interval of a skeleton whose greatest difference is a field, by the skeleton's index *
//   16 and the field's index in kIntlDateIntervalFields.
// - IntervalFallback: the pattern that joins the two ends of an interval that has no pattern of its own.
// - ZoneFormat: a format of a time zone's name (IntlZoneFormat), which no calendar has, under the generic calendar.
enum {
%(kinds)s};
typedef uint8_t IntlDateKind;

// The formats of time zones' names, as a ZoneFormat entry numbers them: the GMT format of an offset, the GMT format of
// no offset, the format of an offset's hours and minutes, positive then negative, the formats of a region's time
// in general, in daylight time and in standard time, and the format of a city and a zone's name.
enum {
    IntlZoneFormat_Gmt,
    IntlZoneFormat_GmtZero,
    IntlZoneFormat_Hour,
    IntlZoneFormat_Region,
    IntlZoneFormat_RegionDaylight,
    IntlZoneFormat_RegionStandard,
    IntlZoneFormat_Fallback,
};
typedef uint8_t IntlZoneFormat;

// The day periods, as a DayPeriod entry numbers them.
enum {
%(periods)s};
typedef uint8_t IntlDayPeriod;

// The fields that an Append entry appends.
enum {
%(appends)s};
typedef uint8_t IntlDateAppend;

// The fields that an interval's greatest difference may be, as pattern letters, and their number.
extern const char kIntlDateIntervalFields[%(fields)d];
constexpr uint32_t kIntlDateIntervalFieldCount = %(fieldCount)d;

// An entry's key is its calendar, a PrCalendar, from bit 26, its kind from bit 22, and its index.

// The skeletons of the available formats and intervals, sorted by their texts, each a text of kIntlDateTable's strings.
constexpr uint32_t kIntlDateSkeletonCount = %(skeletons)d;
extern const uint32_t kIntlDateSkeletons[kIntlDateSkeletonCount];

// The fields of a date and time, in the order that ECMA-402's format matcher weighs them.
enum {
%(field_members)s    IntlDateField_Count,
};
typedef uint8_t IntlDateField;

// The fields of a skeleton or a pattern: each field's letter and count, or a count of zero where it has none, and
// whether it has a field that the formats do not write.
struct IntlDateFields {
    char letter[IntlDateField_Count];
    uint8_t count[IntlDateField_Count];
    bool other;
};

// Each skeleton's fields; their signature, what an interval skeleton matches a format's fields by (the fields that it
// has, whether its month is text, whether its hour is of a 12-hour clock, whether its day period is a flexible one,
// and whether it has a field of another kind, by bit from the lowest); and the skeletons' indices in the order of
// their signatures, and in their own where those are the same.
extern const IntlDateFields kIntlDateSkeletonFields[kIntlDateSkeletonCount];
extern const uint16_t kIntlDateSkeletonSignatures[kIntlDateSkeletonCount];
extern const uint8_t kIntlDateSkeletonsBySignature[kIntlDateSkeletonCount];

// A rule set of the day periods: the period of each hour, and whether the set names noon, the moment 12:00.
struct IntlDayPeriodRules {
    uint8_t hours[24];
    bool noon;
};

// The rule sets, and the rule set of each data locale, by its index, and root's last.
extern const IntlDayPeriodRules kIntlDayPeriodRules[%(rule_sets)d];
extern const uint8_t kIntlDayPeriodRuleOf[%(runs_minus)d];

} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


# The fields of a date and time, in the order that ECMA-402's format matcher weighs them, as intl_date_format.cpp
# reads them (IntlDateField), and the pattern letters of each.
SKELETON_FIELDS = ("Weekday", "Era", "Year", "Month", "Day", "DayPeriod", "Hour", "Minute", "Second", "Fraction", "Zone")
SKELETON_LETTERS = {"Weekday": "Ece", "Era": "G", "Year": "yYuUr", "Month": "ML", "Day": "d", "DayPeriod": "abB",
                    "Hour": "hHKkjJC", "Minute": "m", "Second": "s", "Fraction": "S", "Zone": "zZOvVXx"}
FIELD_OF_LETTER = {letter: i for i, f in enumerate(SKELETON_FIELDS) for letter in SKELETON_LETTERS[f]}


def skeleton_fields(text):
    """Returns the fields of a skeleton, as intl_date_format.cpp's skeletonOf reads them: each field's letter and count,
    None and 0 where it has none, and whether it has a letter of no field. A day period of AM or PM after another of
    the same field keeps the first."""
    letters = [None] * len(SKELETON_FIELDS)
    counts = [0] * len(SKELETON_FIELDS)
    other = False
    for run in re.finditer(r"([A-Za-z])\1*", text):
        letter, count = run.group(1), len(run.group(0))
        field = FIELD_OF_LETTER.get(letter)
        if field is None:
            other = True
        elif not (SKELETON_FIELDS[field] == "DayPeriod" and letter in "ab" and counts[field] != 0):
            letters[field] = letter
            counts[field] = min(count, 255)
    if "'" in text or re.search(r"[^A-Za-z]", text):
        raise SystemExit("dates: a skeleton of text that is no field: %r" % text)
    return letters, counts, other


def skeleton_signature(fields):
    """Returns what an interval skeleton matches a format's fields by, as intl_date_format.cpp's fieldSignature."""
    letters, counts, other = fields
    index = {f: i for i, f in enumerate(SKELETON_FIELDS)}
    out = 0
    for i, count in enumerate(counts):
        out |= (count != 0) << i
    n = len(SKELETON_FIELDS)
    out |= (counts[index["Month"]] >= 3) << n
    out |= (counts[index["Hour"]] != 0 and letters[index["Hour"]] in "hK") << (n + 1)
    out |= (counts[index["DayPeriod"]] != 0 and letters[index["DayPeriod"]] == "B") << (n + 2)
    out |= bool(other) << (n + 3)
    return out


def date_files(data):
    calendar_types = [t for t, _ in gen_locale.bcp47_types("ca")]
    calendars = {bcp: (calendar_types.index(bcp) + 1 if bcp != "generic" else 0) for bcp in DATE_CALENDARS}
    fallbacks = {calendars[bcp]: [calendars[f] for f in DATE_FALLBACKS.get(bcp, DATE_DEFAULT_FALLBACKS)]
                 for bcp in DATE_CALENDARS}
    # A calendar's entries are decided after those of the calendars that it falls back to.
    order = {calendars[bcp]: len(DATE_FALLBACKS.get(bcp, DATE_DEFAULT_FALLBACKS)) for bcp in DATE_CALENDARS}
    names = [name for _, name in data] + ["root"]
    index = {name: i for i, name in enumerate(names)}

    def resolved(name):
        return resolved_of(cldr.holder(name, "dates"))

    @functools.lru_cache(maxsize=None)
    def resolved_of(name):
        out = {}
        for bcp, cldr_type in DATE_CALENDARS.items():
            for (kind, key), text in calendar_data(name, cldr_type).items():
                if bcp == "generic" and kind in DATE_NAME_KINDS:
                    continue
                out[(calendars[bcp], kind, key)] = text
        # The formats of time zones' names, which no calendar has, under the generic calendar.
        for path, text in cldr.children(name, ("dates", "timeZoneNames")).items():
            if len(path) == 3 and path[2] in ZONE_FORMATS:
                out[(calendars["generic"], "ZoneFormat", ZONE_FORMATS.index(path[2]))] = text
        return out

    # The entries that each locale holds, deciding a parent's before its children's, and those that it inherits: its
    # nearest ancestor's of each key.
    own = {}
    inherited = {}

    def chain(name):
        out = [name]
        while out[-1] != "root":
            parent = cldr.parent(out[-1])
            out.append(parent if parent in index else "root")
        return out

    for name in sorted(names, key=lambda n: len(chain(n))):
        ancestors = chain(name)[1:]
        above = inherited[ancestors[0]] if ancestors else {}
        mine = {}
        own[name] = mine
        values = resolved(name)
        for key in sorted(values, key=lambda k: order[k[0]]):
            calendar, kind, sub = key
            predicted = above.get(key)
            for fallback in fallbacks[calendar]:
                if predicted is not None:
                    break
                if fallback == calendars["generic"] and kind in DATE_NAME_KINDS:
                    continue
                fallback_key = (fallback, kind, sub)
                predicted = mine.get(fallback_key, above.get(fallback_key))
            if predicted != values[key]:
                mine[key] = values[key]
        inherited[name] = {**above, **mine}

    skeletons = sorted({sub if kind == "Available" else sub[0] for n in names for (_, kind, sub) in own[n]
                        if kind in ("Available", "Interval")})
    skeleton_index = {s: i for i, s in enumerate(skeletons)}
    assert len(skeletons) * 16 < 1 << 22
    keyed = {}
    for name in names:
        rows = []
        for (calendar, kind, sub), text in own[name].items():
            if kind == "Available":
                sub = skeleton_index[sub]
            elif kind == "Interval":
                sub = skeleton_index[sub[0]] * 16 + INTERVAL_FIELDS.index(sub[1])
            rows.append((calendar << 26 | DATE_KINDS.index(kind) << 22 | sub, text))
        keyed[name] = sorted(rows)
    table = LocaleTable("kIntlDate", keyed, skeletons)
    skeleton_texts = ["0x%08x" % table.common_text(s) for s in skeletons]

    sets, by_locale = day_period_rules()
    rule_of = []
    for name in names:
        language = name.split("_")[0]
        rule_of.append(str(next((by_locale[c] for c in truncations(name) if c in by_locale),
                                by_locale.get(language, by_locale["root"]))))
    rule_rows = ["    {{%s}, %s},\n" % (", ".join(str(h) for h in hours), "true" if n else "false")
                 for hours, n in sets]

    def members(prefix, items):
        return "".join("    %s_%s,\n" % (prefix, re.sub(r"[^A-Za-z0-9]", "", item.title() if "-" in item else
                                                         item[0].upper() + item[1:])) for item in items)

    header = [generated(), DATE_HEADER % {
        "kinds": members("IntlDateKind", DATE_KINDS), "periods": members("IntlDayPeriod", PERIODS),
        "appends": members("IntlDateAppend", APPEND_REQUESTS), "fields": len(INTERVAL_FIELDS) + 1,
        "fieldCount": len(INTERVAL_FIELDS),
        "field_members": "".join("    IntlDateField_%s,\n" % f for f in SKELETON_FIELDS),
        "table": table.header(), "skeletons": len(skeletons), "rule_sets": len(sets), "runs_minus": len(names)}]
    source = [generated(), '\n#include "intl/src/intl_date_data.h"\n\n'
              'namespace pr_impl {\n']
    source += table.source()
    source.append('\nconst char kIntlDateIntervalFields[] = "%s";\n' % INTERVAL_FIELDS)
    parsed = [skeleton_fields(s) for s in skeletons]
    signatures = [skeleton_signature(f) for f in parsed]
    by_signature = sorted(range(len(skeletons)), key=lambda i: (signatures[i], i))
    assert len(skeletons) < 256 and max(signatures) < 1 << 16

    def fields_row(fields):
        letters, counts, other = fields
        return "{{%s}, {%s}, %s}" % (", ".join("'%s'" % l if l else "0" for l in letters),
                                     ", ".join(str(c) for c in counts), "true" if other else "false")
    source.append(gen_common.table("extern const IntlDateFields kIntlDateSkeletonFields[kIntlDateSkeletonCount]",
                                   [fields_row(f) for f in parsed], 1))
    source.append(gen_common.table("extern const uint16_t kIntlDateSkeletonSignatures[kIntlDateSkeletonCount]",
                                   ["0x%x" % s for s in signatures], 12))
    source.append(gen_common.table("extern const uint8_t kIntlDateSkeletonsBySignature[kIntlDateSkeletonCount]",
                                   [str(i) for i in by_signature], 16))
    source.append(gen_common.table("extern const uint32_t kIntlDateSkeletons[kIntlDateSkeletonCount]",
                                   skeleton_texts, 8))
    source.append("\nconst IntlDayPeriodRules kIntlDayPeriodRules[] = {\n")
    source += rule_rows
    source.append("};\n")
    source.append(gen_common.table("extern const uint8_t kIntlDayPeriodRuleOf[%d]" % len(names), rule_of, 24))
    source.append("\n} // namespace pr_impl\n")
    print("dates: %s, %d skeletons, %d day period rule sets" % (table.summary(), len(skeletons), len(sets)))
    return header, source


# ----------------------------------------------------------------------------------------------------------------------
# Time zones' names: each locale's names of the zones and metazones, and their exemplar cities (UTS #35, "Time Zone
# Names")

# The forms of a zone's or a metazone's name, in the order of their numbers in a key.
ZONE_NAME_FORMS = [("long", "generic"), ("long", "standard"), ("long", "daylight"), ("short", "generic"),
                   ("short", "standard"), ("short", "daylight")]
ZONE_NAME_KINDS = ["Metazone", "Zone", "City"]
# CLDR's value that a name has none, which stops its inheritance.
NO_VALUE = "∅∅∅"


def minutes_of(text):
    """Returns the minutes since 1970 of metaZones.xml's UTC time of a change, as 1991-10-27 07:00: the first whole
    minute that it holds for, if the change has seconds."""
    day, clock = text.split(" ")
    year, month, date = (int(part) for part in day.split("-"))
    hour, minute, *seconds = (int(part) for part in clock.split(":"))
    return days_from_civil(year, month, date) * 1440 + hour * 60 + minute + (sum(seconds) != 0)


def cldr_zone_ids():
    """Returns the zone of each CLDR id that names a zone's data, by its PrTimeZone value: the first alias of the zone's
    BCP 47 type, as Asia/Calcutta for Asia/Kolkata. UTC's data is Etc/UTC's, and not that of Etc/GMT, which names the
    same zone."""
    zones, links = gen_time_zone.read_database()
    primaries, names = gen_time_zone.zone_names(zones, links)
    zone_index = {name: i for i, name in enumerate(primaries)}
    text = open(os.path.join(cldr.CLDR, "common", "bcp47", "timezone.xml"), encoding="utf-8").read()
    out = {}
    for attributes in re.findall(r"<type ([^>]*?)/?>", text):
        fields = dict(re.findall(r'(\w+)="([^"]*)"', attributes))
        if fields.get("deprecated") == "true" or "alias" not in fields or fields["name"] in ("gmt", "unk"):
            continue
        cldr_id = fields["alias"].split()[0]
        if cldr_id in names:
            out[cldr_id] = zone_index[names[cldr_id]]
    return out


def metazone_data():
    """Returns the metazones, sorted; each zone's metazones through time, by its PrTimeZone value, as a list of (the
    minute that it starts, or None for always, a metazone's index or None); each metazone's golden zone by region, as
    {(metazone index, region): zone}; and the zones that are primary in their region, as a set."""
    zones, links = gen_time_zone.read_database()
    primaries, names = gen_time_zone.zone_names(zones, links)
    zone_index = {name: i for i, name in enumerate(primaries)}
    ids = cldr_zone_ids()
    root = ElementTree.parse(os.path.join(cldr.SUPPLEMENTAL, "metaZones.xml")).getroot()
    metazones = sorted({use.get("mzone") for use in root.iter("usesMetazone")})
    metazone_index = {m: i for i, m in enumerate(metazones)}
    uses = [[] for _ in primaries]
    for zone in root.iter("timezone"):
        if zone.get("type") not in ids:
            continue
        runs = []
        for use in zone.iter("usesMetazone"):
            start = minutes_of(use.get("from")) if use.get("from") else None
            # A time between one use's end and the next's start has no metazone.
            if runs and runs[-1][2] is not None and start is not None and runs[-1][2] < start:
                runs.append((runs[-1][2], None, None))
            end = minutes_of(use.get("to")) if use.get("to") else None
            runs.append((start, metazone_index[use.get("mzone")], end))
        if runs and runs[-1][2] is not None:
            runs.append((runs[-1][2], None, None))
        uses[ids[zone.get("type")]] = [(start, metazone) for start, metazone, _ in runs]
    reg = gen_locale.registry()
    golden = {}
    for entry in root.iter("mapZone"):
        if entry.get("other") in metazone_index and entry.get("type") in names and \
                entry.get("territory") in reg.region_index:
            golden[(metazone_index[entry.get("other")], entry.get("territory"))] = zone_index[names[entry.get("type")]]
    regions = time_zone_regions()
    counts = collections.Counter(r for r in regions if r is not None)
    primary = {i for i, r in enumerate(regions) if r is not None and counts[r] == 1}
    for entry in root.iter("primaryZone"):
        primary.add(zone_index[names[entry.text]])
    return metazones, uses, golden, primary


ZONE_HEADER = """
// The names of time zones in each data locale (UTS #35, "Time Zone Names"): the metazones that each zone is in through
// time, which zones share their names, the golden zone of each metazone in a region, the zones that are their region's
// primary zone, and each locale's names of the metazones and the zones, and the zones' exemplar cities. A locale's
// entries hold what it changes of its parent's (kIntlDataParents).

#pragma once

#include "pr/base.h"

#include "intl/src/intl_entry.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The number of metazones, which CLDR's ids number in their sorted order.
constexpr uint32_t kIntlMetazoneCount = %(metazones)d;

// The metazone that a zone is in from a minute since 1970 on, until the next use of the zone's run: a metazone's index,
// or kIntlNoMetazone. A zone's run is from its PrTimeZone's offset in kIntlMetazoneUseRuns to the next's, the first
// from the earliest time.
constexpr uint16_t kIntlNoMetazone = 0xffff;
struct IntlMetazoneUse {
    int32_t start;
    uint16_t metazone;
};
extern const IntlMetazoneUse kIntlMetazoneUses[%(uses)d];
extern const uint16_t kIntlMetazoneUseRuns[%(zones_plus)d];

// The golden zone of a metazone in a region, whose name it is there, by the metazone from bit 16 and the PrRegion,
// sorted. A metazone's golden zone in the world is under 001.
struct IntlMetazoneGolden {
    uint32_t key;
    uint16_t zone;
};
constexpr uint32_t kIntlMetazoneGoldenCount = %(golden)d;
extern const IntlMetazoneGolden kIntlMetazoneGolden[kIntlMetazoneGoldenCount];

// Whether a zone is its region's primary zone, which the region's name names: the bit of each PrTimeZone.
extern const uint8_t kIntlZonePrimary[%(primary)d];

// What a name entry holds: a metazone's name or a zone's own, by the metazone or zone, and the form of the name (long
// generic, standard, daylight, then short), or a zone's exemplar city.
enum {
%(kinds)s};
typedef uint8_t IntlZoneNameKind;

// The table of the names (intl_entry.h). An entry's key is its kind from bit 24, its metazone or zone from bit 4, and
// its form, and its text is empty for a locale that has no such name.
%(table)s
} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def zone_files(data):
    zones, links = gen_time_zone.read_database()
    primaries, _ = gen_time_zone.zone_names(zones, links)
    ids = cldr_zone_ids()
    metazones, uses, golden, primary = metazone_data()
    metazone_index = {m: i for i, m in enumerate(metazones)}
    locale_names = [name for _, name in data] + ["root"]

    def resolved(name):
        out = {}
        for path, text in cldr.children(name, ("dates", "timeZoneNames")).items():
            if len(path) < 4 or any("alt" in step_attributes(step) for step in path[2:]):
                continue
            target = step_attributes(path[2]).get("type")
            kind = path[2].split("[")[0]
            if kind == "zone" and target in ids:
                index = ids[target]
                if path[3] == "exemplarCity" and len(path) == 4:
                    out[(ZONE_NAME_KINDS.index("City"), index, 0)] = text
                elif len(path) == 5 and (path[3], path[4]) in ZONE_NAME_FORMS:
                    out[(ZONE_NAME_KINDS.index("Zone"), index, ZONE_NAME_FORMS.index((path[3], path[4])))] = text
            elif kind == "metazone" and target in metazone_index and len(path) == 5 and \
                    (path[3], path[4]) in ZONE_NAME_FORMS:
                out[(ZONE_NAME_KINDS.index("Metazone"), metazone_index[target],
                     ZONE_NAME_FORMS.index((path[3], path[4])))] = text
        return out

    index = {name: i for i, name in enumerate(locale_names)}

    def chain(name):
        out = [name]
        while out[-1] != "root":
            parent = cldr.parent(out[-1])
            out.append(parent if parent in index else "root")
        return out

    own = {}
    for name in sorted(locale_names, key=lambda n: len(chain(n))):
        values = resolved(name)
        mine = {}
        for key, text in values.items():
            predicted = next((own[a][key] for a in chain(name)[1:] if key in own[a]), None)
            if predicted != text:
                mine[key] = text
        own[name] = mine

    table = LocaleTable("kIntlZone", {
        name: [(kind << 24 | target << 4 | form, "" if text == NO_VALUE else text)
               for (kind, target, form), text in sorted(own[name].items())] for name in locale_names})
    use_rows = []
    use_runs = []
    for run in uses:
        use_runs.append(str(len(use_rows)))
        for start, metazone in run:
            use_rows.append("    {%s, %s},\n" % ("INT32_MIN" if start is None else str(start),
                                                 "kIntlNoMetazone" if metazone is None else str(metazone)))
    use_runs.append(str(len(use_rows)))
    reg = gen_locale.registry()
    golden_rows = ["    {0x%08x, %d},\n" % (metazone << 16 | reg.region_index[region], zone)
                   for (metazone, region), zone in sorted(golden.items(),
                                                          key=lambda item: item[0][0] << 16 |
                                                          reg.region_index[item[0][1]])]
    bits = [0] * ((len(primaries) + 7) // 8)
    for zone in primary:
        bits[zone // 8] |= 1 << zone % 8
    header = [generated(), ZONE_HEADER % {
        "metazones": len(metazones), "uses": len(use_rows), "zones_plus": len(use_runs), "golden": len(golden_rows),
        "primary": len(bits), "table": table.header(),
        "kinds": "".join("    IntlZoneNameKind_%s,\n" % k for k in ZONE_NAME_KINDS)}]
    source = [generated(), '\n#include "intl/src/intl_zone_data.h"\n\n'
              'namespace pr_impl {\n']
    source.append("\nconst IntlMetazoneUse kIntlMetazoneUses[] = {\n")
    source += use_rows
    source.append("};\n")
    source.append(gen_common.table("extern const uint16_t kIntlMetazoneUseRuns[%d]" % len(use_runs), use_runs, 12))
    source.append("\nconst IntlMetazoneGolden kIntlMetazoneGolden[] = {\n")
    source += golden_rows
    source.append("};\n")
    source.append(gen_common.table("extern const uint8_t kIntlZonePrimary[%d]" % len(bits), [str(b) for b in bits],
                                   16))
    source += table.source()
    source.append("\n} // namespace pr_impl\n")
    print("zone names: %s, %d metazones, %d uses" % (table.summary(), len(metazones), len(use_rows)))
    return header, source


# ----------------------------------------------------------------------------------------------------------------------
# Display names: each locale's names of languages, scripts, regions, variants, calendars and the fields of dates
# (UTS #35, "Locale Display Names")

DISPLAY_KINDS = ["Region", "RegionShort", "Script", "Variant", "Calendar", "Field", "Pattern"]
# The fields of dates, as CLDR's fields name them, in the order of PrIntlDateTimeField.
DISPLAY_FIELDS = ["era", "year", "quarter", "month", "week", "weekday", "day", "dayperiod", "hour", "minute", "second",
                  "zone"]
# The patterns of a locale's display name, in the order of their numbers in a key.
DISPLAY_PATTERNS = ["localePattern", "localeSeparator"]

DISPLAY_HEADER = """
// The display names of each data locale (UTS #35, "Locale Display Names"): its names of languages, scripts, regions
// and their variants, calendars and the fields of dates, and the patterns that join a language's name to the names of
// the subtags that qualify it. A locale's entries hold what it changes of its parent's (kIntlDataParents).

#pragma once

#include "pr/base.h"

#include "intl/src/intl_entry.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What a name names: a region, by its PrRegion, and its short name; a script, by its PrScript; a variant, by its index
// in kIntlDisplayVariants; a calendar, by its PrCalendar; a field of dates, by its PrIntlDateTimeField * 3 and its
// style (PrIntlDisplayStyle); and a pattern, by IntlDisplayPattern.
enum {
%(kinds)s};
typedef uint8_t IntlDisplayKind;

// The patterns of a language's display name: of the name and its qualifiers, "{0} ({1})", and of the qualifiers, "{0},
// {1}".
enum {
    IntlDisplayPattern_Locale,
    IntlDisplayPattern_Separator,
};
typedef uint8_t IntlDisplayPattern;

// The table of the names (intl_entry.h). An entry's key is its kind from bit 16, and what it names.
%(table)s
// The variants that the names name, lowercase and sorted, each a text of kIntlDisplayTable's strings.
constexpr uint32_t kIntlDisplayVariantCount = %(variants)d;
extern const uint32_t kIntlDisplayVariants[kIntlDisplayVariantCount];

// The table of the names of languages (intl_entry.h). An entry's key is the PrLocale of its language, and of the script
// and the region that it is the language of, as "en-GB" is British English, with bit 31 for the short name.
%(languages)s
} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def display_files(data):
    reg = gen_locale.registry()
    names = [name for _, name in data] + ["root"]
    index = {name: i for i, name in enumerate(names)}
    calendar_types = [t for t, _ in gen_locale.bcp47_types("ca")]
    long_names = {"gregorian": "gregory", "ethiopic-amete-alem": "ethioaa"}

    def locale_key(text):
        """Returns the PrLocale of a CLDR language name's type, as en_GB, or None for one that the engine does not
        name."""
        parts = text.split("_")
        language = reg.language(parts[0])
        if language is None:
            return None
        script = 0
        region = 0
        for part in parts[1:]:
            if len(part) == 4 and part.isalpha():
                if part.title() not in reg.script_index:
                    return None
                script = reg.script_index[part.title()]
            elif reg.region(part) is not None:
                region = reg.region_index[reg.region(part)]
            else:
                return None
        return reg.language_index[language] | region << 14 | script << 23

    variants = set()

    def resolved(name):
        out = {}
        languages = {}
        for path, text in cldr.children(name, ("localeDisplayNames",)).items():
            if len(path) < 3:
                continue
            group = path[1]
            attributes = step_attributes(path[2])
            alt = attributes.get("alt")
            # A name of a scope, as the core names of calendars, stands beside the name.
            if "scope" in attributes:
                continue
            kind = attributes.get("type")
            if group == "territories" and alt in (None, "short"):
                region = reg.region(kind or "")
                if region is not None:
                    which = "Region" if alt is None else "RegionShort"
                    out[DISPLAY_KINDS.index(which) << 16 | reg.region_index[region]] = text
            elif group == "scripts" and alt is None and kind in reg.script_index:
                out[DISPLAY_KINDS.index("Script") << 16 | reg.script_index[kind]] = text
            elif group == "variants" and alt is None and kind:
                variants.add(kind.lower())
                out[("Variant", kind.lower())] = text
            elif group == "types" and alt is None and attributes.get("key") == "calendar":
                bcp = long_names.get(kind, kind)
                if bcp in calendar_types:
                    out[DISPLAY_KINDS.index("Calendar") << 16 | calendar_types.index(bcp) + 1] = text
            elif group == "languages" and alt in (None, "short") and kind:
                key = locale_key(kind)
                if key is not None:
                    languages[key | (1 << 31 if alt == "short" else 0)] = text
            elif group == "localeDisplayPattern" and path[2] in DISPLAY_PATTERNS:
                out[DISPLAY_KINDS.index("Pattern") << 16 | DISPLAY_PATTERNS.index(path[2])] = text
        for path, text in cldr.children(name, ("dates", "fields")).items():
            if len(path) != 4 or path[3] != "displayName" or "alt" in step_attributes(path[2]):
                continue
            field, _, style = step_attributes(path[2]).get("type", "").partition("-")
            style = "-" + style if style else ""
            if field in DISPLAY_FIELDS and style in RELATIVE_STYLES:
                key = DISPLAY_FIELDS.index(field) * 3 + RELATIVE_STYLES.index(style)
                out[DISPLAY_KINDS.index("Field") << 16 | key] = text
        return out, languages

    def chain(name):
        out = [name]
        while out[-1] != "root":
            parent = cldr.parent(out[-1])
            out.append(parent if parent in index else "root")
        return out

    values = {name: resolved(name) for name in names}
    variant_list = sorted(variants)
    variant_index = {v: i for i, v in enumerate(variant_list)}
    own = {}
    own_languages = {}
    for name in sorted(names, key=lambda n: len(chain(n))):
        mine, languages = values[name]
        mine = {(DISPLAY_KINDS.index("Variant") << 16 | variant_index[k[1]] if isinstance(k, tuple) else k): t
                for k, t in mine.items()}
        own[name] = {key: text for key, text in mine.items()
                     if next((own[a][key] for a in chain(name)[1:] if key in own[a]), None) != text}
        own_languages[name] = {key: text for key, text in languages.items()
                               if next((own_languages[a][key] for a in chain(name)[1:]
                                        if key in own_languages[a]), None) != text}
    table = LocaleTable("kIntlDisplay", {name: sorted(own[name].items()) for name in names}, variant_list)
    language_table = LocaleTable("kIntlLanguage", {name: sorted(own_languages[name].items()) for name in names})
    variant_texts = ["0x%08x" % table.common_text(v) for v in variant_list]
    header = [generated(), DISPLAY_HEADER % {
        "table": table.header(), "languages": language_table.header(), "variants": len(variant_list),
        "kinds": "".join("    IntlDisplayKind_%s,\n" % k for k in DISPLAY_KINDS)}]
    source = [generated(), '\n#include "intl/src/intl_display_data.h"\n\n'
              'namespace pr_impl {\n']
    source += table.source()
    source.append(gen_common.table("extern const uint32_t kIntlDisplayVariants[kIntlDisplayVariantCount]",
                                   variant_texts, 8))
    source += language_table.source()
    source.append("\n} // namespace pr_impl\n")
    print("display names: %s; languages: %s; %d variants" % (table.summary(), language_table.summary(),
                                                            len(variant_list)))
    return header, source

# ----------------------------------------------------------------------------------------------------------------------
# Relative times: each locale's phrases and patterns of times before and after now (UTS #35, "Calendar Fields")

# The units of relative times, as CLDR's fields name them, in the order of PrIntlTimeUnit from Year.
RELATIVE_UNITS = ["year", "quarter", "month", "week", "day", "hour", "minute", "second"]
# The styles of the fields, as CLDR's types suffix them, in the order of PrIntlRelativeStyle.
RELATIVE_STYLES = ["", "-short", "-narrow"]
# The phrases of offsets from now, -2 through 2, then the future patterns and the past patterns by plural category.
RELATIVE_OFFSETS = [-2, -1, 0, 1, 2]

RELATIVE_HEADER = """
// Each data locale's relative times (UTS #35, "Calendar Fields"): the phrases of the times nearest now, as "yesterday",
// and the patterns of the times before and after it by plural category, "{0}" for the number, as "in {0} days". A
// locale's entries hold what it changes of its parent's (kIntlDataParents).

#pragma once

#include "pr/base.h"

#include "intl/src/intl_entry.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What an entry holds: the phrase of an offset from now, from -2 through 2, then the pattern of a future time by plural
// category (PrIntlPluralCategory), then the pattern of a past time.
constexpr uint32_t kIntlRelativePhrase = 0;
constexpr uint32_t kIntlRelativeFuture = 5;
constexpr uint32_t kIntlRelativePast = 11;

// The table of the texts (intl_entry.h). An entry's key is its unit (PrIntlTimeUnit) from bit 12, its style
// (PrIntlRelativeStyle) from bit 8, and what it holds.
%(table)s
} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def relative_files(data):
    names = [name for _, name in data] + ["root"]
    index = {name: i for i, name in enumerate(names)}

    def resolved(name):
        out = {}
        for path, text in cldr.children(name, ("dates", "fields")).items():
            steps = path[2:]
            if any("alt" in step_attributes(step) for step in steps):
                continue
            field = step_attributes(steps[0]).get("type", "")
            unit, _, style = field.partition("-")
            style = "-" + style if style else ""
            if unit not in RELATIVE_UNITS or style not in RELATIVE_STYLES:
                continue
            key = (RELATIVE_UNITS.index(unit) + 1) << 12 | RELATIVE_STYLES.index(style) << 8
            if len(steps) == 2 and steps[1].startswith("relative["):
                offset = int(step_attributes(steps[1])["type"])
                if offset in RELATIVE_OFFSETS:
                    out[key | RELATIVE_OFFSETS.index(offset)] = text
            elif len(steps) == 3 and steps[1].startswith("relativeTime["):
                base = 5 if step_attributes(steps[1])["type"] == "future" else 11
                count = step_attributes(steps[2]).get("count")
                if count in CATEGORIES:
                    out[key | base + CATEGORIES.index(count)] = text
        return out

    def chain(name):
        out = [name]
        while out[-1] != "root":
            parent = cldr.parent(out[-1])
            out.append(parent if parent in index else "root")
        return out

    own = {}
    for name in sorted(names, key=lambda n: len(chain(n))):
        own[name] = {key: text for key, text in resolved(name).items()
                     if next((own[a][key] for a in chain(name)[1:] if key in own[a]), None) != text}
    table = LocaleTable("kIntlRelative", {name: sorted(own[name].items()) for name in names})
    header = [generated(), RELATIVE_HEADER % {"table": table.header()}]
    source = [generated(), '\n#include "intl/src/intl_relative_data.h"\n\n'
              'namespace pr_impl {\n']
    source += table.source()
    source.append("\n} // namespace pr_impl\n")
    print("relative times: %s" % table.summary())
    return header, source


# ----------------------------------------------------------------------------------------------------------------------
# Lists: each locale's patterns of lists (UTS #35, "List Patterns")

# The types of lists, as CLDR's list patterns name them, in the order of PrIntlListType.
LIST_TYPES = ["standard", "or", "unit"]
# The styles, as CLDR's types suffix them, in the order of PrIntlListStyle.
LIST_STYLES = ["", "-short", "-narrow"]
# The parts of a list's patterns, in the order of their numbers in a key.
LIST_PARTS = ["start", "middle", "end", "2"]

LIST_HEADER = """
// Each data locale's list patterns (UTS #35, "List Patterns"): for each type of list and style, the patterns that join
// a list's first two items, the items in the middle, its last two items, and a list of two items, "{0}" and "{1}" the
// items that they join. A locale's entries hold what it changes of its parent's (kIntlDataParents).

#pragma once

#include "pr/base.h"

#include "intl/src/intl_entry.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The patterns of a type and a style: of the first two items, of the middle, of the last two, and of a list of two.
enum {
    IntlListPart_Start,
    IntlListPart_Middle,
    IntlListPart_End,
    IntlListPart_Two,
};
typedef uint8_t IntlListPart;

// The table of the patterns (intl_entry.h). An entry's key is its type (PrIntlListType) from bit 8, its style
// (PrIntlListStyle) from bit 4, and its part.
%(table)s
} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def list_files(data):
    names = [name for _, name in data] + ["root"]
    index = {name: i for i, name in enumerate(names)}

    def resolved(name):
        out = {}
        for path, text in cldr.children(name, ("listPatterns",)).items():
            if len(path) != 3 or "alt" in step_attributes(path[1]) or "alt" in step_attributes(path[2]):
                continue
            kind = step_attributes(path[1]).get("type", "standard")
            list_type, _, style = kind.partition("-")
            style = "-" + style if style else ""
            part = step_attributes(path[2]).get("type")
            if list_type in LIST_TYPES and style in LIST_STYLES and part in LIST_PARTS:
                out[LIST_TYPES.index(list_type) << 8 | LIST_STYLES.index(style) << 4 | LIST_PARTS.index(part)] = text
        return out

    def chain(name):
        out = [name]
        while out[-1] != "root":
            parent = cldr.parent(out[-1])
            out.append(parent if parent in index else "root")
        return out

    own = {}
    for name in sorted(names, key=lambda n: len(chain(n))):
        own[name] = {key: text for key, text in resolved(name).items()
                     if next((own[a][key] for a in chain(name)[1:] if key in own[a]), None) != text}
    table = LocaleTable("kIntlList", {name: sorted(own[name].items()) for name in names})
    header = [generated(), LIST_HEADER % {"table": table.header()}]
    source = [generated(), '\n#include "intl/src/intl_list_data.h"\n\n'
              'namespace pr_impl {\n']
    source += table.source()
    source.append("\n} // namespace pr_impl\n")
    print("lists: %s" % table.summary())
    return header, source


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--languages", default="",
                    help="the language subtags whose locales the tables hold, comma separated, or every language's")
    args = ap.parse_args()
    languages = {language for language in args.languages.split(",") if language} or None
    # The run keeps CLDR's resolved data until it ends, which the cycle collector would otherwise scan again and again
    # as the tables are built, to free nothing.
    gc.disable()
    data, available = locales(languages)
    print("%d data locales, %d available locales" % (len(data), len(available)))
    for stem, files in (("intl_locale_data", lambda: locale_files(data, available)),
                        ("intl_plural_data", lambda: plural_files(data)),
                        ("intl_number_data", lambda: number_files(data)),
                        ("intl_currency_data", lambda: currency_files(data)),
                        ("intl_unit_data", lambda: unit_files(data)),
                        ("intl_region_data", region_files),
                        ("intl_calendar_data", calendar_files),
                        ("intl_date_data", lambda: date_files(data)),
                        ("intl_zone_data", lambda: zone_files(data)),
                        ("intl_display_data", lambda: display_files(data)),
                        ("intl_relative_data", lambda: relative_files(data)),
                        ("intl_list_data", lambda: list_files(data)),
                        ("intl_time_zone_data", time_zone_files)):
        header, source = files()
        gen_common.write(os.path.join(OUT, stem + ".h"), header)
        gen_common.write(os.path.join(OUT, stem + ".cpp"), source)
        # Each service reads its own paths, whose resolved values the next has no use for.
        cldr.resolved.cache_clear()
        cldr.children_of.cache_clear()
        unit_data_of.cache_clear()
        number_components_of.cache_clear()
    co = [t for t, _ in gen_locale.bcp47_types("co")]
    collations = gen_collation.files(data, gen_common.banner(__file__, "CLDR", gen_collation.UNIHAN_URL),
                                     lambda t: co.index(t) + 1)
    for stem, (header, source) in zip(("intl_collation_root_data", "intl_collation_data"), collations):
        gen_common.write(os.path.join(OUT, stem + ".h"), header)
        gen_common.write(os.path.join(OUT, stem + ".cpp"), source)


if __name__ == "__main__":
    main()
