#!/usr/bin/env python3
"""Generates the tables of the Arlington PDF Model, which describes every object of ISO 32000-2 as data: its keys or
array elements, the types that each value may have, the types that its links lead to, whether it is required,
inheritable or indirect, the versions that introduced and deprecated it, and its possible values. The schema of the
tables is lib/pdf/src/pdf_model.h.

    pdf/src/pdf_model_data    each object type (PdfType_Catalog, ...), and the tables of types, keys, choices, links,
                              values and expressions

The model is read from tsv/latest, which merges every version's model and marks what each version changed with
predicates. The model's predicates (its INTERNAL_GRAMMAR.md) are read as follows.

Version predicates are evaluated. fn:SinceVersion, fn:BeforeVersion, fn:IsPDFVersion and fn:Deprecated gate a type, a
link or a possible value, and become a PdfModelGate. In a condition, a gate that applies a statement holds the statement
in its versions and says nothing outside them: there it makes a required key optional and a constraint hold.

Extensions are assumed to be in use, wherever they widen what a file may hold. A file does not say reliably which
extensions it follows, so a key, a type, a link or a value that an extension defines is allowed from the version that
the extension gives, and a key that only an extension defines is no unknown key. Where an extension would narrow what a
file may hold, in a condition of the Required, IndirectReference or SpecialCase fields, fn:Extension is unknown, and
the condition is not checked.

Conditions on values are evaluated where they are cheap and defined by the file alone: the presence and value of a key
(@Key, fn:IsPresent, fn:NotPresent), comparisons and arithmetic, fn:Contains, the lengths of arrays and strings, the
extent of a rectangle, the bits of a bitmask, fn:IsHexString, fn:IsFieldName, fn:ArraySortAscending, the colorants of
a DeviceN space, fn:NotStandard14Font, fn:IsPDFTagged, fn:InKeyMap, fn:FileSize and fn:NumberOfPages. A path of keys
may start at parent:: or trailer::.

The other predicates are unknown, and a condition that depends on one is not checked: fn:FontHasLatinChars and
fn:KeyNameIsColorant need a font's or a colorant's data, fn:ImageIsStructContentItem,
fn:PageContainsStructContentItems and fn:IsAssociatedFile need the structure tree or every link to an object,
fn:InNameTree needs a whole name tree, fn:IsEncryptedWrapper and fn:IsLastInNumberFormatArray need what the model does
not define, fn:NoCycle needs the whole chain, and fn:PageProperty needs a page that a value names.

fn:AlwaysUnencrypted holds, since lib/pdf does not read encrypted files. fn:IsMeaningful says when a key means
something, not when it is allowed, so it is no constraint. fn:Ignore in SpecialCase becomes the key's ignore condition,
under which the key is not checked; fn:Eval elsewhere in SpecialCase becomes the choice's constraint. In PossibleValues,
fn:Eval is a condition that the value meets, and fn:RequiredValue a value that it must be under a condition. A list of
possible values that holds anything else, such as an array, is not checked.

A default value is kept if it is a number, a name, a string, a boolean or the value of another key, and is the same
for each of the key's types. The validator reads it for an absent key in a condition.

Where a row of the model contradicts ISO 32000-2, CORRECTIONS overrides it, as a suite's errata record a case in which
the corpus is wrong (docs/testing.md). Each correction replaces one field of one row with the value that the
specification gives, and cites the clause or table that decides it. A correction records the field's value in the
pinned model too, and fails the generator once the model no longer has it: if the row is gone, if the field already
has the corrected value, or if it has some other value. A new pin is therefore checked against every correction. A
correction fixes what the model says, not how the model is read: the meaning of its grammar, such as parent::, and what
no single row can say, such as a field that is one dictionary with its widget annotation or a field that inherits /DA
from the interactive form dictionary, belong to the validator.
"""

import collections
import os
import re

from tools.gen.gen_common import ROOT, banner, c_string, table, write

SOURCE = os.path.join(ROOT, "third_party", "arlington-pdf-model", "tsv", "latest")
URL = "https://github.com/pdf-association/arlington-pdf-model"

COLUMNS = ["Key", "Type", "SinceVersion", "DeprecatedIn", "Required", "IndirectReference", "Inheritable",
           "DefaultValue", "PossibleValues", "SpecialCase", "Link", "Note"]

# The versions that the model names, each as major * 10 + minor, in order.
VERSIONS = [10, 11, 12, 13, 14, 15, 16, 17, 20]

