"""Compiles hyphenation rules into the tables that lib/text hyphenates by (lib/text/src/text_hyphen.h), as C++
that the hyphenation generator writes (tools/gen/gen_hyphen.py).

Rules come as TeX's patterns and exceptions, as hyph-utf8 publishes them, or as a libhyphen dictionary, as LibreOffice
and other programs ship them (https://github.com/hunspell/hyphen/blob/master/README.hyphen). A dictionary names its
charset on its first line, and may find the parts of a compound word with one set of patterns before it breaks the
parts with another (README.compound). The compiled rules read as the text does: libhyphen's reading of a dictionary,
quirks included, which its tests check (tools/suite/hyphen.py). A word breaks without changing its spelling, so a
dictionary whose patterns change it (README.nonstandard) does not compile.

A pattern is spelled in symbols: 1 for either end of a word, and from 2 the letters in order of code point. A level is
a trie of its patterns, packed in uint32 slots: the child of the node whose base is `b` by symbol `s` is the slot
`b + s` if that slot's symbol is `s`. A slot holds its symbol, the base of its child (zero if the child has no
children), and one more than the index of the op of the pattern that ends at its child (zero for none), in as few bits
as the rules need. The root's base is zero, and every other node's is its own. Identical subtrees are one. An op gives
the numbers of the places of its pattern from the first that is not zero.
"""

import codecs
import json
import os
import re

import tools

SYMBOL_EDGE = 1
SYMBOL_FIRST_LETTER = 2

# The widest span of code points whose symbols are a direct table, rather than a sorted list of the letters.
DIRECT_SPAN = 1024

# The default minimums of rules that state none.
DEFAULT_MINIMUM = 2


class RulesError(Exception):
    """Rules that do not compile: `kind` is Syntax for text that does not parse, NotSupported for a dictionary's charset
    that is not one of the Encoding Standard's or a pattern that changes the spelling, or InvalidData for text that is
    not in its charset or rules that do not fit the compiled form."""

    def __init__(self, kind, message):
        super().__init__(message)
        self.kind = kind


# ----------------------------------------------------------------------------------------------------------------------
# Reading


class Pattern:
    """A pattern as it is read: its code points, `.` for an edge; the numbers of the places before each and after the
    last; and its order, since a later pattern of the same letters wins."""

    def __init__(self, symbols, values, order):
        self.symbols = symbols
        self.values = values
        self.order = order


class Rules:
    """The patterns of the compound level and the word level, and the rest that the compiled rules hold."""

    def __init__(self):
        self.levels = ([], [])
        self.current = 1
        self.order = 0
        self.compound = False
        self.before = 0
        self.after = 0
        self.compound_before = 0
        self.compound_after = 0
        self.no_hyphen = []
        self.exceptions = []
        self.capitalized = False

    def read_pattern(self, token):
        """Reads a pattern into the current level. A digit gives the place before the next letter its number, and the
        last of several digits there counts, as libhyphen reads them."""
        symbols = []
        values = [0]
        for c in token:
            if "0" <= c <= "9":
                values[-1] = ord(c) - ord("0")
                continue
            symbols.append(c)
            values.append(0)
        self.order += 1
        if not symbols:
            return
        self.levels[self.current].append(Pattern(symbols, values, self.order))


def leading_number(text):
    """Parses a number at the start of `text` as libhyphen reads an option's, with atoi: after spaces and tabs, its
    digits, or zero if there are none, at most 255."""
    text = text.lstrip(" \t")
    digits = 0
    while digits < len(text) and "0" <= text[digits] <= "9":
        digits += 1
    return min(int(text[:digits]), 255) if digits else 0


ASCII_SPACE = " \t\n\f\r"


def ascii_words(text):
    """Returns the words of `text` that ASCII whitespace separates, as lib/text reads them."""
    return [word for word in re.split("[ \t\n\f\r]+", text) if word]


def read_no_hyphen(text):
    """Reads a list of strings separated by commas, next to which no word breaks."""
    text = text.strip(ASCII_SPACE)
    return text.split(",") if text else []


def read_tex(rules, text):
    """Reads TeX's patterns, separated by white space, with `%` starting a comment to the end of its line."""
    rules.current = 1
    for line in text.split("\n"):
        for token in ascii_words(line.split("%", 1)[0]):
            rules.read_pattern(token)


