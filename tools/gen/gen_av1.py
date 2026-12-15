#!/usr/bin/env python3
"""Generates the AV1 decoder's constants, enumerations and tables from the markdown source of the AV1 Bitstream &
Decoding Process Specification: the constants of section 3, the named values of the syntax elements and variables that
section 6 enumerates, and every constant table of sections 5 to 9 that decoding a frame without inter prediction reads.
Each table's values are checked against the extents that the specification declares for it, and each symbolic value
against the names that the specification defines."""

import os
import re

from tools.gen.gen_common import ROOT, banner, namespaced, write

SPEC = os.path.join(ROOT, "third_party", "av1-spec")
SPEC_URL = "https://github.com/AOMediaCodec/av1-spec"
OUT = os.path.join(ROOT, "lib", "av1", "src")
PUBLIC_HEADER = os.path.join(ROOT, "lib", "av1", "include", "pr", "av1.h")

# The constants of section 3 that the public header defines, as kPrAv1<CamelCase>, for the syntax that it holds. The
# generated code names them so, and the generator checks the header's values against the specification's.
PUBLIC_CONSTANTS = {
    "REFS_PER_FRAME", "NUM_REF_FRAMES", "TOTAL_REFS_PER_FRAME", "PRIMARY_REF_NONE", "MAX_SEGMENTS", "SEG_LVL_MAX",
    "MAX_TILE_COLS", "MAX_TILE_ROWS", "SELECT_SCREEN_CONTENT_TOOLS", "SELECT_INTEGER_MV", "WARPEDMODEL_PREC_BITS",
    "SUPERRES_NUM",
}

# The specification's markdown files, each with the number of the section that it holds.
FILES = (("03.symbols.md", 3), ("06.bitstream.syntax.md", 5), ("07.bitstream.semantics.md", 6),
         ("08.decoding.process.md", 7), ("09.parsing.process.md", 8), ("10.additional.tables.md", 9))