# The member of PdfModelValueType for each of the model's types.
VALUE_TYPES = {
    "array": "Array", "bitmask": "Bitmask", "boolean": "Boolean", "date": "Date", "dictionary": "Dictionary",
    "integer": "Integer", "matrix": "Matrix", "name": "Name", "name-tree": "NameTree", "null": "Null",
    "number": "Number", "number-tree": "NumberTree", "rectangle": "Rectangle", "stream": "Stream", "string": "String",
    "string-ascii": "StringAscii", "string-byte": "StringByte", "string-text": "StringText",
}

# The predicates that are not evaluated, and are unknown wherever they appear in a condition.
UNKNOWN = {"FontHasLatinChars", "KeyNameIsColorant", "ImageIsStructContentItem", "PageContainsStructContentItems",
           "IsAssociatedFile", "InNameTree", "IsEncryptedWrapper", "IsLastInNumberFormatArray", "NoCycle",
           "PageProperty", "DefaultValue", "ImplementationDependent"}

# The predicates of one path that become an operation of the same name.
PATH_OPS = {"ArrayLength": "ArrayLength", "StringLength": "StringLength", "RectWidth": "RectWidth",
            "RectHeight": "RectHeight", "HasProcessColorants": "HasProcessColorants",
            "HasSpotColorants": "HasSpotColorants", "InKeyMap": "InKeyMap"}

# The predicates without arguments that become an operation.
NULLARY_OPS = {"IsHexString": "IsHexString", "NotStandard14Font": "NotStandard14Font", "IsPDFTagged": "IsPdfTagged",
               "FileSize": "FileSize", "NumberOfPages": "NumberOfPages"}

GATES = ("SinceVersion", "BeforeVersion", "IsPDFVersion")

# A field of the model that contradicts ISO 32000-2: the row `key` of `type`, whose `column` the pinned model gives as
# `model`, and which is `value` instead, for `reason`.
Correction = collections.namedtuple("Correction", "type key column model value reason")


def button_da(field):
    return Correction(field, "DA", "Required", "TRUE", "FALSE",
                      "ISO 32000-2, 12.7.4.3 and Table 228: /DA is required of a field that contains variable text, "
                      "which a button does not; its states are its widget's appearance streams (12.7.5.2)")


def thumbnail_since(key, value):
    return Correction("Thumbnail", key, "SinceVersion", "1.3", value,
                      "ISO 32000-2, 7.3.8.2 and Table 5: every stream has /Length, /Filter and /DecodeParms from PDF "
                      "1.0, and /F, /FFilter and /FDecodeParms from PDF 1.2. A thumbnail is an image XObject (12.3.4), "
                      "and a page's /Thumb has no version (Table 31)")


def piece_info(form):
    return Correction(form, "PieceInfo", "SpecialCase", "[fn:Eval(fn:IsPresent(LastModified))]", "",
                      "ISO 32000-2, Table 31 and Table 93: /LastModified is required if /PieceInfo is present, which "
                      "/LastModified's Required field states. /PieceInfo itself is optional, and the same requirement "
                      "stated again on it makes one defect two findings")


CORRECTIONS = [
    button_da("FieldBtnPush"),
    button_da("FieldBtnCheckbox"),
    button_da("FieldBtnRadio"),
    thumbnail_since("Length", "1.0"),
    thumbnail_since("Filter", "1.0"),
    thumbnail_since("DecodeParms", "1.0"),
    thumbnail_since("F", "1.2"),
    thumbnail_since("FFilter", "1.2"),
    thumbnail_since("FDecodeParms", "1.2"),
    Correction("AnnotText", "Name", "PossibleValues", "[Comment,Key,Note,Help,NewParagraph,Paragraph,Insert]",
               "[Comment,Key,Note,Help,NewParagraph,Paragraph,Insert,*]",
               "ISO 32000-2, 12.5.6.4 and Table 175: the seven names are those whose icons a reader shall provide, "
               "and additional names may be supported, as the model allows for stamp and file attachment icons"),
    piece_info("PageObject"),
    piece_info("XObjectFormType1"),
    piece_info("XObjectFormPrinterMark"),
    piece_info("XObjectFormTrapNet"),
]


def fail(message):
    raise SystemExit("gen_pdf: " + message)


def version(text):
    """Returns the version that `text` names, as major * 10 + minor."""
    match = re.fullmatch(r"([12])\.(\d)", text.strip())
    if not match or int(match[1]) * 10 + int(match[2]) not in VERSIONS:
        fail("%r is not a version of PDF" % text)
    return int(match[1]) * 10 + int(match[2])


def next_version(value):
    """Returns the version after `value`, or the one after 2.0 for 2.0."""
    at = VERSIONS.index(value)
    return VERSIONS[at + 1] if at + 1 < len(VERSIONS) else 21