def read_exceptions(rules, text):
    """Reads TeX's exceptions: words separated by white space, each with a hyphen-minus where it breaks. A later
    exception of the same word wins."""
    found = {}
    for token in ascii_words(text):
        word = []
        breaks = []
        for c in token:
            if c == "-":
                if not word or (breaks and breaks[-1] == len(word)):
                    raise RulesError("Syntax", "exception %r breaks at its start or twice in one place" % token)
                breaks.append(len(word))
                continue
            word.append(c)
        if not word or (breaks and breaks[-1] == len(word)):
            raise RulesError("Syntax", "exception %r is empty or breaks at its end" % token)
        if len(word) > 255:
            raise RulesError("InvalidData", "exception %r is longer than 255 code points" % token)
        found["".join(word)] = breaks
    rules.exceptions = sorted(found.items(), key=lambda item: item[0].encode("utf-8"))


# The Python codecs of the Encoding Standard's encodings whose names Python does not know as they are.
CODECS = {"iso-8859-8-i": "iso8859_8", "x-mac-cyrillic": "mac_cyrillic", "big5": "big5hkscs"}


def charset_of(label):
    """Returns the Python codec of an Encoding Standard label (https://encoding.spec.whatwg.org/#names-and-labels), or
    None for a label that names none of its encodings, or one that Python does not decode."""
    path = os.path.join(tools.ROOT, "third_party", "encoding", "encodings.json")
    if not os.path.exists(path):
        raise SystemExit("the Encoding Standard's labels are missing; run ./dev.sh fetch encodings")
    with open(path, encoding="utf-8") as f:
        groups = json.load(f)
    label = label.strip(ASCII_SPACE).lower()
    for group in groups:
        for encoding in group["encodings"]:
            if label in encoding["labels"]:
                name = encoding["name"].lower()
                try:
                    return codecs.lookup(CODECS.get(name, name)).name
                except LookupError:
                    return None
    return None


def read_dictionary(rules, data):
    """Reads a libhyphen dictionary: its first line names its charset, and the rest is in it."""
    label, _, body = data.partition(b"\n")
    charset = charset_of(label.decode("latin-1"))
    if charset is None:
        raise RulesError("NotSupported", "the dictionary's charset, %r, is not one of the Encoding Standard's" %
                         label.decode("latin-1").strip())
    try:
        text = body.decode(charset)
    except UnicodeDecodeError as e:
        raise RulesError("InvalidData", "the dictionary is not in its charset, %s: %s" % (charset, e))
    utf8 = charset == "utf-8"
    # Options of the dictionary, then of the word level if a second level follows NEXTLEVEL.
    options = [dict(before=0, after=0, compound_before=0, compound_after=0, no_hyphen=None) for _ in range(2)]
    sections = 1
    rules.current = 0
    for line in text.split("\n"):
        if line.endswith("\r"):
            line = line[:-1]
        if line.startswith("NEXTLEVEL"):
            if sections == 2:
                break
            sections = 2
            rules.current = 1
            continue
        if line.startswith("%"):
            continue
        o = options[1 if rules.current == 1 and sections == 2 else 0]
        if line.startswith("LEFTHYPHENMIN"):
            o["before"] = leading_number(line[13:])
        elif line.startswith("RIGHTHYPHENMIN"):
            o["after"] = leading_number(line[14:])
        elif line.startswith("COMPOUNDLEFTHYPHENMIN"):
            o["compound_before"] = leading_number(line[21:])
        elif line.startswith("COMPOUNDRIGHTHYPHENMIN"):
            o["compound_after"] = leading_number(line[22:])
        elif line.startswith("NOHYPHEN"):
            o["no_hyphen"] = read_no_hyphen(line[8:])
        else:
            # The pattern is the text before the first space or control character. A slash starts a change of spelling.
            end = 0
            while end < len(line) and ord(line[end]) > 0x20:
                end += 1
            if "/" in line[:end]:
                raise RulesError("NotSupported", "the pattern %r changes the spelling of a word where it breaks" %
                                 line[:end])
            rules.read_pattern(line[:end])
    rules.compound = True
    top = options[0]
    rules.before = top["before"]
    rules.after = top["after"]
    if sections == 2:
        rules.compound_before = top["compound_before"]
        rules.compound_after = top["compound_after"]
        rules.no_hyphen = top["no_hyphen"] or []
        return
    # The patterns read are the word level's, under libhyphen's default compound level, which splits words at hyphens
    # and apostrophes and does not break next to them. Its minimums are the dictionary's own, or else three.
    rules.levels[1][:] = rules.levels[0]
    rules.levels[0][:] = []
    rules.current = 0
    rules.read_pattern("1-1")
    rules.read_pattern("1'1")
    if utf8:
        rules.read_pattern("1–1")
        rules.read_pattern("1’1")
    rules.compound_before = top["compound_before"] or top["before"] or 3
    rules.compound_after = top["compound_after"] or top["after"] or 3
    rules.no_hyphen = read_no_hyphen("',–,’,-" if utf8 else "',-")