# The enumerations: each type's name, its comment, and where its values come from. A value comes from the rows of the
# tables whose first header cell is one of `tables`, with its name in the column headed "Name of ..." and its value in
# `column`, or the first column. A name loses `prefix` and `suffix` and becomes the member <type>_<CamelCase>. `symbols`
# adds constants of section 3 that belong to the enumeration. An enumeration that is `public` is the public header's
# Pr<type>, whose members the generator checks against the specification's.
ENUMS = (
    dict(type="Av1ObuType", tables=("obu_type",), prefix="OBU_",
         comment="The types of OBU."),
    dict(type="Av1ColorPrimaries", tables=("color_primaries",), prefix="CP_",
         comment="The color primaries of Rec. ITU-T H.273 that the specification names."),
    dict(type="Av1TransferCharacteristics", tables=("transfer_characteristics",), prefix="TC_",
         comment="The transfer characteristics of Rec. ITU-T H.273 that the specification names."),
    dict(type="Av1MatrixCoefficients", tables=("matrix_coefficients",), prefix="MC_",
         comment="The matrix coefficients of Rec. ITU-T H.273 that the specification names."),
    dict(type="Av1ChromaSamplePosition", tables=("chroma_sample_position",), prefix="CSP_",
         comment="The positions of subsampled chroma samples."),
    dict(type="Av1FrameType", public=True, tables=("frame_type",), suffix="_FRAME",
         comment="The types of frame."),
    dict(type="Av1InterpFilter", public=True, tables=("interpolation_filter",),
         comment="The filters of inter prediction, which a block copied within its frame uses too."),
    dict(type="Av1TxMode", public=True, tables=("TxMode",), prefix="TX_MODE_",
         comment="How a frame chooses the sizes of its transforms."),
    dict(type="Av1Partition", tables=("partition",), prefix="PARTITION_",
         comment="The ways that a block divides."),
    dict(type="Av1BlockSize", tables=("subSize",), prefix="BLOCK_", symbols=("BLOCK_INVALID",),
         comment="The sizes of block, width by height in samples, and the marker of a partition that is "
                 "not allowed."),
    dict(type="Av1PredictionMode", tables=("intra_frame_y_mode", "uv_mode"), suffix="_PRED",
         comment="The modes of intra prediction, and chroma's prediction from luma."),
    dict(type="Av1TxSize", tables=("TxSize",), prefix="TX_",
         comment="The sizes of transform, width by height in samples."),
    dict(type="Av1FilterIntraMode", tables=("filter_intra_mode",), prefix="FILTER_", suffix="_PRED",
         comment="The modes of recursive intra prediction."),
    dict(type="Av1RefFrame", public=True, tables=("RefFrame[ 0 ]", "RefFrame[ 1 ]"), suffix="_FRAME",
         comment="The frames that a block predicts from: none, its own frame, or a reference."),
    dict(type="Av1RestorationType", public=True, tables=("lr_type",), column=1, prefix="RESTORE_",
         comment="The types of loop restoration."),
    dict(type="Av1MvJoint", tables=("mv_joint",), prefix="MV_JOINT_",
         comment="The components of a motion vector difference that are not zero."),
    dict(type="Av1MvClass", tables=("mv_class",), prefix="MV_CLASS_",
         comment="The classes of motion vector difference."),
    dict(type="Av1CflSign", tables=("signU",), prefix="CFL_SIGN_",
         comment="The signs of the scale of chroma's prediction from luma."),
    dict(type="Av1TxSet", tables=("is_inter",), column=1, prefix="TX_SET_",
         comment="The sets of transform types that a block chooses from."),
    dict(type="Av1TxType", symbols=("DCT_DCT", "ADST_DCT", "DCT_ADST", "ADST_ADST", "FLIPADST_DCT", "DCT_FLIPADST",
                                    "FLIPADST_FLIPADST", "ADST_FLIPADST", "FLIPADST_ADST", "IDTX", "V_DCT", "H_DCT",
                                    "V_ADST", "H_ADST", "V_FLIPADST", "H_FLIPADST"),
         comment="The types of 2D transform, as the vertical then the horizontal 1D transform."),
    dict(type="Av1Warp", public=True, symbols=("IDENTITY", "TRANSLATION", "ROTZOOM", "AFFINE"),
         comment="The types of warp of global motion and of warped motion."),
    dict(type="Av1TxClass", symbols=("TX_CLASS_2D", "TX_CLASS_HORIZ", "TX_CLASS_VERT"), prefix="TX_CLASS_",
         comment="The classes of transform type, by the directions that they transform."),
)

# The tables that the decoder reads with constant indices in its inner loops, which the header defines, so that a
# compiler folds their entries into the code that reads them in every build, whether or not it optimizes across files.
INLINE = {"Cos128_Lookup", "Mag_Ref_Offset_With_Tx_Class", "Sig_Ref_Diff_Offset"}

# The tables that only inter prediction reads, which a decoder of intra frames leaves out. A block that intra block copy
# predicts is an inter block of an intra frame, so the tables of motion vectors and of inter transform types stay, and
# so do those that the headers of inter frames read: Ref_Frame_List for their references, and Div_Lut for the validity
# of their global motion.
INTER_ONLY = {
    "Compound_Mode_Ctx_Map", "Div_Mult", "Obmc_Mask_2", "Obmc_Mask_4", "Obmc_Mask_8",
    "Obmc_Mask_16", "Obmc_Mask_32", "Wedge_Master_Oblique_Odd", "Wedge_Master_Oblique_Even", "Wedge_Master_Vertical",
    "Wedge_Codebook", "Ii_Weights_1d", "Quant_Dist_Weight", "Quant_Dist_Lookup", "Warped_Filters", "Wedge_Bits",
    "Default_Y_Mode_Cdf", "Default_Segment_Id_Predicted_Cdf", "Default_New_Mv_Cdf", "Default_Zero_Mv_Cdf",
    "Default_Ref_Mv_Cdf", "Default_Drl_Mode_Cdf", "Default_Is_Inter_Cdf", "Default_Comp_Mode_Cdf",
    "Default_Skip_Mode_Cdf", "Default_Comp_Ref_Cdf", "Default_Comp_Bwd_Ref_Cdf", "Default_Single_Ref_Cdf",
    "Default_Compound_Mode_Cdf", "Default_Interp_Filter_Cdf", "Default_Motion_Mode_Cdf", "Default_Compound_Idx_Cdf",
    "Default_Comp_Group_Idx_Cdf", "Default_Compound_Type_Cdf", "Default_Inter_Intra_Cdf",
    "Default_Inter_Intra_Mode_Cdf", "Default_Wedge_Index_Cdf", "Default_Wedge_Inter_Intra_Cdf", "Default_Use_Obmc_Cdf",
    "Default_Comp_Ref_Type_Cdf", "Default_Uni_Comp_Ref_Cdf",
}