# ----------------------------------------------------------------------------------------------------------------------
# The model's text

def split_top(text, separator):
    """Splits `text` at each `separator` outside brackets, parentheses and quotes."""
    parts = []
    depth = 0
    quoted = False
    start = 0
    for at, c in enumerate(text):
        if c == "'":
            quoted = not quoted
        elif quoted:
            continue
        elif c in "([":
            depth += 1
        elif c in ")]":
            depth -= 1
        elif c == separator and depth == 0:
            parts.append(text[start:at])
            start = at + 1
    parts.append(text[start:])
    return parts


def per_type(text, count):
    """Splits a field of the form [a];[b];[c] into one part for each of the key's `count` types, each without its
    brackets. A field without brackets holds one part, for a key of one type. An empty field gives empty parts."""
    if text == "":
        return [""] * count
    parts = split_top(text, ";")
    if len(parts) != count:
        if count == 1:
            return [strip_brackets(text)]
        fail("%r has %d parts for %d types" % (text, len(parts), count))
    return [strip_brackets(part) for part in parts]


def strip_brackets(text):
    """Returns `text` without the brackets that enclose it whole, if it has them."""
    if not (text.startswith("[") and text.endswith("]")):
        return text
    depth = 0
    for at, c in enumerate(text):
        depth += c == "["
        depth -= c == "]"
        if depth == 0 and at != len(text) - 1:
            return text
    return text[1:-1]


def call(text):
    """Returns (name, arguments) if `text` is one whole predicate, as fn:Name(a,b), and None otherwise."""
    match = re.match(r"fn:([A-Za-z0-9]+)\(", text)
    if not match or not text.endswith(")"):
        return None
    inner = text[match.end():-1]
    depth = 0
    for c in inner:
        depth += c == "("
        depth -= c == ")"
        if depth < 0:
            return None
    return match[1], [] if inner == "" else split_top(inner, ",")


def gated(text):
    """Returns (gate, inner) for an item that version predicates wrap, as fn:SinceVersion(1.5,X), where the gate is
    (since, before, deprecated, extension) and `inner` is X. An extension is assumed to be in use."""
    since, before, deprecated, extension = 0, 0, 0, False
    while True:
        found = call(text)
        if found is None or found[0] not in GATES + ("Deprecated", "Extension") or len(found[1]) != 2:
            return (since, before, deprecated, extension), text
        name, (first, inner) = found
        if name == "Extension":
            extension = True
        elif name == "Deprecated":
            deprecated = version(first)
        else:
            value = version(first)
            if name in ("SinceVersion", "IsPDFVersion"):
                since = max(since, value)
            if name == "BeforeVersion":
                before = value if before == 0 else min(before, value)
            if name == "IsPDFVersion":
                before = next_version(value) if before == 0 else min(before, next_version(value))
        text = inner


def since_version(text):
    """Returns (version, extension) for a SinceVersion field: the earliest version that introduced the key, and whether
    only an extension defines it."""
    found = call(text)
    if found is None:
        return version(text), False
    name, args = found
    if name == "Extension":
        return (version(args[1]) if len(args) == 2 else VERSIONS[0]), True
    if name == "Eval":
        options = [part.strip() for part in args[0].split(" || ")]
        versions = []
        standard = False
        for option in options:
            value, extension = since_version(option)
            versions.append(value)
            standard |= not extension
        return min(versions), not standard
    fail("SinceVersion %r" % text)


# ----------------------------------------------------------------------------------------------------------------------
# Expressions

TOKEN = re.compile(r"\s*(?:(fn:[A-Za-z0-9]+)\(|('[^']*')|(&&|\|\||==|!=|<=|>=|<|>|\(|\)|,|\+)|"
                   r"(?<= )(-|\*|mod)(?= )|([@A-Za-z0-9._:*\-]+))")


def tokenize(text):
    tokens = []
    at = 0
    while at < len(text):
        if text[at:].strip() == "":
            break
        match = TOKEN.match(text, at)
        if not match or match.end() == at:
            fail("cannot read %r at %d" % (text, at))
        at = match.end()
        if match[1]:
            tokens.append(("fn", match[1][3:]))
        elif match[2]:
            tokens.append(("string", match[2][1:-1]))
        elif match[3]:
            tokens.append(("op", match[3]))
        elif match[4]:
            tokens.append(("op", match[4]))
        else:
            tokens.append(("word", match[5]))
    return tokens


