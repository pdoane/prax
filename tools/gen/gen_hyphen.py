#!/usr/bin/env python3
"""Generates the hyphenation rules that lib/text builds in (pr/text_hyphen.h), from TeX's patterns as hyph-utf8
publishes them (https://github.com/hyphenation/tex-hyphen), at the commit that tools/fetch/checkouts.py pins
(./dev.sh fetch hyphenation), which the checkout holds as its detached HEAD.

Each language that LANGUAGES lists becomes compiled rules (tools/gen/hyphen_rules.py), which a hyphenator reads in
place: its patterns and exceptions as hyph-utf8's plain text gives them, the fewest letters that its TeX source says the
patterns are made to leave on each side of a break, and whether a capitalized word hyphenates. LANGUAGES also names the
locales whose text hyphenates by each language (prTextHyphenatorFromLocale), and the license that its patterns are used
under; EXCLUDED says why each other set of patterns is not built in, so that a new set of patterns waits for a decision.
The build may keep some languages alone (PR_TEXT_HYPHEN_LANGUAGES).

    lib/text/src/text_hyphen_data.h, .cpp       the built-in rules, and the locales they are found by

THIRD_PARTY_NOTICES.md holds the notices of the built-in patterns, which `--notices` writes, and the generator fails
if the file's section differs from them.

Usage: python3 -m tools.gen.generate hyphen [--languages=en,de,...] (tools/gen/generate.py)
       python3 -m tools.gen.gen_hyphen --notices
"""

import argparse
import os
import re
import sys
import textwrap

from tools.gen import hyphen_rules
from tools.gen.gen_common import ROOT, banner, c_string, namespaced, write

CHECKOUT = os.path.join(ROOT, "third_party", "hyph-utf8")
SOURCE = os.path.join(CHECKOUT, "hyph-utf8", "tex", "generic", "hyph-utf8", "patterns")
LIBHYPHEN_TESTS = os.path.join(ROOT, "third_party", "libhyphen", "tests")
NOTICES = os.path.join(ROOT, "THIRD_PARTY_NOTICES.md")


class Language:
    """A built-in language: the license that its patterns are used under, as THIRD_PARTY_NOTICES.md names it, the
    locales whose text hyphenates by its rules, each a language subtag and optionally a script and a region, and
    whether a word that starts with a capital letter hyphenates, as in a language that capitalizes its nouns."""

    def __init__(self, license, locales=(), capitalized=False):
        self.license = license
        self.locales = locales
        self.capitalized = capitalized


# The licenses under which the built-in patterns are used. A set whose header offers several is used under the first of
# these that it offers. NOTICE is a notice of the header's own, which the notices repeat.
MIT = "MIT"
BSD = "BSD-3-Clause"
UNLICENSE = "Unlicense"
LPPL_13C = "LPPL-1.3c"
NOTICE = "notice"