# The tables that the specification defines in prose from another table: each is `factor` times its source.
DERIVED = (("Block_Width", "Num_4x4_Blocks_Wide", 4), ("Block_Height", "Num_4x4_Blocks_High", 4))

# The corrections that the specification's source needs, as (file, text, corrected text). Each text must appear once.
ERRATA = (
    # Split_Tx_Size lacks the comma after its 13th value.
    ("10.additional.tables.md", "  TX_32X32\n  TX_4X8,", "  TX_32X32,\n  TX_4X8,"),
)

# The C names of the tables whose names would be those of constants: the specification's Max_Tx_Depth is a table by
# block size, and its MAX_TX_DEPTH a constant.
RENAMES = {"Max_Tx_Depth": "kAv1BlockMaxTxDepth"}

# A table's declaration: its name and its extents, which are C expressions of the specification's constants.
DECLARATION = re.compile(r"^\s*([A-Z][A-Za-z0-9]*(?:_[A-Za-z0-9]+)*)\s*((?:\[[^\]\n]*\]\s*)+)=", re.M)
IDENTIFIER = re.compile(r"\b[A-Za-z_][A-Za-z0-9_]*\b")
# A name that the specification defines as a value: upper case words.
VALUE_NAME = re.compile(r"[A-Z][A-Z0-9_]*(?![a-z])")


def fail(message):
    raise SystemExit("gen_av1: " + message)


def read(name):
    with open(os.path.join(SPEC, name), encoding="utf-8") as f:
        text = f.read()
    for file, wrong, right in ERRATA:
        if file == name:
            if text.count(wrong) != 1:
                fail("the erratum %r is not in %s once" % (wrong, name))
            text = text.replace(wrong, right)
    return text


def sections(text, number):
    """Returns the number of the section that holds each line of `text`, a file that holds section `number`, from its
    headings: ## opens the section, ### the next level, and so on. A line inside a code fence is not a heading."""
    numbers = []
    counts = []
    fenced = False
    for line in text.split("\n"):
        if line.strip().startswith("~~~"):
            fenced = not fenced
        heading = re.match(r"^(#{2,6}) ", line)
        if heading is not None and not fenced:
            depth = len(heading.group(1)) - 2
            counts = counts[:depth + 1] + [0] * (depth + 1 - len(counts))
            if depth > 0:
                counts[depth] += 1
        numbers.append(".".join([str(number)] + [str(c) for c in counts[1:]]))
    return numbers


def cells(line):
    parts = [part.strip() for part in line.strip().strip("|").split("|")]
    return [part.replace("\\", "") for part in parts]


def markdown_tables(text, first):
    """Returns the line and the rows of each markdown table whose first header cell is `first`, with the header
    first."""
    lines = text.split("\n")
    found = []
    for i, line in enumerate(lines[:-1]):
        if not line.startswith("|") or cells(line)[0] != first or "-" not in lines[i + 1]:
            continue
        rows = [cells(line)]
        for row in lines[i + 2:]:
            if not row.startswith("|"):
                break
            rows.append(cells(row))
        found.append((i, rows))
    if not found:
        fail("no table headed %s" % first)
    return found


def evaluate(expression, values):
    """Returns the value of a C integer expression over the specification's names."""
    code = IDENTIFIER.sub(lambda m: str(values[m.group(0)]) if m.group(0) in values else m.group(0), expression)
    if IDENTIFIER.search(code):
        fail("%s names something that is not a value" % expression)
    return int(eval(code.replace("/", "//"), {"__builtins__": {}}))