class Parser:
    """Reads an expression of the model into a tree of tuples: ("fn", name, args), (operator, a, b), ("word", text) and
    ("string", text)."""

    def __init__(self, text):
        self.text = text
        self.tokens = tokenize(text)
        self.at = 0

    def peek(self):
        return self.tokens[self.at] if self.at < len(self.tokens) else (None, None)

    def take(self, kind, value=None):
        token = self.peek()
        if token[0] != kind or (value is not None and token[1] != value):
            fail("expected %s in %r" % (value or kind, self.text))
        self.at += 1
        return token

    def parse(self):
        tree = self.binary(0)
        if self.at != len(self.tokens):
            fail("trailing text in %r" % self.text)
        return tree

    LEVELS = (("||",), ("&&",), ("==", "!=", "<=", ">=", "<", ">"), ("+", "-"), ("*", "mod"))

    def binary(self, level):
        if level == len(self.LEVELS):
            return self.atom()
        left = self.binary(level + 1)
        while self.peek()[0] == "op" and self.peek()[1] in self.LEVELS[level]:
            operator = self.take("op")[1]
            left = (operator, left, self.binary(level + 1))
        return left

    def atom(self):
        kind, value = self.peek()
        if kind == "op" and value == "(":
            self.at += 1
            tree = self.binary(0)
            self.take("op", ")")
            return tree
        if kind == "fn":
            self.at += 1
            args = []
            if self.peek() != ("op", ")"):
                args.append(self.binary(0))
                while self.peek() == ("op", ","):
                    self.at += 1
                    args.append(self.binary(0))
            self.take("op", ")")
            return ("fn", value, args)
        if kind in ("word", "string"):
            self.at += 1
            return (kind, value)
        fail("unexpected %r in %r" % (value, self.text))


NUMBER = re.compile(r"-?\d+(\.\d+)?")

COMPARISONS = {"==": "Equal", "!=": "NotEqual", "<": "Less", "<=": "LessEqual", ">": "Greater",
               ">=": "GreaterEqual"}
ARITHMETIC = {"+": "Add", "-": "Subtract", "*": "Multiply", "mod": "Modulo"}