LANGUAGES = {
    "af": Language(MIT, ("af",)),
    "as": Language(MIT, ("as",)),
    "be": Language(MIT, ("be",)),
    "bg": Language(NOTICE, ("bg",)),
    "bn": Language(MIT, ("bn",)),
    "ca": Language(LPPL_13C, ("ca",)),
    "cop": Language(MIT, ("cop",)),
    "cu": Language(MIT, ("cu",)),
    "cy": Language(MIT, ("cy",)),
    "da": Language(MIT, ("da",)),
    # German's traditional spellings are named only by variants, which a locale does not keep.
    "de-1901": Language(MIT, capitalized=True),
    "de-1996": Language(MIT, ("de",), capitalized=True),
    "de-ch-1901": Language(MIT, capitalized=True),
    "el-monoton": Language(MIT, ("el",)),
    "el-polyton": Language(MIT),
    "en-gb": Language(MIT, ("en-GB",)),
    "en-us": Language(NOTICE, ("en",)),
    "eo": Language(LPPL_13C, ("eo",)),
    "es": Language(MIT, ("es",)),
    "et": Language(MIT, ("et",)),
    "eu": Language(NOTICE, ("eu",)),
    "fi-x-school": Language(MIT),
    "fr": Language(MIT, ("fr",)),
    "fur": Language(MIT, ("fur",)),
    "ga": Language(MIT, ("ga",)),
    "gl": Language(UNLICENSE, ("gl",)),
    "grc": Language(MIT, ("grc",)),
    "gu": Language(MIT, ("gu",)),
    "hi": Language(MIT, ("hi",)),
    "hr": Language(NOTICE, ("hr",)),
    "hsb": Language(LPPL_13C, ("hsb",)),
    "ia": Language(LPPL_13C, ("ia",)),
    "is": Language(LPPL_13C, ("is",)),
    "it": Language(MIT, ("it",)),
    "ka": Language(MIT, ("ka",)),
    "kmr": Language(LPPL_13C, ("kmr",)),
    "kn": Language(MIT, ("kn",)),
    "la": Language(MIT, ("la",)),
    "la-x-classic": Language(MIT),
    "la-x-liturgic": Language(MIT),
    "lt": Language(MIT, ("lt",)),
    "ml": Language(MIT, ("ml",)),
    "mn-cyrl": Language(MIT, ("mn-Cyrl",)),
    "mr": Language(MIT, ("mr",)),
    # Patterns of the syllables of the Ethiopic script, for the languages written in it.
    "mul-ethi": Language(MIT, ("am", "ti", "gez")),
    "nb": Language(NOTICE, ("nb", "no")),
    "nl": Language(MIT, ("nl",)),
    "nn": Language(NOTICE, ("nn",)),
    "oc": Language(MIT, ("oc",)),
    "or": Language(MIT, ("or",)),
    "pa": Language(MIT, ("pa",)),
    "pi": Language(MIT, ("pi",)),
    "pl": Language(MIT, ("pl",)),
    "pms": Language(MIT, ("pms",)),
    "pt": Language(BSD, ("pt",)),
    "rm": Language(MIT, ("rm",)),
    "ru": Language(LPPL_13C, ("ru",)),
    "sa": Language(NOTICE, ("sa",)),
    # Serbo-Croatian, for Serbian and Bosnian in each script. Croatian has patterns of its own.
    "sh-cyrl": Language(LPPL_13C, ("sr-Cyrl", "bs-Cyrl")),
    "sh-latn": Language(LPPL_13C, ("sr-Latn", "bs-Latn")),
    "sl": Language(MIT, ("sl",)),
    "sq": Language(MIT, ("sq",)),
    "sv": Language(LPPL_13C, ("sv",)),
    "ta": Language(MIT, ("ta",)),
    "te": Language(MIT, ("te",)),
    "th": Language(LPPL_13C, ("th",)),
    "tk": Language(MIT, ("tk",)),
    "tr": Language(LPPL_13C, ("tr",)),
    "uk": Language(MIT, ("uk",)),
    "zh-latn-pinyin": Language(MIT, ("zh-Latn",)),
}

# The sets of patterns that are not built in, and why.
COPYLEFT = "its patterns are licensed only under copyleft terms"
EXCLUDED = {
    "ar": "it has no patterns",
    "cs": COPYLEFT + " (GPL)",
    "fa": "it has no patterns",
    "fi": "its license allows the patterns to be distributed, not modified",
    "grc-x-ibycus": "it has no patterns in UTF-8",
    "hu": COPYLEFT + " (MPL, GPL or LGPL)",
    "hy": COPYLEFT + " (LGPL)",
    "id": COPYLEFT + " (GPL)",
    "lv": COPYLEFT + " (LGPL or GPL)",
    "mk": COPYLEFT + " (GPL)",
    "mn-cyrl-x-lmc": "it has no patterns in UTF-8",
    "no": "its patterns are nb's",
    "ro": "it states no license",
    "sk": COPYLEFT + " (GPL)",
    "sr-cyrl": COPYLEFT + " (GPL)",
}

# The licenses' names, as the notices give them.
LICENSE_NAMES = {
    MIT: "the MIT License (below)",
    BSD: "the BSD 3-Clause License (below)",
    UNLICENSE: "the Unlicense, which places them in the public domain",
    LPPL_13C: "the LaTeX Project Public License, version 1.3c (below)",
}