def symbols(text):
    """Returns the constants of section 3 as (name, value, description), in order."""
    out = []
    values = {}
    for line in text.split("\n"):
        match = re.match(r"^\|\s*`([A-Z0-9_]+)`\s*\|([^|]*)\|\s*(.*)$", line)
        if match is None:
            continue
        name, expression, description = match.group(1), match.group(2).replace("\\", "").strip(), match.group(3)
        value = evaluate(expression, values)
        if name in values:
            if values[name] != value:
                fail("%s is defined twice, as %d and %d" % (name, values[name], value))
            continue
        values[name] = value
        out.append((name, value, description.strip().rstrip(".")))
    return out


def camel(words):
    """Returns the CamelCase of an upper case name: SMOOTH_V as SmoothV and 4X4 as 4x4."""
    return "".join(word[:1].upper() + word[1:].lower() for word in words.split("_") if word)


def constant_name(name):
    return ("kPrAv1" if name in PUBLIC_CONSTANTS else "kAv1") + camel(name)


def enum_type(spec):
    return "Pr" + spec["type"] if spec.get("public") else spec["type"]


def check_public(constants, groups):
    """Checks that the public header defines each public constant and enumeration member with the specification's
    value."""
    with open(PUBLIC_HEADER) as f:
        header = f.read()
    defined = {name: int(value) for name, value in re.findall(r"\b((?:kPrAv1|PrAv1)\w+)\s*=\s*(-?\d+)", header)}
    expected = {constant_name(name): value for name, value, _ in constants if name in PUBLIC_CONSTANTS}
    for spec, members, _ in groups:
        if spec.get("public"):
            expected.update({c: value for _, c, value in members})
    for name, value in sorted(expected.items()):
        if defined.get(name) != value:
            fail("%s defines %s as %s, and the specification as %d" % (PUBLIC_HEADER, name, defined.get(name), value))


def table_name(name):
    return RENAMES.get(name, "kAv1" + "".join(part[:1].upper() + part[1:] for part in name.split("_")))


def enums(texts, numbers, constants):
    """Returns each enumeration as (spec, members, section), where members are (spec name, C name, value) in order of
    value, and the section is the one that defines the first of its tables."""
    out = []
    for spec in ENUMS:
        members = {}
        section = "3"

        def add(name, value):
            if name in members and members[name][1] != value:
                fail("%s is %d and %d" % (name, members[name][1], value))
            stem = name
            if spec.get("prefix") and stem.startswith(spec["prefix"]):
                stem = stem[len(spec["prefix"]):]
            if spec.get("suffix") and stem.endswith(spec["suffix"]):
                stem = stem[:-len(spec["suffix"])]
            members[name] = ("%s_%s" % (enum_type(spec), camel(stem)), value)

        for first in spec.get("tables", ()):
            for line, rows in markdown_tables(texts[2], first):
                if first == spec["tables"][0]:
                    section = numbers[2][line]
                header = rows[0]
                named = [i for i, cell in enumerate(header) if cell.startswith("Name of")]
                if len(named) != 1:
                    fail("the table headed %s has %d name columns" % (first, len(named)))
                column = spec.get("column", 0)
                for row in rows[1:]:
                    if len(row) <= max(named[0], column):
                        continue
                    name = VALUE_NAME.match(row[named[0]])
                    if name is None or not re.fullmatch(r"-?\d+", row[column]):
                        continue
                    add(name.group(0), int(row[column]))
        for name in spec.get("symbols", ()):
            add(name, constants[name])
        if not members:
            fail("%s has no members" % spec["type"])
        ordered = sorted(members.items(), key=lambda item: (item[1][1], list(members).index(item[0])))
        out.append((spec, [(name, c, value) for name, (c, value) in ordered], section))
    return out