# ----------------------------------------------------------------------------------------------------------------------
# Compiling


class Node:
    __slots__ = ("children", "op", "key", "base")

    def __init__(self):
        self.children = {}
        self.op = 0
        self.key = None
        self.base = 0


def bits_of(value):
    return max(value.bit_length(), 1)


class Compiler:
    def __init__(self, rules):
        self.rules = rules
        letters = sorted({c for level in rules.levels for p in level for c in p.symbols if c != "."})
        self.letters = letters
        self.symbol = {c: i + SYMBOL_FIRST_LETTER for i, c in enumerate(letters)}
        self.symbol["."] = SYMBOL_EDGE
        self.ops = {}               # by its fields, one more than its index
        self.values = {}            # the offset of each run of numbers
        self.value_bytes = bytearray()

    def op_of(self, pattern):
        """Returns one more than the index of the op of a pattern, adding it if it is new."""
        v = pattern.values
        first = 0
        last = len(v)
        while first < last and v[first] == 0:
            first += 1
        while last > first and v[last - 1] == 0:
            last -= 1
        numbers = bytes(v[first:last])
        if numbers not in self.values:
            self.values[numbers] = len(self.value_bytes)
            self.value_bytes += numbers
        if first > 255 or last - first > 255:
            raise RulesError("InvalidData", "a pattern is longer than 254 letters")
        key = (self.values[numbers], first, last - first)
        if key not in self.ops:
            self.ops[key] = len(self.ops) + 1
        return self.ops[key]

    def trie(self, patterns):
        """Returns the root of the trie of `patterns`, which are in the order read, so that the last of several patterns
        of the same letters wins."""
        root = Node()
        symbol = self.symbol
        for p in patterns:
            node = root
            for c in p.symbols:
                children = node.children
                s = symbol[c]
                child = children.get(s)
                if child is None:
                    child = children[s] = Node()
                node = child
            node.op = self.op_of(p)
        return root

    def pack(self, root):
        """Returns the slots of the trie whose root is `root`, with identical subtrees as one."""
        unique = {}
        order = []
        edges = 0

        def merge(node):
            nonlocal edges
            children = node.children
            items = sorted(children.items())
            for s, child in items:
                children[s] = merge(child) if child.children else unique.setdefault((child.op, ()), child)
            key = (node.op, tuple((s, id(children[s])) for s, _ in items))
            found = unique.get(key)
            if found is None:
                found = unique[key] = node
                order.append(node)
                edges += len(items)
            return found

        for s, child in list(root.children.items()):
            root.children[s] = merge(child) if child.children else unique.setdefault((child.op, ()), child)
        # The nodes in the order merged, each after its children; the root's base is zero. Each takes the first base
        # whose slots are free, which a search finds from the free slots alone: free[i] leads to the first
        # free slot from i, as a disjoint set with its paths halved. The arrays grow, rarely, to hold the largest symbol
        # past the slot searched.
        largest = len(self.letters) + SYMBOL_FIRST_LETTER
        free = list(range(2 * (edges + largest)))
        used = bytearray(len(free))
        bases = bytearray(len(free))
        bases[0] = 1

        def grow():
            more = len(free)
            free.extend(range(more, 2 * more))
            used.extend(bytes(more))
            bases.extend(bytes(more))

        def take(i):
            free[i] = i + 1
            used[i] = 1

        for s in root.children:
            take(s)
        for node in order:
            symbols = sorted(node.children)
            first = symbols[0]
            rest = symbols[1:]
            at = first + 1
            while True:
                if at + largest >= len(free):
                    grow()
                # The first free slot from `at`.
                while free[at] != at:
                    free[at] = free[free[at]]
                    at = free[at]
                base = at - first
                if base + largest >= len(free):
                    grow()
                if not bases[base] and not any(used[base + s] for s in rest):
                    break
                at += 1
            node.base = base
            bases[base] = 1
            for s in symbols:
                take(base + s)
        nodes = [(0, root)] + [(n.base, n) for n in order]
        count = max((base + s + 1 for base, n in nodes for s in n.children), default=1)
        slots = [None] * count
        for base, node in nodes:
            for s, child in node.children.items():
                slots[base + s] = (s, child.base if child.children else 0, child.op)
        return slots

    def compile(self):
        rules = self.rules
        levels = [self.trie(rules.levels[0]) if rules.compound else None, self.trie(rules.levels[1])]
        t = Tables()
        t.levels = [self.pack(root) if root is not None else [] for root in levels]
        t.symbol_bits = bits_of(len(self.letters) + SYMBOL_FIRST_LETTER - 1)
        t.link_bits = bits_of(max(len(slots) for slots in t.levels))
        op_bits = bits_of(len(self.ops))
        if t.symbol_bits + t.link_bits + op_bits > 32:
            raise RulesError("InvalidData", "the rules need %d bits a slot, more than 32: %d letters, %d slots, %d ops" %
                             (t.symbol_bits + t.link_bits + op_bits, len(self.letters), max(map(len, t.levels)),
                              len(self.ops)))
        t.levels = [[0 if s is None else s[0] | s[1] << t.symbol_bits | s[2] << (t.symbol_bits + t.link_bits)
                     for s in slots] for slots in t.levels]
        t.compound = rules.compound
        t.capitalized = rules.capitalized
        t.minimums = (rules.before or DEFAULT_MINIMUM, rules.after or DEFAULT_MINIMUM, rules.compound_before,
                      rules.compound_after)
        if any(m > 255 for m in t.minimums):
            raise RulesError("InvalidData", "a minimum is more than 255")
        codes = [ord(c) for c in self.letters]
        if codes and codes[-1] - codes[0] < DIRECT_SPAN:
            t.alphabet_first = codes[0]
            t.direct = [0] * (codes[-1] - codes[0] + 1)
            for i, code in enumerate(codes):
                t.direct[code - codes[0]] = i + SYMBOL_FIRST_LETTER
        else:
            t.sorted = codes
        text = bytearray()
        for word, places in rules.exceptions:
            data = word.encode("utf-8")
            t.exceptions.append((len(text), len(data), len(t.breaks), len(places)))
            text += data
            t.breaks += bytes(places)
        t.text = bytes(text)
        t.ops = [key for key, _ in sorted(self.ops.items(), key=lambda item: item[1])]
        t.values = bytes(self.value_bytes)
        if len(t.values) > 0xffff:
            raise RulesError("InvalidData", "the rules have more than 65535 numbers")
        for string in rules.no_hyphen:
            t.no_hyphen += [ord(c) for c in string]
            t.no_hyphen_ends.append(len(t.no_hyphen))
        return t