# ----------------------------------------------------------------------------------------------------------------------
# The YAML header of a TeX source


def header_lines(tag):
    """Returns the lines of the YAML header that opens the TeX source of `tag`: its comment lines without their `%`,
    up to the line of `=` that ends it or the first line that is not a comment."""
    lines = []
    with open(os.path.join(SOURCE, "tex", "hyph-%s.tex" % tag), encoding="utf-8") as f:
        for line in f.read().split("\n"):
            if not line.startswith("%") or line.startswith("% ="):
                break
            lines.append(line[2:] if line.startswith("% ") else line[1:])
    return lines


def indent_of(line):
    return len(line) - len(line.lstrip(" "))


def parse_block(lines, at, indent):
    """Parses the YAML of `lines` from `at` that is indented `indent` or more: a mapping or a list. Returns the value
    and the index of the line after it. Comments after a value, and quotes around one, are removed."""
    while at < len(lines) and not lines[at].strip():
        at += 1
    if at == len(lines) or indent_of(lines[at]) < indent:
        return None, at
    indent = indent_of(lines[at])
    if lines[at].strip().startswith("- ") or lines[at].strip() == "-":
        items = []
        while at < len(lines):
            line = lines[at]
            if not line.strip():
                at += 1
                continue
            if indent_of(line) != indent or not (line.strip().startswith("- ") or line.strip() == "-"):
                break
            rest = line.strip()[1:].strip()
            if not rest:
                value, at = parse_block(lines, at + 1, indent + 1)
            elif re.match(r"^[\w ]+:( |$)", rest):
                # A mapping that starts on the item's line, whose later keys line up with its first.
                inner = [" " * (indent + 2) + rest] + lines[at + 1:]
                value, end = parse_block(inner, 0, indent + 2)
                at += end
            else:
                value, at = scalar(rest, lines, at + 1, indent)
            items.append(value)
        return items, at
    if not re.match(r"^\s*[^:]+:( |$)", lines[at]):
        # A plain scalar on the lines after its key.
        return scalar(lines[at].strip(), lines, at + 1, indent - 1)
    mapping = {}
    while at < len(lines):
        line = lines[at]
        if not line.strip():
            at += 1
            continue
        if indent_of(line) != indent:
            break
        match = re.match(r"^\s*([^:]+):(?: (.*))?$", line)
        if match is None:
            break
        key, rest = match.group(1).strip(), (match.group(2) or "").strip()
        if not rest:
            value, at = parse_block(lines, at + 1, indent + 1)
        else:
            value, at = scalar(rest, lines, at + 1, indent)
        mapping[key] = value
    return mapping, at


def scalar(rest, lines, at, indent):
    """Returns the value of a scalar that `rest` starts, which a `>` or `|` folds from the lines from `at` that are
    indented past `indent`, and the index of the line after it."""
    rest = re.sub(r"\s+#.*$", "", rest)
    if rest in (">", "|", "|-", ">-"):
        block = []
        while at < len(lines) and (not lines[at].strip() or indent_of(lines[at]) > indent):
            block.append(lines[at].strip())
            at += 1
        while block and not block[-1]:
            block.pop()
        if rest.startswith(">"):
            # Folded: the lines of a paragraph join with spaces, and blank lines separate paragraphs.
            paragraphs = "\n".join(block).split("\n\n")
            return "\n\n".join(" ".join(p.split()) for p in paragraphs), at
        return "\n".join(block), at
    # A plain scalar continues on the lines indented past its key.
    while at < len(lines) and lines[at].strip() and indent_of(lines[at]) > indent:
        rest += " " + lines[at].strip()
        at += 1
    if len(rest) >= 2 and rest[0] == rest[-1] and rest[0] in "'\"":
        rest = rest[1:-1]
    return rest, at


def header(tag):
    """Returns the fields of the header of `tag` that the generator reads."""
    value, _ = parse_block(header_lines(tag), 0, 0)
    return value


def minimums(tag, fields):
    """Returns the fewest letters before and after a break that the patterns are made for: those for typesetting, or
    else those that generated them."""
    mins = fields.get("hyphenmins") or {}
    chosen = mins.get("typesetting") or mins.get("generation")
    if not chosen:
        raise SystemExit("hyph-%s.tex: its header states no hyphenmins" % tag)
    return int(chosen["left"]), int(chosen["right"])