class Expressions:
    """The nodes of every expression, each once: equal expressions share their nodes. Node 0 is the absent
    expression."""

    def __init__(self, model):
        self.model = model
        self.nodes = [("Unknown", 0, 0)]
        self.index = {self.nodes[0]: 0}
        self.unknown = {}

    def node(self, op, a=0, b=0):
        key = (op, a, b)
        if key not in self.index:
            self.index[key] = len(self.nodes)
            self.nodes.append(key)
        return self.index[key]

    def compile(self, text, field, row, outside=False):
        """Returns the node of the condition `text`, from the field `field` of the key `row`. `outside` is the value
        of a version gate that applies a statement in the versions outside its own."""
        self.row = row
        self.field = field
        self.outside = outside
        return self.boolean(Parser(text).parse())

    def literal(self, text, value_type):
        """Returns the node of a value of `value_type` written in a possible value or a default value, or 0 if it
        cannot be one."""
        if text.startswith("'") and text.endswith("'"):
            return self.node("String", self.model.string(text[1:-1]))
        if text.startswith("@"):
            return self.value(("word", text))
        if value_type == "name":
            return self.node("Name", self.model.string(text))
        if value_type == "boolean" and text in ("true", "false"):
            return self.node("Boolean", int(text == "true"))
        if value_type in ("integer", "number", "bitmask") and NUMBER.fullmatch(text):
            return self.value(("word", text))
        return 0

    def path(self, text):
        """Returns the string of a path: the empty string for the key's own value, and trailer::Root for
        trailer::Catalog."""
        text = text.replace("@", "")
        if text == self.row or text == "*":
            return 0
        if text.startswith("trailer::Catalog"):
            text = "trailer::Root" + text[len("trailer::Catalog"):]
        return self.model.string(text)

    def value(self, tree):
        kind = tree[0]
        if kind == "string":
            return self.node("String", self.model.string(tree[1]))
        if kind == "word":
            text = tree[1]
            if "@" in text:
                path = self.path(text)
                return self.node("Self") if path == 0 else self.node("Value", path)
            if text in ("true", "false"):
                return self.node("Boolean", int(text == "true"))
            if text == "null":
                return self.node("Null")
            if NUMBER.fullmatch(text):
                op = "Real" if "." in text else "Integer"
                return self.node(op, self.model.number(float(text)))
            return self.node("Name", self.model.string(text))
        if kind in COMPARISONS:
            return self.node(COMPARISONS[kind], self.value(tree[1]), self.value(tree[2]))
        if kind in ARITHMETIC:
            return self.node(ARITHMETIC[kind], self.value(tree[1]), self.value(tree[2]))
        return self.boolean(tree)

    def gate(self, op, value, statement):
        a = value | (0x100 if self.outside and statement != 0 else 0)
        return self.node(op, a, statement)

    def boolean(self, tree):
        kind = tree[0]
        if kind == "word":
            text = tree[1]
            if "@" in text or text in ("true", "false"):
                return self.value(tree)
            path = self.path(text)
            return self.node("Boolean", 1) if path == 0 else self.node("Present", path)
        if kind == "||":
            return self.node("Or", self.boolean(tree[1]), self.boolean(tree[2]))
        if kind == "&&":
            return self.node("And", self.boolean(tree[1]), self.boolean(tree[2]))
        if kind in COMPARISONS or kind in ARITHMETIC or kind == "string":
            return self.value(tree)
        name, args = tree[1], tree[2]
        if name in ("Eval", "IsRequired", "Ignore", "MustBeDirect", "MustBeIndirect"):
            return self.boolean(args[0]) if args else self.node("Boolean", 1)
        if name == "Not":
            return self.node("Not", self.boolean(args[0]))
        if name in GATES:
            op = {"SinceVersion": "SinceVersion", "BeforeVersion": "BeforeVersion", "IsPDFVersion": "IsVersion"}[name]
            statement = self.boolean(args[1]) if len(args) == 2 else 0
            return self.gate(op, version(args[0][1]), statement)
        if name == "Deprecated":
            return self.boolean(args[1])
        if name == "IsPresent":
            if len(args) == 2:
                return self.node("PresentImplies", self.path(args[0][1]), self.boolean(args[1]))
            return self.boolean(args[0])
        if name == "NotPresent":
            return self.node("Not", self.boolean(args[0]))
        if name == "Contains":
            return self.node("Contains", self.value(args[0]), self.value(args[1]))
        if name in PATH_OPS:
            return self.node(PATH_OPS[name], self.path(args[0][1]))
        if name in ("BitSet", "BitClear"):
            bit = int(args[0][1])
            return self.node("BitsSet" if name == "BitSet" else "BitsClear", bit, bit)
        if name in ("BitsSet", "BitsClear"):
            return self.node(name, int(args[0][1]), int(args[1][1]))
        if name == "IsFieldName":
            return self.node("IsFieldName", self.value(args[0]))
        if name == "ArraySortAscending":
            return self.node("ArraySortAscending", self.path(args[0][1]), int(args[1][1]))
        if name in NULLARY_OPS:
            return self.node(NULLARY_OPS[name])
        if name == "AlwaysUnencrypted":
            return self.node("Boolean", 1)
        if name == "IsMeaningful":
            return self.node("Boolean", 1)
        if name == "Extension" or name in UNKNOWN:
            self.unknown[name] = self.unknown.get(name, 0) + 1
            return self.node("Unknown")
        fail("unknown predicate fn:%s in the %s field of %s" % (name, self.field, self.row))


# ----------------------------------------------------------------------------------------------------------------------
# The model

class Model:
    def __init__(self):
        self.strings = [""]
        self.frozen = False
        self.string_index = {"": 0}
        self.numbers = []
        self.number_index = {}
        self.expressions = Expressions(self)
        self.types = {}
        self.keys = []
        self.key_names = []
        self.choices = []
        self.choice_lists = {}
        self.links = []
        self.link_lists = {}
        self.values = []
        self.value_lists = {}
        self.unchecked_values = 0

    def string(self, text):
        if text not in self.string_index:
            if self.frozen:
                fail("the string %r is interned after the model's text is written" % text)
            self.string_index[text] = len(self.strings)
            self.strings.append(text)
        return self.string_index[text]

    def number(self, value):
        if value not in self.number_index:
            self.number_index[value] = len(self.numbers)
            self.numbers.append(value)
        return self.number_index[value]

    def shared(self, lists, table, items):
        """Returns the first index of `items` in `table`, appending them unless an equal run is there already."""
        key = tuple(items)
        if not items:
            return 0
        if key not in lists:
            lists[key] = len(table)
            table.extend(items)
        return lists[key]


def read_types():
    """Returns each type's rows, by name, sorted by name."""
    out = {}
    for name in sorted(os.listdir(SOURCE)):
        if not name.endswith(".tsv"):
            continue
        with open(os.path.join(SOURCE, name), encoding="utf-8") as f:
            lines = f.read().split("\n")
        if lines[0].split("\t") != COLUMNS:
            fail("%s has another header" % name)
        rows = []
        for line in lines[1:]:
            if line:
                fields = line.split("\t")
                if len(fields) != len(COLUMNS):
                    fail("%s: %r" % (name, line))
                rows.append(dict(zip(COLUMNS, fields)))
        out[name[:-4]] = rows
    return out