class Tables:
    """Compiled rules: the tables that a hyphenator reads (lib/text/src/text_hyphen.h), which cpp() writes."""

    def __init__(self):
        self.levels = [[], []]          # the slots of the compound level and of the word level
        self.symbol_bits = 0
        self.link_bits = 0
        self.compound = False
        self.capitalized = False
        self.minimums = (0, 0, 0, 0)    # before, after, compound before, compound after
        self.alphabet_first = 0
        self.direct = None              # the symbol of each code point from the first, or None
        self.sorted = None              # the code points of the letters in order, or None
        self.ops = []                   # (values, first, count)
        self.values = b""
        self.text = b""
        self.exceptions = []            # (text, size, breaks, break count)
        self.breaks = bytearray()
        self.no_hyphen = []
        self.no_hyphen_ends = []


def numbers(values, per_line):
    return "".join("    " + ", ".join(str(v) for v in values[at:at + per_line]) + ",\n"
                   for at in range(0, len(values), per_line))


def string_lines(data):
    """Returns `data` as adjacent C string literals, a line each."""
    out = []
    for at in range(0, len(data), 48):
        piece = []
        for byte in data[at:at + 48]:
            if byte in (0x22, 0x5C, 0x3F):
                piece.append("\\" + chr(byte))
            elif 0x20 <= byte < 0x7F:
                piece.append(chr(byte))
            else:
                piece.append("\\%03o" % byte)
        out.append('    "%s"\n' % "".join(piece))
    return "".join(out)