def licences(fields):
    """Returns the licenses that a header offers, each a mapping with a name, a text or both."""
    offered = fields.get("licence")
    if isinstance(offered, dict):
        return [offered]
    return [item for item in offered or [] if isinstance(item, dict)]


# The licenses' names as headers spell them.
SPELLINGS = {"MIT": MIT, "MIT/X11": MIT, "BSD 3-clause licence": BSD, "Unlicence": UNLICENSE, "LPPL": LPPL_13C}


def check_license(tag, fields):
    """Fails unless the header of `tag` offers the license that LANGUAGES names: by its name, or for NOTICE, a text of
    its own. An LPPL of any version is used as 1.3c, which a set that names an earlier version allows by naming its
    later ones too, or by naming 1.3, of which 1.3c is the current text."""
    license = LANGUAGES[tag].license
    offered = licences(fields)
    if license == NOTICE:
        ok = any(item.get("text") and not item.get("name") for item in offered)
    else:
        ok = any(SPELLINGS.get(item.get("name")) == license for item in offered)
        if license == LPPL_13C:
            ok = ok and all(item.get("or_later") == "true" or str(item.get("version", "1.3")).startswith("1.3")
                            for item in offered if item.get("name") == "LPPL")
    if not ok:
        raise SystemExit("hyph-%s.tex does not offer %s" % (tag, license))


def notice_text(tag, fields):
    """Returns the text of the notice that a header states, for a language used under its own notice."""
    texts = [item["text"] for item in licences(fields) if item.get("text") and not item.get("name")]
    if not texts:
        raise SystemExit("hyph-%s.tex: its header states no notice of its own" % tag)
    return texts[0]


# ----------------------------------------------------------------------------------------------------------------------
# The built-in languages


def read(tag, kind):
    path = os.path.join(SOURCE, "txt", "hyph-%s.%s.txt" % (tag, kind))
    if not os.path.exists(path):
        return ""
    with open(path, encoding="utf-8") as f:
        return f.read()


def check_lists():
    """Fails unless every set of patterns is built in or excluded, and nothing else is named."""
    tags = sorted(name[len("hyph-"):-len(".tex")] for name in os.listdir(os.path.join(SOURCE, "tex"))
                  if name.startswith("hyph-") and name.endswith(".tex"))
    unknown = [tag for tag in tags if tag not in LANGUAGES and tag not in EXCLUDED]
    if unknown:
        raise SystemExit("hyph-utf8 has patterns that LANGUAGES and EXCLUDED do not name: " + ", ".join(unknown))
    missing = [tag for tag in list(LANGUAGES) + list(EXCLUDED) if tag not in tags]
    if missing:
        raise SystemExit("LANGUAGES or EXCLUDED name patterns that hyph-utf8 lacks: " + ", ".join(missing))
    both = [tag for tag in LANGUAGES if tag in EXCLUDED]
    if both:
        raise SystemExit("both built in and excluded: " + ", ".join(both))


def kept(languages):
    """Returns the built-in tags that the build keeps: every one, or those whose own language or a locale's is one of
    `languages`."""
    if not languages:
        return list(LANGUAGES)
    wanted = set(languages)
    return [tag for tag, language in LANGUAGES.items()
            if tag.split("-")[0] in wanted or any(locale.split("-")[0] in wanted for locale in language.locales)]


def identifier(tag):
    return "".join(part.capitalize() for part in tag.split("-"))


def locale_parts(locale):
    """Returns the language, script and region of a locale's subtags, each empty where it has none."""
    parts = locale.split("-")
    script = next((p for p in parts[1:] if len(p) == 4), "")
    region = next((p for p in parts[1:] if len(p) in (2, 3)), "")
    return parts[0], script, region