def parse_values(body):
    """Returns the nested lists of a table's brace-enclosed values, each value a string."""
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
    body = re.sub(r"//[^\n]*", "", body)
    tokens = re.findall(r"[{}]|[^{},]+|,", body)
    stack = [[]]
    for token in tokens:
        token = token.strip()
        if token == "{":
            stack.append([])
        elif token == "}":
            done = stack.pop()
            stack[-1].append(done)
        elif token and token != ",":
            stack[-1].append(" ".join(token.split()))
    if len(stack) != 1 or len(stack[0]) != 1:
        fail("unbalanced braces in %s" % body[:80])
    return stack[0][0]


def flatten(values):
    out = []
    for value in values:
        if isinstance(value, list):
            out += flatten(value)
        else:
            out.append(value)
    return out


def check_shape(name, values, extents):
    """Checks the nesting of `values` against `extents`. A table may nest fewer levels than it has extents, such as a
    matrix written as one list, and then only its count is checked."""
    def depth(v):
        return 1 + max((depth(x) for x in v if isinstance(x, list)), default=0)

    def shaped(v, dims):
        if len(v) != dims[0]:
            return False
        if len(dims) == 1:
            return all(not isinstance(x, list) for x in v)
        return all(isinstance(x, list) and shaped(x, dims[1:]) for x in v)

    total = 1
    for extent in extents:
        total *= extent
    if depth(values) == len(extents):
        if not shaped(values, extents):
            fail("%s does not have the extents %s" % (name, extents))
    elif len(flatten(values)) != total:
        fail("%s has %d values, not %d" % (name, len(flatten(values)), total))


def tables(texts, numbers, values, names):
    """Returns each table that the decoder reads as (spec name, extent expressions, extents, flat values, section),
    in the specification's order."""
    out = []
    seen = set()
    for index, text in enumerate(texts):
        for match in DECLARATION.finditer(text):
            # A declaration is a table's if braces follow its `=`. Otherwise it assigns an element of a variable.
            name = match.group(1)
            start = text.find("{", match.end())
            if start < 0 or text[match.end():start].strip() or name in INTER_ONLY:
                continue
            if name in seen:
                fail("%s is defined twice" % name)
            seen.add(name)
            expressions = [e.strip() for e in re.findall(r"\[([^\]]*)\]", match.group(2))]
            extents = [evaluate(e, values) for e in expressions]
            depth = 0
            for end in range(start, len(text)):
                depth += {"{": 1, "}": -1}.get(text[end], 0)
                if depth == 0:
                    break
            nested = parse_values(text[start:end + 1])
            check_shape(name, nested, extents)
            flat = flatten(nested)
            for value in flat:
                for identifier in IDENTIFIER.findall(value):
                    if identifier not in names:
                        fail("%s has the value %s, which is not a name of the specification" % (name, identifier))
            line = text.count("\n", 0, match.start(1))
            out.append((name, expressions, extents, flat, numbers[index][line]))
    return out


def element_type(numbers):
    low, high = min(numbers), max(numbers)
    for bits in (8, 16, 32):
        if low >= 0 and high < 1 << bits:
            return "uint%d_t" % bits
        if low >= -(1 << (bits - 1)) and high < 1 << (bits - 1):
            return "int%d_t" % bits
    fail("a value does not fit 32 bits")


def c_expression(expression, names):
    return IDENTIFIER.sub(lambda m: names.get(m.group(0), m.group(0)), expression)


def definition(declaration, values, extents):
    """Returns the definition of a table, with its innermost lists wrapped to the line limit."""
    out = ["\n%s = {\n" % declaration]

    def emit(flat, dims, indent):
        if len(dims) == 1:
            lines = []
            line = ""
            for value in flat:
                item = value + ", "
                if len(indent) + 4 + len(line) + len(item) > 116:
                    lines.append(line.rstrip())
                    line = ""
                line += item
            lines.append(line.rstrip())
            if len(lines) == 1 and len(indent) + len(lines[0]) + 3 <= 118:
                out.append("%s{%s},\n" % (indent, lines[0].rstrip(",")))
                return
            out.append("%s{\n" % indent)
            out.extend("%s    %s\n" % (indent, text) for text in lines)
            out.append("%s},\n" % indent)
            return
        out.append("%s{\n" % indent)
        step = len(flat) // dims[0]
        for i in range(dims[0]):
            emit(flat[i * step:(i + 1) * step], dims[1:], indent + "    ")
        out.append("%s},\n" % indent)

    if len(extents) == 1:
        line = ""
        for value in values:
            item = value + ", "
            if len(line) + len(item) > 112:
                out.append("    " + line.rstrip() + "\n")
                line = ""
            line += item
        out.append("    " + line.rstrip() + "\n")
    else:
        step = len(values) // extents[0]
        for i in range(extents[0]):
            emit(values[i * step:(i + 1) * step], extents[1:], "    ")
    out.append("};\n")
    return "".join(out)