def cpp(name, t):
    """Returns the C++ definitions of the tables `t` as the hyphenator `name`, and the arrays that it points to, each
    named from it. The definitions go in an anonymous namespace of pr_impl."""
    out = []

    def array(kind, suffix, values, per_line=16, records=False):
        if not values:
            return "nullptr"
        array_name = name + suffix
        if records:
            body = "".join("    {%s},\n" % ", ".join(str(int(f)) for f in record) for record in values)
        else:
            body = numbers(list(values), per_line)
        out.append("\nconst %s %s[] = {\n%s};\n" % (kind, array_name, body))
        return array_name

    compound = array("uint32_t", "Compound", t.levels[0], 8)
    word = array("uint32_t", "Word", t.levels[1], 8)
    direct = array("uint16_t", "Direct", t.direct or [])
    sorted_ = array("uint32_t", "Sorted", t.sorted or [], 8)
    ops = array("TextHyphenOp", "Ops", t.ops, records=True)
    values = array("uint8_t", "Values", t.values, 24)
    text = "nullptr"
    if t.text:
        text = name + "Text"
        out.append("\nconst char %s[] =\n%s;\n" % (text, string_lines(t.text).rstrip("\n")))
    exceptions = array("TextHyphenException", "Exceptions", t.exceptions, records=True)
    breaks = array("uint8_t", "Breaks", t.breaks, 24)
    no_hyphen = array("uint32_t", "NoHyphen", t.no_hyphen, 8)
    ends = array("uint32_t", "NoHyphenEnds", t.no_hyphen_ends, 8)
    fields = [
        (".levels", "{%s, {%s, %d}}" % ("{%s, %d}" % (compound, len(t.levels[0])) if t.levels[0] else "{}", word,
                                         len(t.levels[1]))),
        (".compound", "true" if t.compound else "false"),
        (".capitalized", "true" if t.capitalized else "false"),
        (".before", t.minimums[0]),
        (".after", t.minimums[1]),
        (".compoundBefore", t.minimums[2]),
        (".compoundAfter", t.minimums[3]),
        (".symbolMask", (1 << t.symbol_bits) - 1),
        (".linkShift", t.symbol_bits),
        (".linkMask", (1 << t.link_bits) - 1),
        (".opShift", t.symbol_bits + t.link_bits),
        (".alphabetFirst", t.alphabet_first),
        (".alphabetCount", len(t.direct) if t.direct else len(t.sorted or [])),
        (".direct", direct),
        (".sorted", sorted_),
        (".ops", ops),
        (".values", values),
        (".text", text),
        (".exceptions", exceptions),
        (".exceptionCount", len(t.exceptions)),
        (".breaks", breaks),
        (".noHyphen", no_hyphen),
        (".noHyphenEnds", ends),
        (".noHyphenEndCount", len(t.no_hyphen_ends)),
    ]
    kept = ["    %s = %s,\n" % (field, value) for field, value in fields if str(value) not in ("0", "false", "nullptr")]
    out.append("\nconst PrTextHyphenator %s = {{\n%s}};\n" % (name, "".join(kept)))
    return "".join(out)


def compile_tex(patterns, exceptions="", before=0, after=0, capitalized=False):
    """Compiles TeX's patterns and exceptions, as UTF-8 text, with the fewest letters that the patterns are made to
    leave before and after a break, or zero for the default."""
    rules = Rules()
    read_tex(rules, patterns)
    read_exceptions(rules, exceptions)
    rules.before = before
    rules.after = after
    rules.capitalized = capitalized
    return Compiler(rules).compile()


def compile_dictionary(data, before=0, after=0, capitalized=False):
    """Compiles a libhyphen dictionary, its bytes, with minimums in place of its own where they are not zero."""
    rules = Rules()
    read_dictionary(rules, data)
    rules.before = before or rules.before
    rules.after = after or rules.after
    rules.capitalized = capitalized
    return Compiler(rules).compile()