def correct(rows_by_type, corrections):
    """Applies `corrections` to the rows of the model's types, and fails if one does not match the model: its row is
    gone, its field already has the corrected value or has another than the one that it records, or it repeats
    another."""
    seen = set()
    for c in corrections:
        name = "%s/%s %s" % (c.type, c.key, c.column)
        if name in seen:
            fail("the correction of %s is given twice" % name)
        seen.add(name)
        if c.column not in COLUMNS or c.column == "Key":
            fail("the correction of %s names no column that it can correct" % name)
        if not c.reason:
            fail("the correction of %s gives no reason" % name)
        rows = [row for row in rows_by_type.get(c.type, []) if row["Key"] == c.key]
        if len(rows) != 1:
            fail("the correction of %s matches %d rows of the model; review it against the model" % (name, len(rows)))
        found = rows[0][c.column]
        if found == c.value:
            fail("the model already gives %s as %r; remove its correction" % (name, c.value))
        if found != c.model:
            fail("the model gives %s as %r, not %r as its correction records; review it against the model" % (
                name, found, c.model))
        rows[0][c.column] = c.value


def is_array(name, rows):
    """Returns true if the type `name` is an array (INTERNAL_GRAMMAR.md, TSV file rules)."""
    first = rows[0]["Key"]
    if re.fullmatch(r"0\*?", first):
        return True
    return first == "*" and (name.startswith("ArrayOf") or name.endswith("Array") or name.endswith("ColorSpace"))


def enum_name(name):
    return "PdfType_" + name.lstrip("_")


def possible_values(model, text, value_type, row):
    """Returns the PdfModelValue tuples of one type's possible values, or None if they are not checked."""
    if text == "":
        return []
    out = []
    for item in split_top(text, ","):
        gate, inner = gated(item)
        found = call(inner)
        if inner == "*":
            return []
        if found is not None and found[0] == "Eval":
            node = model.expressions.compile(inner, "PossibleValues", row, outside=True)
            out.append((node, 0, gate, "Condition"))
        elif found is not None and found[0] == "RequiredValue":
            condition = model.expressions.compile("fn:Eval(%s)" % found[1][0], "PossibleValues", row)
            literal = model.expressions.literal(found[1][1], value_type)
            if literal == 0:
                return None
            out.append((literal, condition, gate, "Required"))
        elif found is not None:
            return None
        else:
            literal = model.expressions.literal(inner, value_type)
            if literal == 0:
                return None
            out.append((literal, 0, gate, "Literal"))
    return out


def special_case(model, text, row):
    """Returns (constraint, ignore) for one type's SpecialCase."""
    if text == "":
        return 0, 0
    found = call(text)
    if found is not None and found[0] == "IsMeaningful":
        return 0, 0
    if "fn:Ignore(" in text:
        return 0, model.expressions.compile(text, "SpecialCase", row)
    return model.expressions.compile(text, "SpecialCase", row, outside=True), 0


def reference(model, text, count, row):
    """Returns (reference, condition) for each of a key's types from its IndirectReference field."""
    if text in ("TRUE", "FALSE"):
        return [("Indirect" if text == "TRUE" else "Any", 0)] * count
    found = call(text)
    if found is not None:
        kind = {"MustBeDirect": "Direct", "MustBeIndirect": "Indirect"}[found[0]]
        condition = model.expressions.compile(text, "IndirectReference", row) if found[1] else 0
        return [(kind, condition)] * count
    out = []
    for part in per_type(text, count):
        if part not in ("TRUE", "FALSE"):
            fail("IndirectReference %r of %s" % (text, row))
        out.append(("Indirect" if part == "TRUE" else "Any", 0))
    return out


def default_value(model, text, types, row):
    """Returns the node of a key's default value, or 0 if it has none that the tables keep."""
    if text == "" or any(value_type in ("array", "rectangle", "matrix") for value_type in types):
        return 0
    parts = {(part, value_type) for part, value_type in zip(per_type(text, len(types)), types) if part != ""}
    if len({part for part, _ in parts}) != 1:
        return 0
    part, value_type = sorted(parts)[0]
    if part.startswith("fn:"):
        return 0
    model.expressions.row = row
    return model.expressions.literal(part, value_type)