def main():
    texts = [read(name) for name, _ in FILES]
    numbers = [sections(text, number) for text, (_, number) in zip(texts, FILES)]
    constants = symbols(texts[0])
    values = {name: value for name, value, _ in constants}
    groups = enums(texts, numbers, values)

    names = {}
    for spec, members, _ in groups:
        for name, c, value in members:
            names[name] = c
            values[name] = value
    claimed = {name for spec, _, _ in groups for name in spec.get("symbols", ())}
    for name, _, _ in constants:
        if name not in claimed:
            names[name] = constant_name(name)
    found = tables(texts[1:], numbers[1:], values, names)
    missing = INLINE - {name for name, *_ in found}
    if missing:
        fail("the inline tables %s are not tables of the specification" % ", ".join(sorted(missing)))
    for name, source, factor in DERIVED:
        base = next(t for t in found if t[0] == source)
        found.append((name, base[1], base[2], [str(factor * evaluate(v, values)) for v in base[3]], base[4]))

    check_public(constants, groups)
    taken = set(names.values())
    for name, *_ in found:
        if table_name(name) in taken:
            fail("the table %s and a constant are both %s" % (name, table_name(name)))
        taken.add(table_name(name))

    header_body = []
    for name, value, description in constants:
        if name in claimed or name in PUBLIC_CONSTANTS:
            continue
        header_body.append("\n// %s (AV1 3).\nconstexpr int32_t %s = %d;\n" % (description, constant_name(name), value))
    for spec, members, section in groups:
        if spec.get("public"):
            continue
        width = max(len(c) for _, c, _ in members)
        kind = "int8_t" if min(value for _, _, value in members) < 0 else "uint8_t"
        header_body.append("\n// %s (AV1 %s).\nenum {\n" % (spec["comment"][:-1], section))
        header_body += ["    %s = %d,\n" % (c.ljust(width), value) for _, c, value in members]
        header_body.append("};\ntypedef %s %s;\n" % (kind, spec["type"]))

    source_body = []
    for name, expressions, extents, flat, section in found:
        numeric = [evaluate(v, values) for v in flat]
        kind = element_type(numeric)
        if name.endswith("_Cdf"):
            kind = "uint16_t"
        dims = "".join("[%s]" % c_expression(e, names) for e in expressions)
        entries = [c_expression(v, names) for v in flat]
        if name in INLINE:
            declaration = "inline constexpr %s %s%s" % (kind, table_name(name), dims)
            header_body.append("\n// %s (AV1 %s).%s" % (name, section, definition(declaration, entries, extents)))
            continue
        declaration = "const %s %s%s" % (kind, table_name(name), dims)
        header_body.append("\n// %s (AV1 %s).\nextern %s;\n" % (name, section, declaration))
        source_body.append(definition(declaration, entries, extents))

    generated = banner(__file__, "the AV1 specification's source", SPEC_URL)
    header = namespaced([generated, "\n// The constants, enumerations and tables of AV1 decoding (AV1 3, 6 and 9), named",
                         " as the specification names them. Each table is the specification's table of the name that",
                         " its comment gives, and the section that defines it.\n",
                         '\n#pragma once\n\n#include "pr/av1.h"\n#include "pr/base.h"\n'], header_body)
    write(os.path.join(OUT, "av1_tables.h"), header)
    source = [generated, '\n#include "av1/src/av1_tables.h"\n', "\nnamespace pr_impl {\n"] + source_body + [
        "\n} // namespace pr_impl\n"]
    write(os.path.join(OUT, "av1_tables.cpp"), source)


if __name__ == "__main__":
    main()
