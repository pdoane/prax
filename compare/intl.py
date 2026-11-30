"""The intl domain: lib/intl's services beside ICU's C API on the same inputs (intl/intl_compare.cpp), with the
platform's ICU, on macOS: Apple's libicucore. It also records ICU's answers that Prax's intl-calendars and
intl-tailorings suites check lib/intl against without ICU (tools/suite/intl), through the Node.js that the pinned
Emscripten release installs (tools/build/emsdk.py), whose Intl is ICU's: each calendar's dates (intl/calendars.mjs), and
each of CLDR's collations' words in ICU's order (intl/tailorings.mjs). A record that is missing is written, and the
tailorings' again when the CLDR that their words come from moves.
"""

import argparse
import json
import os
import random
import shutil
import subprocess
import sys
import tempfile
import unicodedata

from compare import build, speed
from tools import dev
from tools.build import emsdk
from tools.fetch import checkouts
from tools.gen import gen_collation
from tools.gen import gen_intl
from tools.suite.intl import calendars
from tools.suite.intl import tailorings

HERE = os.path.join(build.SOURCE, "intl")

# The most strings of a collation's rules that its words take, and the pairs of them.
STRINGS = 600
PAIRS = 300
LETTERS = [chr(c) for c in range(ord("a"), ord("z") + 1)] + [chr(c) for c in range(ord("A"), ord("Z") + 1)]
# Characters of the groups that a collation's reordering moves, which every collation's words hold beside its own:
# spaces and punctuation, symbols, currency signs, digits, and letters of scripts across the root's order.
GROUPS = list(" _-,;:!?.'\"()[]{}@*/\\&#%`^+<=>|~$£¥€0123456789") + [
    "α", "β", "Ω", "а", "б", "Я", "ა", "ա", "א", "ב", "ا", "ب", "ܐ", "ހ", "अ", "क", "অ", "ਕ", "ક", "କ", "க", "క",
    "ಕ", "ക", "ක", "ก", "ข", "ກ", "ཀ", "က", "ក", "ᄀ", "가", "あ", "ア", "ㄅ", "一", "中", "ꀀ", "ሀ", "Ꭰ", "ᐁ", "ᚠ",
]


def collations():
    """Returns the collations, as (part, the locale that Intl.Collator takes, its usage, whether it is the locale's
    default, its resolved rules)."""
    rules = gen_collation.collation_rules()
    defaults = gen_collation.collation_defaults()
    out = []
    for file, kind in sorted(rules):
        if kind.startswith("private-") or not rules[(file, kind)].strip():
            continue
        tag = "und" if file == "root" else gen_intl.join(*gen_intl.cldr_tag(file))
        if kind == "standard":
            out.append((tag, tag, "sort", False, gen_collation.resolve(rules, (file, kind))))
        elif kind == "search":
            out.append((tag + "-search", tag, "search", False, gen_collation.resolve(rules, (file, kind))))
        else:
            name = "%s-u-co-%s" % (tag, kind)
            out.append((name, name, "sort", defaults.get(file) == kind, gen_collation.resolve(rules, (file, kind))))
    return out