def add_key(model, type_name, row, names):
    key = row["Key"]
    types = split_top(row["Type"], ";")
    count = len(types)
    links = per_type(row["Link"], count)
    values = per_type(row["PossibleValues"], count)
    specials = per_type(row["SpecialCase"], count)
    references = reference(model, row["IndirectReference"], count, key)
    choices = []
    ignore = 0
    basic_types = []
    for at, text in enumerate(types):
        gate, inner = gated(text)
        if inner not in VALUE_TYPES:
            fail("type %r of %s/%s" % (inner, type_name, key))
        basic_types.append(inner)
        chosen_links = []
        for link in (split_top(links[at], ",") if links[at] else []):
            link_gate, target = gated(link)
            if target not in names:
                fail("link %r of %s/%s" % (target, type_name, key))
            chosen_links.append((target, link_gate))
        chosen_values = possible_values(model, values[at], inner, key)
        if chosen_values is None:
            print("not checked: the possible values of %s/%s, %s" % (type_name, key, values[at]))
            model.unchecked_values += 1
            chosen_values = []
        constraint, ignored = special_case(model, specials[at], key)
        ignore = ignore or ignored
        choices.append({
            "type": VALUE_TYPES[inner], "gate": gate, "links": chosen_links, "values": chosen_values,
            "constraint": constraint, "reference": references[at][0], "condition": references[at][1],
        })
    required = row["Required"]
    flags = []
    condition = 0
    if required == "TRUE":
        flags.append("Required")
    elif required != "FALSE":
        condition = model.expressions.compile(required, "Required", key)
    if row["Inheritable"] == "TRUE":
        flags.append("Inheritable")
    if key == "*":
        flags.append("Wildcard")
    elif key.endswith("*"):
        flags.append("Repeat")
    since, extension = since_version(row["SinceVersion"])
    if extension:
        flags.append("Extension")
    return {
        "name": key, "choices": choices, "required": condition, "ignore": ignore,
        "default": default_value(model, row["DefaultValue"], basic_types, key), "flags": flags, "since": since,
        "deprecated": version(row["DeprecatedIn"]) if row["DeprecatedIn"] else 0,
    }


def gate_text(gate):
    since, before, deprecated, _ = gate
    return "{%d, %d, %d}" % (since, before, deprecated)


def flags_text(prefix, flags):
    return " | ".join("%s%s" % (prefix, flag) for flag in flags) or "0"