def locale_fields(locale):
    """Returns the C initializer of a locale: its language subtag, and its script and region from their constants in
    pr/locale.h, which must name them."""
    with open(os.path.join(ROOT, "lib", "locale", "include", "pr", "locale.h"), encoding="utf-8") as f:
        names = set(re.findall(r"\b(Pr(?:Language|Script|Region)_\w+)", f.read()))
    language, script, region = locale_parts(locale)
    parts = ("PrScript_" + (script.capitalize() or "Zzzz"), "PrRegion_" + (region.upper() or "None"))
    for name in parts:
        if name not in names:
            raise SystemExit("gen_hyphen: pr/locale.h has no %s, for locale %s" % (name, locale))
    return "%s, %s, %s" % ((view(language),) + parts)


def view(text):
    return "PrStringView{%s, %d}" % (c_string(text), len(text.encode("utf-8")))


def source_url():
    """Returns the URL of hyph-utf8's tree at the commit that the checkout is at: the fetch leaves the pinned commit
    checked out as a detached HEAD, which git records as the commit itself."""
    with open(os.path.join(CHECKOUT, ".git", "HEAD"), encoding="utf-8") as f:
        return "https://github.com/hyphenation/tex-hyphen/tree/%s/hyph-utf8" % f.read().strip()


def generate(languages):
    check_lists()
    check_notices()
    tags = kept(languages)
    generated = banner(__file__, "hyph-utf8", source_url())
    head = namespaced([generated, "\n// The hyphenation rules that lib/text builds in, from hyph-utf8.\n",
                       '\n#pragma once\n\n#include "pr/text_hyphen.h"\n'], [
        "\n// A built-in language, by its hyph-utf8 tag.\n",
        "struct TextHyphenBuiltIn {\n    PrStringView tag;\n    const PrTextHyphenator* hyphenator;\n};\n",
        "\n// A locale that a built-in language is for, by its language's subtag, with no script or no region for every one\n"
        "// of its language.\n",
        "struct TextHyphenDefault {\n    PrStringView language;\n    PrScript script;\n    PrRegion region;\n"
        "    const PrTextHyphenator* hyphenator;\n};\n",
        "\n// The built-in languages that the build keeps, in order of tag, and the locales they are found by.\n",
        "extern const TextHyphenBuiltIn* const PR_NULLABLE kTextHyphenBuiltIns;\n",
        "extern const uint32_t kTextHyphenBuiltInCount;\n",
        "extern const TextHyphenDefault* const PR_NULLABLE kTextHyphenDefaults;\n",
        "extern const uint32_t kTextHyphenDefaultCount;\n",
    ])
    body = ["\nnamespace {\n"]
    entries = []
    defaults = []
    for tag in sorted(tags):
        language = LANGUAGES[tag]
        fields = header(tag)
        check_license(tag, fields)
        before, after = minimums(tag, fields)
        try:
            tables = hyphen_rules.compile_tex(read(tag, "pat"), read(tag, "hyp"), before, after, language.capitalized)
        except hyphen_rules.RulesError as e:
            raise SystemExit("hyph-%s: %s" % (tag, e))
        name = "k" + identifier(tag)
        body.append("\n// %s.\n%s" % (fields["title"], hyphen_rules.cpp(name, tables).lstrip("\n")))
        entries.append("    {%s, &%s},\n" % (view(tag), name))
        for locale in language.locales:
            defaults.append("    {%s, &%s},\n" % (locale_fields(locale), name))
    body.append("\n} // namespace\n")
    if entries:
        body.append("\nconst TextHyphenBuiltIn kBuiltIns[] = {\n%s};\n" % "".join(entries))
        body.append("const TextHyphenBuiltIn* const PR_NULLABLE kTextHyphenBuiltIns = kBuiltIns;\n")
    else:
        body.append("\nconst TextHyphenBuiltIn* const PR_NULLABLE kTextHyphenBuiltIns = nullptr;\n")
    body.append("const uint32_t kTextHyphenBuiltInCount = %d;\n" % len(entries))
    if defaults:
        body.append("\nconst TextHyphenDefault kDefaults[] = {\n%s};\n" % "".join(defaults))
        body.append("const TextHyphenDefault* const PR_NULLABLE kTextHyphenDefaults = kDefaults;\n")
    else:
        body.append("\nconst TextHyphenDefault* const PR_NULLABLE kTextHyphenDefaults = nullptr;\n")
    body.append("const uint32_t kTextHyphenDefaultCount = %d;\n" % len(defaults))
    write("lib/text/src/text_hyphen_data.h", head)
    write("lib/text/src/text_hyphen_data.cpp", namespaced(
        [generated, '\n#include "text/src/text_hyphen_data.h"\n\n#include "text/src/text_hyphen.h"\n'], body))
    generate_fixtures(generated)