def words(part, rules):
    """Returns the words of a collation: the strings that its rules name, each string's characters, their cases, and
    their sample beside letters and in pairs."""
    strings = []
    for token in gen_collation.tokens(rules):
        if token.kind != "text":
            continue
        text = "".join(chr(c) for c in token.value)
        strings.append(text)
        strings += [chr(c) for c in token.value]
    strings = sorted({unicodedata.normalize("NFC", s) for s in strings if s.strip() and len(s) <= 8})
    chosen = random.Random(part)
    strings = strings or list(LETTERS)
    if len(strings) > STRINGS:
        strings = sorted(chosen.sample(strings, STRINGS))
    out = set(strings) | set(LETTERS) | set(GROUPS)
    out |= {s.upper() for s in strings} | {s.lower() for s in strings}
    for s in strings[:STRINGS // 3]:
        out |= {"a" + s, s + "a", "z" + s + "z"}
    for _ in range(PAIRS):
        out.add(chosen.choice(strings) + chosen.choice(strings))
    return sorted(w for w in out if w)


def record_tailorings(node):
    """Records each collation's words, as ICU sorts them, to <part>.txt in the tailorings' record: a first line of the
    locale and the collation's type, then a line of each word, its relation to the one before it and its code points
    in hexadecimal. The record is written whole, then put in place, so that a record is never partly written."""
    directory = tailorings.RECORD + ".new"
    shutil.rmtree(directory, ignore_errors=True)
    os.makedirs(directory)
    found = collations()
    with tempfile.TemporaryDirectory() as scratch:
        request = os.path.join(scratch, "words.json")
        answer = os.path.join(scratch, "sorted.json")
        with open(request, "w", encoding="utf-8") as f:
            json.dump([{"part": part, "locale": locale, "usage": usage, "isDefault": default,
                        "words": words(part, rules)} for part, locale, usage, default, rules in found], f)
        done = subprocess.run([node, os.path.join(HERE, "tailorings.mjs"), request, answer])
        if done.returncode != 0:
            sys.exit("tailorings.mjs exited %d" % done.returncode)
        sorted_words = json.load(open(answer, encoding="utf-8"))
    parts = []
    for part, locale, usage, _, _ in found:
        if sorted_words[part] is None:
            continue
        kind = "search" if usage == "search" else (locale.split("-u-co-")[1] if "-u-co-" in locale else "standard")
        base = locale.split("-u-co-")[0]
        with open(os.path.join(directory, part + ".txt"), "w", encoding="utf-8") as f:
            f.write("%s %s\n" % (base, kind))
            for relation, word in sorted_words[part]:
                f.write("%s %s\n" % (relation, " ".join("%04X" % ord(c) for c in word)))
        parts.append(part)
    with open(os.path.join(directory, tailorings.STAMP), "w", encoding="utf-8") as f:
        f.write(checkouts.CLDR_COMMIT + "\n")
    shutil.rmtree(tailorings.RECORD, ignore_errors=True)
    os.rename(directory, tailorings.RECORD)
    print("intl: recorded ICU's order of %d collations" % len(parts))




def record_calendars(node):
    """Records the dates of each calendar that the record does not hold, as calendars.mjs writes them."""
    os.makedirs(calendars.RECORD, exist_ok=True)
    for calendar, first in calendars.CALENDARS.items():
        path = os.path.join(calendars.RECORD, calendar + ".txt")
        if os.path.exists(path):
            continue
        command = [node, os.path.join(HERE, "calendars.mjs"), calendar, str(first), str(calendars.LAST_YEAR)]
        done = subprocess.run(command, stdout=subprocess.PIPE)
        if done.returncode != 0:
            sys.exit("calendars.mjs %s exited %d" % (calendar, done.returncode))
        with open(path + ".new", "wb") as f:
            f.write(done.stdout)
        os.replace(path + ".new", path)
        print("intl: recorded ICU's dates of the %s calendar" % calendar)


def run(argv, measure):
    parser = argparse.ArgumentParser(prog="./dev.sh compare intl")
    parser.add_argument("cases", nargs="*", help="cases by the start of the name, as collator latin; every case by "
                        "default")
    args = parser.parse_args(argv)
    if not tailorings.recorded() or not os.path.isdir(calendars.RECORD) or len(os.listdir(calendars.RECORD)) < len(
            calendars.CALENDARS):
        checkouts.fetch("cldr")
        emsdk.fetch()
        node = emsdk.node(build.ROOT)
        record_calendars(node)
        if not tailorings.recorded():
            record_tailorings(node)
    if not dev.darwin():
        print("intl: the speed comparison reads the platform's ICU, on macOS")
        return True
    return speed.table([build.program("intl_compare"), *args.cases], "intl_compare", measure)