def main():
    rows_by_type = read_types()
    correct(rows_by_type, CORRECTIONS)
    names = list(rows_by_type)
    model = Model()
    type_rows = []
    for name in names:
        model.string(name)
    for name in names:
        rows = rows_by_type[name]
        array = is_array(name, rows)
        keys = [add_key(model, name, row, names) for row in rows]
        wildcard = [key for key in keys if key["name"] == "*"]
        fixed = [key for key in keys if key["name"] != "*"]
        if not array:
            fixed.sort(key=lambda key: key["name"].encode("utf-8"))
        ordered = fixed + wildcard
        if len(ordered) > 255:
            fail("%s has %d keys" % (name, len(ordered)))
        flags = (["Array"] if array else []) + (["Wildcard"] if wildcard else [])
        type_rows.append((name, len(model.keys), len(ordered), flags))
        for key in ordered:
            choice_rows = []
            for choice in key["choices"]:
                link_rows = ["{%s, %s}" % (enum_name(target), gate_text(gate)) for target, gate in choice["links"]]
                value_rows = ["{%d, %d, %s, PdfModelValueKind_%s}" % (value, condition, gate_text(gate), kind)
                              for value, condition, gate, kind in choice["values"]]
                if len(link_rows) > 255 or len(value_rows) > 255:
                    fail("%s/%s has too many links or values" % (name, key["name"]))
                choice_rows.append("{%d, %d, %d, %d, %d, %d, PdfModelValueType_%s, PdfModelReference_%s, %s}" % (
                    model.shared(model.link_lists, model.links, link_rows),
                    model.shared(model.value_lists, model.values, value_rows), choice["condition"],
                    choice["constraint"], len(link_rows), len(value_rows), choice["type"], choice["reference"],
                    gate_text(choice["gate"])))
            model.key_names.append("%s/%s" % (name, key["name"]))
            model.keys.append("{%d, %d, %d, %d, %d, %d, %s, %d, %d}" % (
                model.string(key["name"]), model.shared(model.choice_lists, model.choices, choice_rows),
                key["required"], key["ignore"], key["default"], len(choice_rows),
                flags_text("PdfModelKeyFlag_", key["flags"]), key["since"], key["deprecated"]))
    for table_name, rows in (("keys", model.keys), ("choices", model.choices), ("links", model.links),
                             ("values", model.values), ("expressions", model.expressions.nodes),
                             ("strings", model.strings)):
        if len(rows) > 0xFFFF:
            fail("%d %s do not fit 16 bits" % (len(rows), table_name))

    generated = banner(__file__, "the Arlington PDF Model", URL + "/tree/main/tsv/latest")
    source = os.path.join(ROOT, "lib/pdf/src")
    header = [generated, '\n#pragma once\n\n#include "pr/base.h"\n\n#include "pdf/src/pdf_model.h"\n',
              "\nPR_ASSUME_NONNULL_BEGIN\n\nnamespace pr_impl {\n",
              "\n// The object types of the model, each named for its file of the model, in the order of their names.\n",
              "enum : PdfType {\n"]
    header += ["    %s,\n" % enum_name(name) for name in names]
    header += ["    PdfType_Count,\n};\n",
               "\n// The model's types, by PdfType, and the keys, choices, links, possible values and expression nodes "
               "that they\n// index.\n",
               "extern const PdfModelType kPdfModelTypes[PdfType_Count];\n",
               "extern const PdfModelKey kPdfModelKeys[%d];\n" % len(model.keys),
               "extern const PdfModelChoice kPdfModelChoices[%d];\n" % len(model.choices),
               "extern const PdfModelLink kPdfModelLinks[%d];\n" % max(1, len(model.links)),
               "extern const PdfModelValue kPdfModelValues[%d];\n" % max(1, len(model.values)),
               "extern const PdfModelNode kPdfModelNodes[%d];\n" % len(model.expressions.nodes),
               "\n// The numbers of the expressions, by their index.\n",
               "extern const double kPdfModelNumbers[%d];\n" % max(1, len(model.numbers)),
               "\n// The model's strings, end to end, and where each starts, by PdfModelString, with one more entry "
               "for the end of\n// the last.\n",
               "extern const char kPdfModelText[];\n",
               "extern const uint32_t kPdfModelStringStarts[%d];\n" % (len(model.strings) + 1),
               "\n} // namespace pr_impl\n\nPR_ASSUME_NONNULL_END\n"]
    write(os.path.join(source, "pdf_model_data.h"), header)

    # Every string is interned by now, since the text below is final.
    model.frozen = True
    text = "".join(model.strings)
    starts = []
    at = 0
    for string in model.strings:
        starts.append(at)
        at += len(string.encode("utf-8"))
    starts.append(at)
    text_lines = []
    line = ""
    for string in model.strings:
        piece = c_string(string)
        if string == "":
            continue
        if len(line) + len(piece) > 100:
            text_lines.append("    %s\n" % line)
            line = ""
        line += piece if line == "" else " " + piece
    if line:
        text_lines.append("    %s\n" % line)
    if not text:
        text_lines.append('    ""\n')
    node_rows = ["{PdfModelOp_%s, 0, %d, %d}" % node for node in model.expressions.nodes]
    body = [generated, '\n#include "pdf/src/pdf_model_data.h"\n',
            "\nnamespace pr_impl {\n",
            table("const PdfModelType kPdfModelTypes[PdfType_Count]",
                  ["{%d, %d, %d, %s}" % (model.string(name), first, count, flags_text("PdfModelTypeFlag_", flags))
                   for name, first, count, flags in type_rows],
                  comments=names),
            "\nconst PdfModelKey kPdfModelKeys[%d] = {\n" % len(model.keys),
            "".join("    %s,  // %s\n" % row for row in zip(model.keys, model.key_names)), "};\n",
            table("const PdfModelChoice kPdfModelChoices[%d]" % len(model.choices), model.choices),
            table("const PdfModelLink kPdfModelLinks[%d]" % max(1, len(model.links)), model.links or ["{}"]),
            table("const PdfModelValue kPdfModelValues[%d]" % max(1, len(model.values)), model.values or ["{}"]),
            table("const PdfModelNode kPdfModelNodes[%d]" % len(node_rows), node_rows, per_line=3),
            table("const double kPdfModelNumbers[%d]" % max(1, len(model.numbers)),
                  [repr(n) for n in model.numbers] or ["0"], per_line=10),
            "\nconst char kPdfModelText[] =\n"] + text_lines + [";\n",
            table("const uint32_t kPdfModelStringStarts[%d]" % len(starts), starts, per_line=12),
            "\n} // namespace pr_impl\n"]
    write(os.path.join(source, "pdf_model_data.cpp"), body)
    print("%d types, %d keys, %d choices, %d links, %d values, %d expression nodes, %d strings; %d lists of possible "
          "values not checked; unknown predicates: %s" % (
              len(names), len(model.keys), len(model.choices), len(model.links), len(model.values),
              len(model.expressions.nodes), len(model.strings), model.unchecked_values,
              ", ".join("%s %d" % item for item in sorted(model.expressions.unknown.items()))))


if __name__ == "__main__":
    main()