# ----------------------------------------------------------------------------------------------------------------------
# Test fixtures

# The rules that lib/text's tests hyphenate by (lib/text/tests/test_text_hyphen.cpp), compiled: each by its name, as
# TeX's patterns and exceptions with the fewest letters before and after a break, or as a libhyphen dictionary.
FIXTURES = (
    ("TexOdd", "tex", ("a1b\nb2c\n1cd 3d4e", "", 1, 1)),
    ("TexEven", "tex", ("a1b ab2", "", 1, 1)),
    ("TexDots", "tex", (".a1 1z.", "", 1, 1)),
    ("TexA1b", "tex", ("a1b", "", 1, 1)),
    ("TexMinimums", "tex", ("1a 1b 1c 1d 1e", "", 2, 2)),
    ("TexExceptions", "tex", ("1b 1c", "ab-c  ta-ble", 1, 1)),
    ("TexWhole", "tex", ("1b", "abab", 1, 1)),
    ("TexB", "tex", ("1b", "", 1, 1)),
    ("TexCapitalized", "tex", ("1b", "", 1, 1, True)),
    ("DictionaryCharset", "dictionary", (b"ISO8859-1\nLEFTHYPHENMIN 1\nRIGHTHYPHENMIN 1\n% a comment\n\xE41b\n",)),
    ("DictionaryPlain", "dictionary", (b"UTF-8\n1b\n",)),
    ("DictionaryCompound", "dictionary", (b"UTF-8\nLEFTHYPHENMIN 1\nRIGHTHYPHENMIN 1\n1b\n",)),
    ("DictionaryLevels", "dictionary", (b"UTF-8\nLEFTHYPHENMIN 1\nRIGHTHYPHENMIN 1\nCOMPOUNDLEFTHYPHENMIN 2\n"
                                        b"COMPOUNDRIGHTHYPHENMIN 2\nc1\nNEXTLEVEL\n1b\n",)),
)


def generate_fixtures(generated):
    """Writes the hyphenators of the tests: FIXTURES, and each dictionary of libhyphen's tests, as the hyphen suite's
    harness reads them (tools/suite/hyphen.py), with null for one that does not compile and the reason."""
    decls = []
    body = ["\nnamespace {\n"]
    for name, kind, args in FIXTURES:
        tables = (hyphen_rules.compile_tex if kind == "tex" else hyphen_rules.compile_dictionary)(*args)
        body.append(hyphen_rules.cpp("k" + name, tables))
    suite = []
    for test in suite_tests():
        with open(os.path.join(LIBHYPHEN_TESTS, test + ".pat"), "rb") as f:
            data = f.read()
        try:
            body.append(hyphen_rules.cpp("kSuite" + identifier(test), hyphen_rules.compile_dictionary(data)))
            suite.append("    {%s, &kSuite%s, {}},\n" % (view(test), identifier(test)))
        except hyphen_rules.RulesError as e:
            suite.append("    {%s, nullptr, %s},\n" % (view(test), view("%s: %s" % (e.kind, e))))
    body.append("\n} // namespace\n\n")
    for name, _, _ in FIXTURES:
        decls.append("extern const PrTextHyphenator* const kTextHyphenFixture%s;\n" % name)
        body.append("const PrTextHyphenator* const kTextHyphenFixture%s = &k%s;\n" % (name, name))
    decls.append("\n// A dictionary of libhyphen's tests, by the test's name: its hyphenator, or null and why it does not "
                 "compile.\nstruct TextHyphenSuiteRules {\n    PrStringView test;\n    const PrTextHyphenator* PR_NULLABLE "
                 "hyphenator;\n    PrStringView error;\n};\n\nextern const TextHyphenSuiteRules kTextHyphenSuiteRules[];\n"
                 "extern const uint32_t kTextHyphenSuiteRuleCount;\n")
    body.append("\nconst TextHyphenSuiteRules kTextHyphenSuiteRules[] = {\n%s};\nconst uint32_t kTextHyphenSuiteRuleCount = %d;\n"
                % ("".join(suite), len(suite)))
    head = [generated, "\n// The hyphenators that lib/text's tests hyphenate by (tools/gen/gen_hyphen.py FIXTURES), and "
            "those of libhyphen's tests.\n", '\n#pragma once\n\n#include "pr/text_hyphen.h"\n']
    write("lib/text/tests/text_hyphen_fixtures.h", namespaced(head, ["\n"] + decls))
    write("lib/text/tests/text_hyphen_fixtures.cpp", namespaced(
        [generated, '\n#include "text/tests/text_hyphen_fixtures.h"\n\n#include "text/src/text_hyphen.h"\n'],
        body))


def suite_tests():
    """Returns the names of libhyphen's tests that its Makefile.am lists, in its order."""
    with open(os.path.join(LIBHYPHEN_TESTS, "Makefile.am"), encoding="utf-8") as f:
        text = f.read()
    match = re.search(r"^TESTS\s*=((?:[^\n]*\\\n)*[^\n]*)", text, re.M)
    if match is None:
        raise SystemExit("gen_hyphen: libhyphen's Makefile.am lists no tests")
    return [name[:-len(".test")] for name in match.group(1).replace("\\", " ").split() if name.endswith(".test")]


# ----------------------------------------------------------------------------------------------------------------------
# Notices


def notices():
    """Returns the section of THIRD_PARTY_NOTICES.md for the built-in patterns, wrapped as the file is."""
    out = ["## Hyphenation patterns\n\n", textwrap.fill(
        "`lib/text/src/text_hyphen_data.cpp` is generated by `tools/gen/gen_hyphen.py` from the hyphenation patterns of "
        "hyph-utf8 (https://github.com/hyphenation/tex-hyphen), as CTAN released it on 2024-12-31. The patterns and "
        "exceptions of each language below are converted from hyph-utf8's `hyph-TAG.pat.txt` and `hyph-TAG.hyp.txt`: "
        "their white space is changed, a program compiles them into tables, and they are not the original files. Each "
        "is used under the license named beside it.", 120), "\n\n"]
    own = []
    for tag in sorted(LANGUAGES):
        language = LANGUAGES[tag]
        fields = header(tag)
        copyright = " ".join(str(fields.get("copyright", "")).split()).rstrip(".")
        if language.license == NOTICE:
            used = "its own notice (below)"
            own.append((tag, notice_text(tag, fields)))
        else:
            used = LICENSE_NAMES[language.license]
        entry = "`hyph-%s`, %s. %s. Used under %s." % (tag, fields["title"].rstrip(",."), copyright, used)
        out.append(textwrap.fill(entry, 120, initial_indent="- ", subsequent_indent="  ") + "\n")
    for tag, text in own:
        paragraphs = [textwrap.fill(" ".join(p.split()), 100) for p in text.strip().split("\n\n")]
        out.append("\nThe notice of `hyph-%s`:\n\n```\n%s\n```\n" % (tag, "\n\n".join(paragraphs)))
    return "".join(out)


def check_notices():
    """Fails unless THIRD_PARTY_NOTICES.md holds the section that notices() writes."""
    with open(NOTICES, encoding="utf-8") as f:
        text = f.read()
    if notices() not in text:
        raise SystemExit("THIRD_PARTY_NOTICES.md lacks the notices of the hyphenation patterns as they are now; write "
                         "them with python3 -m tools.gen.gen_hyphen --notices")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--languages", default="",
                    help="the languages to keep, as language subtags separated by commas, or every one where empty")
    ap.add_argument("--notices", action="store_true", help="print the notices of the built-in patterns")
    args = ap.parse_args()
    if args.notices:
        sys.stdout.write(notices())
        return
    generate([l for l in args.languages.split(",") if l])


if __name__ == "__main__":
    main()
