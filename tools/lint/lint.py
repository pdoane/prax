#!/usr/bin/env python3
"""Checks the conventions in docs/conventions.md that a compiler will not.

Every check corresponds to a rule in that file. It only reports, and never edits.

Usage: python3 -m tools.lint.lint
"""

import argparse
import ast
import codecs
import fnmatch
import functools
import glob
import io
import json
import multiprocessing
import os
import re
import subprocess
import sys
import tokenize
import urllib.parse

import tools
from tools.gen import generate
from tools.lint import modules
from tools.style import rewrap
from tools.style.includes import INCLUDE, INCLUDE_SECTIONS, include_section, include_sort_key, own_headers
from tools.style.layout import conditional_spans, layout, layout_problems
from tools.style.source import (LINE_LIMIT, LIST_ITEM, NON_CODE, RAW_STRING, SECTION_RULE, SPEC_LINE, SUBSECTION,
                                 blank, c_literals, comment_run_column, comment_words, is_generated, line_comments,
                                 line_of, long_lines, mask_non_code)
from tools.suite.prax import suite

ROOT = tools.ROOT


def posix(path):
    """Returns `path` with forward slashes, which the rules match paths with, whatever the platform separates them
    with."""
    return path.replace(os.sep, "/")


# Matches a function declaration or definition at namespace scope, capturing its name. It is deliberately narrow: it
# skips anything indented, so members, locals and initializers are ignored.
# A template's head is on a line of its own, so a line that starts with one is no signature, even where a parameter of
# the template is a pointer to a function.
SIGNATURE = re.compile(
    r"^(?!\s)(?!template\b)(?:static\s+|inline\s+|extern\s+|constexpr\s+)*"       # leading keywords
    r"(?:[\w:<>,*&\[\] ]+?[\s*&]+)"                                  # return type
    r"(\w+)\s*\([^;{]*\)\s*(?:const\s*)?(;|\{)",                     # name, args, and which
    re.M)


# The commands that fix the problems that a check finds, if a tool can fix them. The report names each with the files.
REWRAP = "./dev.sh rewrap"

LAYOUT = "./dev.sh layout"
INCLUDES = "./dev.sh includes"
SUITE_FIX = "./dev.sh author fix"


class Report:
    def __init__(self):
        self.problems = []
        self.fixes = {}     # by problem: the command that fixes it, for each problem that a tool can fix

    def add(self, path, line, rule, message, fix=None):
        """Records a problem. `fix` is the command that fixes it, given the problem's file, if a tool can fix it."""
        problem = (posix(os.path.relpath(path, ROOT)), line, rule, message)
        self.problems.append(problem)
        if fix:
            self.fixes[problem] = fix

    def print(self):
        for path, line, rule, message in sorted(self.problems):
            print("%s:%d: [%s] %s" % (path, line, rule, message))
        print("\n%d problems" % len(self.problems))
        commands = {}
        for (path, _, rule, _), fix in self.fixes.items():
            rules, paths = commands.setdefault(fix, (set(), set()))
            rules.add(rule)
            paths.add(path)
        for fix, (rules, paths) in sorted(commands.items()):
            # The suite's fix rewrites every page, so it takes no file arguments.
            files = "" if fix == SUITE_FIX else " " + " ".join(sorted(paths))
            print("fix %s with: %s%s" % (", ".join(sorted(rules)), fix, files))
        return 1 if self.problems else 0


# ----------------------------------------------------------------------------------------------------------------------
# Checks

def check_pragma_once(report, path, text):
    if "#pragma once" not in text:
        report.add(path, 1, "pragma-once", "header has no #pragma once")


def check_nullability_region(report, path, text):
    """A header wraps what it declares in an assume-nonnull region, outside the scope that it declares into. Clang's
    -Wnullability-completeness warns only once a file annotates something, so nothing else checks a header that omits
    the region."""
    if not declares_anything(text):
        return

    begin = text.find("PR_ASSUME_NONNULL_BEGIN")
    end = text.rfind("PR_ASSUME_NONNULL_END")
    if begin < 0 or end < 0:
        report.add(path, 1, "nullability", "header declares nothing in an assume-nonnull region")
        return

    for scope in ('extern "C" {', "namespace pr_impl {", "namespace pr {"):
        opened = text.find(scope)
        if opened < 0:
            continue
        if begin > opened:
            report.add(path, line_of(text, begin), "nullability",
                       "assume-nonnull begins inside %s, not around it" % scope.rstrip(" {"))
        closed = text.rfind("}", 0, text.rfind("PR_ASSUME_NONNULL_END"))
        if end < closed:
            report.add(path, line_of(text, end), "nullability",
                       "assume-nonnull ends before the end of %s" % scope.rstrip(" {"))
        break


def check_public_includes(report, path, text):
    """A public header never includes an implementation header."""
    for match in re.finditer(r'#include "([^"]+)"', text):
        included = match.group(1)
        if "/src/" in included:
            report.add(path, line_of(text, match.start()), "public-include",
                       "public header includes the implementation header %s" % included)


def declares_anything(text):
    """Returns true if a file has code, not just preprocessor lines. A header of only macros has no names to put in a
    namespace. A preprocessor line continues onto the next while it ends in a backslash."""
    directive = False
    for line in text.split("\n"):
        line = line.strip()
        continued = directive
        directive = (continued or line.startswith("#")) and line.endswith("\\")
        if continued or not line or line.startswith(("#", "//", "/*", "*")):
            continue
        return True
    return False


def namespace_spans(code, name):
    """Returns the spans of code inside each `namespace <name> {` block."""
    spans = []
    for match in re.finditer(r"^namespace %s \{" % name, code, re.M):
        depth = 0
        for brace in re.finditer(r"\{|\}", code[match.end() - 1:]):
            depth += 1 if brace.group(0) == "{" else -1
            if depth == 0:
                spans.append((match.end(), match.end() - 1 + brace.start()))
                break
    return spans


def check_namespace(report, path, text, implements_public, name):
    """Implementation lives in pr_impl, and the C++ API in pr. The C API is in neither. A public header declares names
    with C linkage, and the source that implements it defines them at global scope, beside a pr_impl block for any
    internal functions that it also defines. A header that holds only C opaque types declares nothing internal. `name`
    is the namespace of the file: pr for a header of the C++ API and the source that implements it, and pr_impl for the
    rest."""
    internal = "\n".join(line for line in text.split("\n")
                         if not OPAQUE_TYPE.match(line.strip()) and not line.startswith("PR_ASSUME_NONNULL_"))
    if not declares_anything(internal):
        return
    public = is_public(path) or implements_public
    code = mask_non_code(text)
    spans = namespace_spans(code, "pr_impl")
    if public:
        for match in SIGNATURE.finditer(code):
            if re.match(r"pr[A-Z]", match.group(1)) and any(a <= match.start() < b for a, b in spans):
                report.add(path, line_of(text, match.start()), "namespace",
                           "public API %s is inside pr_impl" % match.group(1))
        return
    if not namespace_spans(code, name):
        report.add(path, 1, "namespace", "file is not inside %s" % name)
    other = "pr_impl" if name == "pr" else "pr"
    for match in re.finditer(r"^namespace %s \{" % other, code, re.M):
        report.add(path, line_of(text, match.start()), "namespace",
                   "the C++ API is in pr and its implementation in pr_impl; this file's namespace is %s" % name)


QUALIFIED = re.compile(r"(?<![\w:])(?:::)?(?:pr(?:_impl)?|harness)::")

# Matches a C opaque type: the public handle, at global scope, derived from the internal type that it names.
OPAQUE_TYPE = re.compile(r"^struct Pr\w+ : (?:pr_impl::)?\w+ \{\};$")


# The head of an explicit specialization.
EXPLICIT_SPECIALIZATION = re.compile(r"\btemplate\s*<\s*>")


def specialization_lines(code):
    """Returns the numbers of the lines of masked `code` that are within an explicit specialization: from its
    `template <>` to the brace that closes its body, or to the semicolon that ends a specialization with none."""
    lines = set()
    for match in EXPLICIT_SPECIALIZATION.finditer(code):
        depth = 0
        end = len(code)
        for at in range(match.end(), len(code)):
            character = code[at]
            if character == "{":
                depth += 1
            elif character == "}":
                depth -= 1
                if depth == 0:
                    end = at
                    break
            elif character == ";" and depth == 0:
                end = at
                break
        lines.update(range(line_of(code, match.start()), line_of(code, end) + 1))
    return lines


def check_qualified(report, path, text):
    """Only a macro spells out `pr::`, `pr_impl::` or `harness::`, because it expands in its caller's scope. Code
    imports the namespace with a using-directive: `using namespace pr;` in an application, `using namespace pr_impl;`
    in the library, and `using namespace harness;` in a test or a tool. A header names the base of each C opaque type
    that it declares. An explicit specialization of another library's template names the pr types that it is for with
    `pr::`, since it is written in that library's namespace."""
    masked = mask_non_code(text)
    code = masked.split("\n")
    raw = text.split("\n")
    specializing = specialization_lines(masked)
    in_macro = False
    for index, line in enumerate(code):
        macro = in_macro or line.lstrip().startswith("#")
        in_macro = macro and raw[index].rstrip().endswith("\\")
        if macro or not QUALIFIED.search(line):
            continue
        if path.endswith(".h") and OPAQUE_TYPE.match(line):
            continue
        if index + 1 in specializing and all(m.group(0).lstrip(":") == "pr::" for m in QUALIFIED.finditer(line)):
            continue
        report.add(path, index + 1, "qualified",
                   "%s outside a macro; take the namespace with a using-directive"
                   % QUALIFIED.search(line).group(0).lstrip(":"))


def check_using_directives(report, path, text):
    """The using-directives of one scope are one block, without blank lines between them, sorted by namespace, so that
    a reader finds what the scope takes in one place."""
    lines = text.split("\n")
    previous = None         # the namespace of the directive on the line before, or of the one before a blank line
    blank = False
    for index, line in enumerate(lines):
        match = re.match(r"^(\s*)using namespace (\w+);$", line)
        if match is None:
            if line.strip() == "" and previous is not None and not blank:
                blank = True
            else:
                previous = None
                blank = False
            continue
        name = (match.group(1), match.group(2))
        if previous is not None and previous[0] == name[0]:
            if blank:
                report.add(path, index + 1, "using-block",
                           "using namespace %s; is apart from the directives above it; they are one block"
                           % name[1])
            elif name[1] < previous[1]:
                report.add(path, index + 1, "using-block",
                           "using namespace %s; comes before using namespace %s;" % (name[1], previous[1]))
        previous = name
        blank = False


def check_application_namespace(report, path, text):
    """An application uses the C++ API, namespace pr, and never the implementation's namespace, pr_impl, which only
    the library's own code names."""
    for match in re.finditer(r"\bpr_impl\b", mask_non_code(text)):
        report.add(path, line_of(text, match.start()), "application-namespace",
                   "an application uses namespace pr, not the implementation's pr_impl")


# The harness's sources that include doctest itself: the header that every test includes in its place, and the source
# that defines doctest's implementation.
DOCTEST_OWNERS = ("tools/harness/test.h", "tools/harness/test_main.cpp")

DOCTEST_INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*"doctest/doctest\.h"', re.M)


def check_test_include(report, path, text):
    """A test includes doctest through tools/harness/test.h, which teaches doctest to print core's text and bytes, so
    that a failed check shows the values it compared."""
    if os.path.relpath(path, ROOT).replace(os.sep, "/") in DOCTEST_OWNERS:
        return
    for match in DOCTEST_INCLUDE.finditer(text):
        report.add(path, line_of(text, match.start()), "test-include",
                   'include "tools/harness/test.h", which prints core\'s types in failed checks, not doctest itself')


def check_test_cases(report, path, text):
    """A test case is at global scope, after the pr_impl block that holds the file's helpers, so that no test case
    sits in the anonymous namespace or in pr_impl."""
    code = mask_non_code(text)
    braces = list(re.finditer(r"\{|\}", code))
    for match in re.finditer(r"^[ \t]*TEST_CASE\b", code, re.M):
        depth = 0
        for brace in braces:
            if brace.start() >= match.start():
                break
            depth += 1 if brace.group(0) == "{" else -1
        if depth != 0:
            report.add(path, line_of(text, match.start()), "test-case",
                       "TEST_CASE inside a namespace or block; test cases go at global scope after pr_impl")


def check_global_definitions(report, path, text):
    """A source's functions are file-local, in its anonymous namespace; internal, in pr_impl; or the public C API that
    it implements, at global scope, or what a platform calls by its name, as main and JNI_OnLoad. Anything else at
    global scope would reach the linker with no prefix or namespace."""
    code = mask_non_code(text)
    braces = list(re.finditer(r"\{|\}", code))
    for match in SIGNATURE.finditer(code):
        name = match.group(1)
        if match.group(2) != "{" or name.startswith(("pr", "js")) or name in ("main", "JNI_OnLoad"):
            continue
        depth = 0
        for brace in braces:
            if brace.start() >= match.start():
                break
            depth += 1 if brace.group(0) == "{" else -1
        if depth != 0:
            continue
        report.add(path, line_of(text, match.start()), "global",
                   "%s is defined at global scope; it belongs in pr_impl or the anonymous "
                   "namespace" % name)


def check_namespace_layout(report, path, text, name):
    """A source has one block of its namespace, `name`, that holds everything but the C API, with its anonymous
    namespace nested inside it. After the block come a using-directive and the public C definitions. The directive is
    present exactly when definitions follow, so that they read without a qualifier."""
    lines = text.split("\n")
    spans = namespace_spans(mask_non_code(text), name)
    opens = [line_of(text, a) for a, _ in spans]
    using = [n for n, line in enumerate(lines, 1) if line.rstrip() == "using namespace %s;" % name]
    for number in opens[1:]:
        report.add(path, number, "namespace-layout", "second %s block" % name)
    first, last = (opens[0], line_of(text, spans[0][1])) if spans else (0, 0)
    if opens:
        tail = [n for n, line in enumerate(lines, 1)
                if n > last and line.strip() and not line.lstrip().startswith(("//", "#"))
                and line.strip() != "PR_ASSUME_NONNULL_END" and n not in using]
        for number in using:
            if number < first:
                report.add(path, number, "namespace-layout",
                           "using-directive above the %s block" % name)
        below = [n for n in using if n > last]
        if tail and not below:
            report.add(path, last, "namespace-layout",
                       "definitions follow the %s block without a using-directive" % name)
        if below and not tail:
            report.add(path, below[0], "namespace-layout",
                       "using-directive with no definitions below the %s block" % name)
    for number, line in enumerate(lines, 1):
        if line.rstrip() == "namespace {" and not first < number < last:
            report.add(path, number, "namespace-layout", "anonymous namespace outside %s" % name)


def check_header_namespace_layout(report, path, text, name):
    """An internal header, or a header of the C++ API, has one block of its namespace, `name`, that holds its
    declarations. After the block come only the C opaque types of the handles that it defines. A type that derives from
    an opaque type is declared in its own header, after the header that declares the base."""
    lines = text.split("\n")
    spans = namespace_spans(mask_non_code(text), name)
    for start, _ in spans[1:]:
        report.add(path, line_of(text, start), "namespace-layout", "second %s block" % name)
    if not spans:
        return
    last = line_of(text, spans[-1][1])
    directive = False   # whether the line continues a preprocessor directive, such as a macro's body
    for number, line in enumerate(lines, 1):
        stripped = line.strip()
        continued = directive
        directive = (continued or stripped.startswith("#")) and stripped.endswith("\\")
        if number <= last or not stripped or stripped.startswith(("//", "#")) or continued:
            continue
        if stripped == "PR_ASSUME_NONNULL_END" or OPAQUE_TYPE.match(stripped):
            continue
        report.add(path, number, "namespace-layout",
                   "only C opaque types follow the pr_impl block")


PUBLIC_NAME = re.compile(r"\b((?:Pr|pr)[A-Z]\w*)")
UPCAST = re.compile(r"PR_HANDLE_UPCAST\(\s*(\w+)\s*,\s*(\w+)\s*,\s*(\w+)\s*\)")


def public_names(texts):
    """Returns the names that the public headers declare, including the upcasts that PR_HANDLE_UPCAST makes."""
    names = set()
    for text in texts:
        names |= set(PUBLIC_NAME.findall(text))
        for derived, base, name in UPCAST.findall(text):
            names.add("pr%sAs%s" % (derived, name))
            names.add("pr%sAsConst%s" % (derived, name))
    return names


OBJC_CLASS = re.compile(r"@(?:interface|implementation)\s+(\w+)")


def objc_classes(texts):
    """Returns the Objective-C classes that the texts declare or implement."""
    return {name for text in texts for name in OBJC_CLASS.findall(mask_non_code(text))}


def check_internal_names(report, path, text, names, classes=frozenset()):
    """The Pr and pr prefixes belong to the public API. Internal code names its own declarations in pr_impl without
    them. An Objective-C class, which no namespace can hold, keeps the prefix, wherever it is declared (`classes`), as
    does a function with C linkage, which reaches the linker by its name alone (check_linkage)."""
    code = mask_non_code(text)
    classes = set(classes) | set(OBJC_CLASS.findall(code)) | c_linkage_names(text)
    reported = set()
    for match in PUBLIC_NAME.finditer(code):
        name = match.group(1)
        if name in names or name in classes or name in reported or name in CPP_GLOBAL_NAMES or name.endswith("_"):
            continue
        reported.add(name)
        report.add(path, line_of(text, match.start()), "internal-name",
                   "%s is no public name; internal code drops the prefix" % name)


PUBLIC_TYPE = re.compile(r"\btypedef\s+struct\s+(Pr[A-Z]\w*)|\}\s*(Pr[A-Z]\w*)\s*;|"
                         r"\btypedef\s+[\w\s*]+?\b(Pr[A-Z]\w*)\s*;|\(\s*\*\s*(Pr[A-Z]\w*)\s*\)")
INTERNAL_TYPE = re.compile(r"^[ \t]*(?:(?:struct|class|union)\s+([A-Z]\w*)\b(?!\s*:\s*\w)|"
                           r"(?:struct|class|union)\s+([A-Z]\w*)\s*:|"
                           r"typedef\s+[\w\s:<>*,]+?\b([A-Z]\w*)\s*;|using\s+([A-Z]\w*)\s*=)", re.M)
HANDLE_BASE = re.compile(r"\bstruct\s+Pr(\w+)\s*:\s*(?:pr_impl::)?(\w+)\s*\{")


def public_types(texts):
    """Returns the type names that the public headers declare, without their Pr prefix."""
    names = set()
    for text in texts:
        for match in PUBLIC_TYPE.finditer(text):
            names.add(next(group for group in match.groups() if group)[2:])
    return names


def handle_bases(texts):
    """Returns the internal types that are the base of the handle with their own name: struct PrX : pr_impl::X {}."""
    return {derived for text in texts for derived, base in HANDLE_BASE.findall(text) if derived == base}


def check_shadowed_types(report, path, text, types, bases):
    """PrX and pr_impl::X are one type. The only internal type with a public name is the base of that name's handle,
    declared as struct PrX : pr_impl::X {}. A public enum, structure or typedef has no internal namesake, which would
    make one name mean two things."""
    code = mask_non_code(text)
    for match in INTERNAL_TYPE.finditer(code):
        group = next(index for index, group in enumerate(match.groups(), 1) if group)
        name = match.group(group)
        if name in types and name not in bases:
            report.add(path, line_of(text, match.start(group)), "shadowed-type",
                       "%s is the public Pr%s's name; only Pr%s's handle base may take it" % (name, name, name))


PARALLEL_ENUM = re.compile(r"\b(Pr[A-Z]\w*?)_\w+\)?\s*==\s*(?:\w+\()?((?!Pr|k)[A-Z]\w*?)_\w+|"
                           r"\b((?!Pr|k)[A-Z]\w*?)_\w+\)?\s*==\s*(?:\w+\()?(Pr[A-Z]\w*?)_\w+")


def check_parallel_enums(report, path, text):
    """A public enum is used as it is. An internal enum kept in step with a public one, member for member, is the same
    set under two names. A static_assert that compares their members reveals such an enum."""
    for match in re.finditer(r"static_assert\((.*?)\);", text, re.S):
        found = PARALLEL_ENUM.search(match.group(1))
        if found:
            public = found.group(1) or found.group(4)
            internal = found.group(2) or found.group(3)
            report.add(path, line_of(text, match.start()), "parallel-enum",
                       "%s is kept in step with %s; use %s" % (internal, public, public))


MACRO_CONSTANT = re.compile(r"^#define\s+(PR_[A-Z0-9_]+)\s+\(?\s*-?\s*(?:0x[0-9a-fA-F]+|[0-9])", re.M)


# A constant of a public header declared `static const` at file scope, which C++ reads as a variable rather than as
# constexpr.
STATIC_CONSTANT = re.compile(r"^static\s+const\s+[\w\s*]*?\b(k\w+)\s*(?:\[[^\]]*\])?\s*=", re.M)


def check_macro_constants(report, path, text):
    """A public header spells an integer constant as `enum { kPrX = n }` and any other constant as
    `PR_CONSTANT float kPrX`, which is constexpr in C++, never as a static const. A macro holds a value only if the
    preprocessor reads it, in an #if."""
    for match in MACRO_CONSTANT.finditer(text):
        name = match.group(1)
        if re.search(r"^#\s*(?:el)?if\b.*\b%s\b" % name, text, re.M):
            continue
        report.add(path, line_of(text, match.start()), "macro-constant",
                   "%s is a macro; a constant is an enum or a PR_CONSTANT" % name)
    for match in STATIC_CONSTANT.finditer(mask_non_code(text)):
        report.add(path, line_of(text, match.start()), "static-constant",
                   "%s is static const; a constant is an enum or a PR_CONSTANT" % match.group(1))


# The words that an array's `by` comment may use for its index if no type names the domain: positions in the data that
# the array runs beside, which every reader knows.
INDEX_WORDS = ("byte", "code point", "glyph", "slot", "atom", "property", "matcher", "override", "visual position",
               "index", "unit", "kind")

ARRAY_FIELD = re.compile(r"^\s+Array<[^;]*>\s+\w+;\s*//\s*(.*)$", re.M)


def declared_types(texts):
    """Returns every type name that the headers declare: structures, classes, the typedefs of enums and other
    typedefs."""
    names = set()
    for text in texts:
        names.update(re.findall(r"\b(?:struct|class)\s+(\w+)", text))
        names.update(re.findall(r"\btypedef\b[^;]*?\b(\w+)\s*;", text))
    return names


def check_index_domains(report, path, text, types):
    """An array whose index is not simply a position says what indexes it: `// by <domain>`, where the domain is a
    type that names the index (a typedef such as LayoutNodeIndex) or one of a few words that every reader knows
    (INDEX_WORDS). One name for each domain lets a reader match an index to the arrays that it reads."""
    for match in ARRAY_FIELD.finditer(text):
        comment = match.group(1)
        for by in re.finditer(r"^by ([A-Za-z][\w ]*)", comment):
            domain = by.group(1)
            first = domain.split(" ")[0]
            if first[0].isupper():
                if first not in types:
                    report.add(path, line_of(text, match.start()), "index-domain",
                               "`by %s` names no type" % first)
            elif not any(domain == word or domain.startswith(word + " ") for word in INDEX_WORDS):
                report.add(path, line_of(text, match.start()), "index-domain",
                           "`by %s` names no index domain: a type, or one of %s" % (domain, ", ".join(INDEX_WORDS)))


def c_linkage_names(text):
    """Returns the names that a file declares with C linkage, one declaration at a time."""
    return set(re.findall(r'^[ \t]*extern "C" [^;{(]*?\b(\w+)\s*\(', text, re.M))


# The functions of the C library that core's C++ layer declares for MSVC, which has no builtins for them.
C_LIBRARY = {"acos", "acosf", "asin", "atan", "atan2", "atan2f", "atanf", "cbrt", "ceil", "ceilf", "cos", "cosf",
             "exp", "expf", "fabs", "floor", "floorf", "fmod", "fmodf", "hypot", "log", "log2f", "logf", "memchr",
             "memcpy", "memmove", "memset", "pow", "powf", "round", "roundf", "sin", "sinf", "sqrt", "sqrtf", "tan",
             "tanf"}


# The headers outside the public ones that another language reads as C: Swift, for what embed/'s SwiftUI host calls.
C_HEADERS = ("embed/embed_view.h", "embed/swiftui/immersive.h")


def check_linkage(report, path, text):
    """Only the public headers give C linkage, and a header that another language reads as C (C_HEADERS). A definition
    takes it from the declaration that it implements, so internal code opens no extern "C" block and defines nothing
    with it. Internal code declares with C linkage only what C defines: a compiler intrinsic, whose name starts with an
    underscore, a function of the C library that C_LIBRARY names, a tree-sitter grammar's function
    (tree_sitter_<grammar>), which its generated parser defines, a function of dav1d that its public headers do not
    declare (dav1d_), or a test's C translation unit, whose functions take the library's prefix because they reach the
    linker by their names alone. Such a declaration is at global scope, where the name it declares lives."""
    code = mask_non_code(text)
    for match in re.finditer(r'^([ \t]*)extern "C" [^;{(]*?\b(\w+)\s*\(', text, re.M):
        if code[match.start(2)] == " ":
            continue
        name = match.group(2)
        if not name.startswith(("pr", "_", "tree_sitter_", "dav1d_")) and name not in C_LIBRARY:
            report.add(path, line_of(text, match.start()), "linkage",
                       'extern "C" %s has no prefix; a name with C linkage takes pr' % name)
        spans = namespace_spans(code, r"\w+") + namespace_spans(code.replace("namespace {", "namespace _ {"), "_")
        if match.group(1) or any(a <= match.start() < b for a, b in spans):
            report.add(path, line_of(text, match.start()), "linkage",
                       'extern "C" %s is declared in a namespace; declare it at global scope' % name)
    for match in re.finditer(r'\bextern\s+"C"\s*([^;{]*)([;{])', text):
        if code[match.start()] == " ":
            continue
        if match.group(2) == "{" and posix(os.path.relpath(path, ROOT)) not in C_HEADERS:
            what = "block" if not match.group(1).strip() else "definition"
            report.add(path, line_of(text, match.start()), "linkage",
                       'extern "C" %s outside a public header' % what)


def check_example_includes(report, path, text):
    """examples/ and apps/ hold applications, which a library and its tests never depend on."""
    for match in re.finditer(r'#include [<"]((?:examples|apps)/[^">]+)[">]', text):
        report.add(path, line_of(text, match.start()), "example-include",
                   "a library includes %s" % match.group(1))


def check_application_includes(report, path, text):
    """An application under examples/ or apps/ depends on no other application: what two of them share belongs in a
    library."""
    relative = os.path.relpath(path, ROOT).replace(os.sep, "/")
    if not relative.startswith(("examples/", "apps/")):
        return
    own = "/".join(relative.split("/")[:2]) + "/"
    for match in re.finditer(r'#include [<"]((?:examples|apps)/[^/">]+/[^">]+)[">]', text):
        if not match.group(1).startswith(own):
            report.add(path, line_of(text, match.start()), "application-include",
                       "an application includes %s, of another application" % match.group(1))


def check_application_run(report, path, text):
    """A program's main returns its application's run, `return prAppRun(app, handler);`, and does nothing after it: on
    some backends, as the web's and UIKit's, the run never returns, so the handler's `start` composes what the
    application uses and its `shutdown` frees it (pr/app_application.h). A library's own runs, as its tests', are not
    programs."""
    relative = os.path.relpath(path, ROOT).replace(os.sep, "/")
    if relative.startswith("lib/"):
        return
    for match in re.finditer(r'\bprAppRun\(', text):
        if not re.search(r'\breturn\s+$', text[:match.start()]):
            report.add(path, line_of(text, match.start()), "application-run",
                       "a program returns its run, as return prAppRun(...), and its shutdown frees what start made")


def check_constant_names(report, path, text):
    """Constants take the k prefix, including inside the anonymous namespace. k marks a constant, and pr/Pr/PR_ marks
    the library. In C++ a constant is `constexpr`, so that no work runs before main. A unit test may do that work, and
    its constants may be `const`. A public C header spells one as `enum { kX = n }`."""
    public = is_public(path)
    for match in re.finditer(
            r"^(?:static\s+)?(const|constexpr)\s+([\w:<>*]+)\s+(\w+)\s*(?:\[[^\]]*\])?\s*=",
            text, re.M):
        # A pointer to const is a variable, because the const applies to what it points to.
        if match.group(1) == "const" and match.group(2).endswith("*"):
            continue
        name = match.group(3)
        if not re.match(r"^k[A-Z]", name):
            report.add(path, line_of(text, match.start()), "constant-name",
                       "file-scope constant %s is not spelled kSomething" % name)
        elif match.group(1) == "const" and not public and not is_test(path):
            report.add(path, line_of(text, match.start()), "constant-form",
                       "%s is const; a C++ constant is constexpr" % name)
    for match in re.finditer(r"^enum(?: : \w+)? \{\s*(k[A-Z]\w*)", text, re.M):
        if not public:
            report.add(path, line_of(text, match.start()), "constant-form",
                       "%s is an enum; a C++ constant is constexpr" % match.group(1))


def check_padding_names(report, path, text):
    """Filler bytes are named _pad. A field of another type may be named pad for what it is, such as CSS padding."""
    for match in re.finditer(r"^\s+(?:u?int(?:8|16|32|64)_t|char)\s+(pad\w*)\s*(\[|;)", text, re.M):
        report.add(path, line_of(text, match.start()), "padding-name",
                   "padding field %s should be _pad" % match.group(1))


# A parameter named self: a type or a qualifier stands before the name, and the end of the parameter after it. An
# argument that passes Objective-C's self has no type before it.
SELF_PARAMETER = re.compile(r"[(,]\s*[^(),;{}]*\w[\s*&]+(?:self|thisValue)\s*(?=[,)=])")

# A local pointer named self, which stands for the object that a method's receiver would be.
SELF_POINTER = re.compile(r"^[ \t]*(?:const\s+)?\w+\*\s*self\s*=", re.M)


def check_self_parameter(report, path, text):
    """The API is functions over data, not objects with methods, so a parameter, or a local that a callback's context
    becomes, is named for what it is. Objective-C's own self is left alone, and so is a flag or a value for which self
    is the domain's word, as in CSS's align-self."""
    code = mask_non_code(text)
    for match in SELF_PARAMETER.finditer(code):
        report.add(path, line_of(text, match.end()), "self-parameter",
                   "a parameter named for a method's receiver; name it for what it is, as this is not an object-oriented API")
    for match in SELF_POINTER.finditer(code):
        report.add(path, line_of(text, match.end()), "self-parameter",
                   "a pointer named self; name it for what it is, as this is not an object-oriented API")


def check_anonymous_namespace(report, path, text):
    """File-local code goes in one anonymous namespace per file, not behind `static`. Nothing in it reaches the linker,
    so nothing in it needs a prefix either."""
    for match in re.finditer(r"^static\s+(?!const\b|constexpr\b|inline\b)[\w:<>*&]+\s+\w+\s*\(",
                             text, re.M):
        report.add(path, line_of(text, match.start()), "anonymous-namespace",
                   "file-local function uses static; use the anonymous namespace")

    opens = len(re.findall(r"^namespace \{", text, re.M))
    if opens > 1:
        report.add(path, 1, "anonymous-namespace",
                   "%d anonymous namespaces; one per file" % opens)


# A system facility's header belongs in the source that wraps the facility, because the rest of the library reaches
# the facility only through that source.
WRAPPERS = {
    "lib/app/backends/android/src/android_host.cpp": {"android/input.h", "android/log.h", "android/native_window_jni.h",
                                                      "arpa/inet.h", "fcntl.h", "pthread.h", "stdio.h", "stdlib.h", "string.h",
                                                      "sys/socket.h", "unistd.h"},
    "lib/app/backends/android/src/android_host.h": {"android/looper.h", "android/native_window.h", "jni.h"},
    "lib/app/backends/android/src/android_input.cpp": {"android/input.h", "android/keycodes.h"},
    "lib/app/backends/android/src/app_android.cpp": {"android/choreographer.h", "android/input.h", "android/looper.h",
                                                     "android/native_window.h", "time.h"},
    "lib/app/backends/android/tests/test_app_android_input.cpp": {"android/input.h", "android/keycodes.h"},
    "lib/app/backends/appkit/src/app_appkit_data.mm": {"sys/xattr.h"},
    "lib/app/backends/shared/src/app_shared_freedesktop.cpp": {"errno.h", "fcntl.h", "spawn.h", "stdio.h", "stdlib.h",
                                                               "string.h", "sys/stat.h", "sys/wait.h", "time.h",
                                                               "unistd.h"},
    "lib/app/backends/shared/src/app_shared_linux.cpp": {"errno.h", "fcntl.h", "sys/eventfd.h", "time.h", "unistd.h"},
    "lib/app/backends/shared/src/app_shared_linux.h": {"poll.h"},
    "lib/app/backends/shared/src/app_shared_xkb.cpp": {"linux/input-event-codes.h", "locale.h", "stdlib.h"},
    "lib/app/backends/shared/src/app_shared_xkb.h": {"xkbcommon/xkbcommon-compose.h", "xkbcommon/xkbcommon.h"},
    "lib/app/backends/wayland/src/app_wayland.cpp": {"errno.h", "stdio.h", "stdlib.h", "string.h"},
    "lib/app/backends/wayland/src/app_wayland.h": {"libdecor.h", "wayland-client.h", "wayland-cursor.h"},
    "lib/app/backends/wayland/src/app_wayland_data.cpp": {"errno.h", "fcntl.h", "string.h", "unistd.h"},
    "lib/app/backends/wayland/src/app_wayland_display.cpp": {"stdio.h", "string.h"},
    "lib/app/backends/wayland/src/app_wayland_input.cpp": {"linux/input-event-codes.h", "stdlib.h", "string.h",
                                                           "sys/mman.h", "unistd.h"},
    "lib/app/backends/wayland/src/app_wayland_window.cpp": {"fcntl.h", "stdlib.h", "string.h", "unistd.h"},
    "lib/app/backends/web/src/app_web.cpp": {"emscripten/emscripten.h", "emscripten/eventloop.h", "emscripten/html5.h"},
    "lib/app/backends/win32/src/app_win32.h": {"dwmapi.h", "dxgi1_6.h", "imm.h", "objbase.h", "ole2.h", "shellapi.h",
                                                 "shellscalingapi.h", "shlobj.h", "shobjidl.h", "windows.h",
                                                 "wtsapi32.h"},
    "lib/app/backends/x11/src/app_x11.cpp": {"stdlib.h", "string.h", "unistd.h"},
    "lib/app/backends/x11/src/app_x11.h": {"xcb/present.h", "xcb/randr.h", "xcb/xcb.h", "xcb/xcb_cursor.h",
                                           "xcb/xfixes.h", "xcb/xinput.h", "xcb/xkb.h", "xkbcommon/xkbcommon-x11.h"},
    "lib/app/backends/x11/src/app_x11_data.cpp": {"stdlib.h", "string.h"},
    "lib/app/backends/x11/src/app_x11_display.cpp": {"stdlib.h", "string.h"},
    "lib/app/backends/x11/src/app_x11_input.cpp": {"stdlib.h"},
    "lib/app/backends/x11/src/app_x11_window.cpp": {"fcntl.h", "stdlib.h", "string.h", "unistd.h", "xcb/shape.h"},
    "lib/audio/backends/android/src/audio_android.cpp": {"aaudio/AAudio.h", "time.h"},
    "lib/audio/backends/apple/src/audio_apple.cpp": {"AudioToolbox/AudioToolbox.h", "CoreAudio/CoreAudio.h",
                                                     "TargetConditionals.h"},
    "lib/audio/backends/pulse/src/pulse_api.cpp": {"dlfcn.h"},
    "lib/audio/backends/pulse/src/pulse_api.h": {"pulse/pulseaudio.h"},
    "lib/audio/backends/windows/src/audio_windows.cpp": {"audioclient.h", "avrt.h", "mmdeviceapi.h", "mmreg.h",
                                                         "objbase.h", "windows.h"},
    "lib/clock/backends/apple/src/clock_apple.cpp": {"mach/mach_time.h", "time.h"},
    "lib/clock/backends/posix/src/clock_posix.cpp": {"time.h"},
    "lib/clock/backends/windows/src/clock_windows.cpp": {"windows.h"},
    "lib/compress/backends/apple/src/compress_apple.cpp": {"compression.h"},
    "lib/core/backends/apple/src/core_apple_perf.cpp": {"mach/mach_time.h"},
    "lib/core/backends/libc/src/core_libc.cpp": {"malloc.h", "malloc/malloc.h", "stdlib.h"},
    "lib/core/backends/mimalloc/src/core_mimalloc.cpp": {"malloc.h", "malloc/malloc.h", "stdlib.h"},
    "lib/core/backends/posix/src/core_posix_environment.cpp": {"stdlib.h", "string.h", "unistd.h"},
    "lib/core/backends/posix/src/core_posix_fail.cpp": {"TargetConditionals.h", "signal.h", "stdio.h", "stdlib.h",
                                                        "string.h", "unistd.h"},
    "lib/core/backends/posix/src/core_posix_perf.cpp": {"time.h"},
    "lib/core/backends/posix/src/core_posix_random.cpp": {"stdlib.h", "unistd.h"},
    "lib/core/backends/posix/src/core_posix_stack_trace.cpp": {"dlfcn.h", "execinfo.h", "mach/mach.h", "pthread.h",
                                                               "ptrauth.h", "stdio.h", "unistd.h", "unwind.h"},
    "lib/core/backends/posix/src/core_posix_stdio.cpp": {"errno.h", "unistd.h"},
    "lib/core/backends/posix/src/core_posix_thread.cpp": {"errno.h", "pthread.h", "stdlib.h", "time.h", "unistd.h"},
    "lib/core/backends/posix/src/core_posix_vmem.cpp": {"sys/mman.h"},
    "lib/core/backends/windows/src/core_windows_environment.cpp": {"stdlib.h", "windows.h"},
    "lib/core/backends/windows/src/core_windows_fail.cpp": {"crtdbg.h", "stdio.h", "windows.h"},
    "lib/core/backends/windows/src/core_windows_perf.cpp": {"windows.h"},
    "lib/core/backends/windows/src/core_windows_random.cpp": {"bcrypt.h", "windows.h"},
    "lib/core/backends/windows/src/core_windows_stack_trace.cpp": {"dbghelp.h", "stdio.h", "tlhelp32.h", "windows.h"},
    "lib/core/backends/windows/src/core_windows_stdio.cpp": {"windows.h"},
    "lib/core/backends/windows/src/core_windows_thread.cpp": {"process.h", "stdlib.h", "windows.h"},
    "lib/core/backends/windows/src/core_windows_vmem.cpp": {"windows.h"},
    "lib/core/platform/android/include/pr/android_java.h": {"jni.h"},
    "lib/core/platform/android/src/android_java.cpp": {"pthread.h"},
    "lib/core/platform/apple/src/apple_string.mm": {"Foundation/Foundation.h"},
    "lib/core/platform/apple/tests/test_apple_string.mm": {"Foundation/Foundation.h"},
    "lib/core/platform/windows/src/windows_string.cpp": {"windows.h"},
    "lib/core/src/checksum.cpp": {"arm_acle.h", "immintrin.h"},
    "lib/core/src/thread.cpp": {"sanitizer/tsan_interface.h"},
    "lib/credential/backends/keychain/src/credential_keychain.cpp": {"Security/Security.h"},
    "lib/credential/backends/windows/src/credential_windows.cpp": {"wincred.h", "windows.h"},
    "lib/dns/backends/android/src/dns_android.cpp": {"android/multinetwork.h"},
    "lib/dns/backends/apple/src/dns_apple.cpp": {"dispatch/dispatch.h", "dns_sd.h"},
    "lib/dns/backends/posix/src/dns_posix.cpp": {"arpa/nameser.h", "netinet/in.h", "resolv.h"},
    "lib/dns/backends/windows/src/dns_windows.cpp": {"windns.h", "windows.h"},
    "lib/draw/tests/test_draw_presenter_android.cpp": {"media/NdkImageReader.h"},
    "lib/file/backends/posix/src/file_posix.cpp": {"dirent.h", "errno.h", "fcntl.h", "poll.h", "stdio.h", "stdlib.h",
                                                   "string.h", "sys/event.h", "sys/file.h", "sys/inotify.h",
                                                   "sys/mman.h", "sys/stat.h", "sys/syscall.h", "unistd.h"},
    "lib/file/backends/windows/src/file_windows.cpp": {"stdio.h", "stdlib.h", "windows.h"},
    "lib/font/backends/android/src/font_android.cpp": {"android/font.h", "android/font_matcher.h", "android/system_fonts.h"},
    "lib/font/backends/coretext/src/font_coretext.cpp": {"CoreText/CoreText.h"},
    "lib/font/backends/directwrite/src/font_directwrite.cpp": {"dwrite_3.h", "windows.h"},
    "lib/font/backends/fontconfig/src/font_fontconfig.cpp": {"fontconfig/fontconfig.h"},
    "lib/gpu/backends/d3d11/src/gpu_d3d11.cpp": {"d3d11_4.h", "stdio.h"},
    "lib/gpu/backends/d3d12/src/gpu_d3d12.cpp": {"d3d12.h", "stdio.h"},
    "lib/gpu/backends/d3d12/src/gpu_d3d12_video.cpp": {"d3d12.h", "d3d12video.h", "dxva.h", "windows.h"},
    "lib/gpu/backends/shared/src/gpu_shared_dxgi.h": {"dcomp.h", "dxgi1_6.h", "windows.h"},
    "lib/gpu/backends/vulkan/src/vulkan_features.h": {"vulkan/vulkan_core.h"},
    "lib/gpu/backends/vulkan/src/vulkan_platform.cpp": {"android/log.h", "dlfcn.h", "stdio.h", "stdlib.h", "sys/stat.h",
                                                        "vulkan/vulkan_android.h", "vulkan/vulkan_metal.h",
                                                        "vulkan/vulkan_wayland.h", "vulkan/vulkan_xcb.h",
                                                        "vulkan/vulkan_win32.h", "windows.h"},
    "lib/gpu/backends/webgpu/src/gpu_webgpu.cpp": {"emscripten/emscripten.h"},
    "lib/gpu/src/gpu.cpp": {"stdlib.h"},
    "lib/gpu/tests/test_gpu_surface_page.cpp": {"emscripten/em_asm.h"},
    "lib/image/backends/imageio/src/image_imageio.cpp": {"CoreFoundation/CoreFoundation.h",
        "CoreGraphics/CoreGraphics.h", "ImageIO/ImageIO.h"},
    "lib/image/backends/imageio/tests/test_image_imageio.cpp": {"CoreFoundation/CoreFoundation.h",
        "CoreGraphics/CoreGraphics.h", "ImageIO/ImageIO.h"},
    "lib/media/backends/windows/src/media_windows.cpp": {"d3d11_4.h", "dxgi1_4.h", "mfapi.h", "mferror.h", "mfidl.h",
                                                         "mfreadwrite.h", "mftransform.h", "objbase.h", "shlwapi.h",
                                                         "windows.h", "wmcodecdsp.h"},
    "lib/net/backends/sockets/src/net_sockets_platform_posix.cpp": {"errno.h", "fcntl.h", "netdb.h", "netinet/in.h",
                                                                    "netinet/tcp.h", "poll.h", "sys/socket.h",
                                                                    "unistd.h"},
    "lib/net/backends/sockets/src/net_sockets_platform_windows.cpp": {"mstcpip.h", "winsock2.h", "ws2tcpip.h"},
    "lib/process/backends/posix/src/process_posix.cpp": {"crt_externs.h", "errno.h", "fcntl.h", "libproc.h", "poll.h",
                                                         "signal.h", "spawn.h", "stdlib.h", "sys/event.h",
                                                         "sys/ioctl.h", "sys/syscall.h", "sys/sysctl.h",
                                                         "sys/wait.h", "termios.h", "unistd.h"},
    "lib/process/backends/windows/src/process_windows.cpp": {"windows.h"},
    "lib/resource/backends/android/src/resource_android.cpp": {"android/asset_manager.h",
                                                               "android/asset_manager_jni.h"},
    "lib/resource/backends/apple/src/resource_apple.cpp": {"CoreFoundation/CoreFoundation.h", "limits.h", "string.h"},
    "lib/resource/backends/linux/src/resource_linux.cpp": {"limits.h", "unistd.h"},
    "lib/resource/backends/shared/src/resource_shared_posix.cpp": {"fcntl.h", "sys/mman.h", "sys/stat.h", "unistd.h"},
    "lib/resource/backends/web/src/resource_web.cpp": {"stdlib.h", "string.h"},
    "lib/resource/backends/windows/src/resource_windows.cpp": {"windows.h"},
    "lib/text/backends/coretext/src/text_coretext.cpp": {"CoreText/CoreText.h"},
    "lib/tls/backends/apple/src/tls_apple.cpp": {"Network/Network.h", "Security/Security.h", "stdlib.h"},
    "lib/tls/backends/openssl/src/tls_openssl.cpp": {"openssl/err.h", "openssl/ssl.h", "openssl/x509v3.h"},
    "lib/tls/backends/schannel/src/tls_schannel.cpp": {"schannel.h", "security.h", "subauth.h", "wincrypt.h",
                                                       "windows.h"},
    "lib/webview/backends/webview2/src/webview_webview2.cpp": {"combaseapi.h", "WebView2.h", "wincodec.h", "windows.h",
                                                               "wrl.h"},
    "tools/harness/cpu_counters.cpp": {"libproc.h", "mach/mach_time.h", "TargetConditionals.h", "unistd.h",
                                       "windows.h"},
    "tools/harness/harness.cpp": {"arm_neon.h", "stdarg.h", "stdio.h", "stdlib.h"},
    "tools/harness/harness_streams.cpp": {"fcntl.h", "initializer_list", "io.h", "stdio.h", "unistd.h"},
    "tools/harness/net_peer.cpp": {"stdlib.h"},
    # The tests that check a backend against the facility that it wraps, which they reach directly.
    "lib/file/backends/posix/tests/test_file_posix.cpp": {"stdio.h", "sys/stat.h"},
    "lib/file/backends/windows/tests/test_file_windows.cpp": {"windows.h"},
    "lib/gpu/backends/d3d11/tests/test_gpu_d3d11.cpp": {"d3d11_4.h", "windows.h"},
    "lib/gpu/backends/d3d12/tests/test_gpu_d3d12.cpp": {"d3d12.h", "windows.h"},
    "lib/gpu/backends/shared/tests/test_gpu_shared_win32_handle.cpp": {"d3d11_1.h", "dxgi1_4.h", "windows.h"},
    "lib/gpu/backends/vulkan/tests/test_gpu_vulkan.cpp": {"vulkan/vulkan_core.h", "windows.h"},
    "lib/gpu/backends/vulkan/tests/test_gpu_vulkan_memory.cpp": {"vulkan/vulkan_core.h"},
    "lib/media/backends/windows/tests/test_media_windows.cpp": {"mfapi.h", "mfidl.h", "mfreadwrite.h", "objbase.h",
                                                                "shlwapi.h", "windows.h"},
    "lib/process/tests/test_process.cpp": {"sys/resource.h", "unistd.h"},
    # The platform of a build configured with a fail handler of its own, which ends the process as core's backends do.
    "lib/core/tests/test_platform_config.cpp": {"stdlib.h"},
}


# The files that reach the compiler's builtins: core's headers that wrap them for the rest of the library, the public C
# headers of layout that C reaches them from.
BUILTINS = {
    "lib/core/include/pr/base.h",
    "lib/core/include/pr/byte_view.h",
    "lib/core/include/pr/float.h",
    "lib/core/include/pr/float16.h",
    "lib/core/include/pr/integer.h",
    "lib/core/include/pr/mem.h",
    "lib/core/include/pr/string_view.h",
    "lib/core/cpp/include/pr/atomic.h",
    "lib/core/cpp/include/pr/atomic_msvc.h",
    "lib/core/cpp/include/pr/bit_cast.h",
    "lib/layout/include/pr/layout_unit.h",
    "lib/layout/include/pr/layout_value.h",
}

# The headers of the compiler's vector intrinsics, which lib/simd's instruction sets wrap, by the instruction set's
# header. Only the kernels that use SIMD include those headers, so the intrinsics reach no other client, though they are
# public.
INTRINSICS = {
    "lib/simd/cpp/include/pr/simd_neon.h": {"arm_neon.h"},
    "lib/simd/cpp/include/pr/simd_avx2.h": {"immintrin.h"},
    "lib/simd/cpp/include/pr/simd_x86.h": {"immintrin.h"},
    "lib/simd/cpp/include/pr/simd_wasm.h": {"wasm_simd128.h"},
}

# The one header that names the compiler's type intrinsics, which are its <type_traits>.
TYPE_TRAITS = "lib/core/cpp/include/pr/type_traits.h"


def check_builtins(report, path, text):
    """A compiler's builtin is reached through the core header that wraps it, such as pr/float.h for the C library's
    arithmetic, so that the library works with a compiler that spells it otherwise or lacks it. A type intrinsic, such
    as __is_trivially_copyable, is reached through pr/type_traits.h."""
    relative = os.path.relpath(path, ROOT).replace(os.sep, "/")
    code = mask_non_code(text)
    if relative not in BUILTINS:
        for match in re.finditer(r"\b__builtin_\w+", code):
            report.add(path, line_of(text, match.start()), "builtin",
                       "%s belongs behind a core header, such as pr/float.h" % match.group(0))
    if relative != TYPE_TRAITS:
        for match in re.finditer(r"\b__is_\w+(?=\s*\()", code):
            report.add(path, line_of(text, match.start()), "builtin",
                       "%s belongs behind pr/type_traits.h" % match.group(0))


def check_stdlib(report, path, text):
    """Only the three headers that the C API needs are used directly. Everything else goes behind a core header, so the
    library's use of the standard library stays in one place. The tests and the harness headers that they include are
    held to it as the library is: there are many tests, and a standard header such as <string> or <vector> costs more to
    compile than most tests do."""
    allowed = {"stdbool.h", "stddef.h", "stdint.h"}
    relative = os.path.relpath(path, ROOT).replace(os.sep, "/")
    # A public header is included by every client of its library, so it wraps nothing: whatever it included would be
    # included everywhere. What it needs of a platform it declares itself. A header of core's platform directory is not
    # one: only that platform's code includes it, for the platform's own types.
    if "/include/" in relative and relative in WRAPPERS and not relative.startswith("lib/core/platform/"):
        report.add(path, 1, "stdlib", "a public header cannot wrap a system facility; declare what it needs")
    else:
        allowed |= WRAPPERS.get(relative, set())
    allowed |= INTRINSICS.get(relative, set())
    for match in re.finditer(r"#include <([^>]+)>", mask_non_code(text)):
        name = match.group(1)
        if name in allowed:
            continue
        report.add(path, line_of(text, match.start()), "stdlib",
                   "<%s> should be behind a core header" % name)


def mask_raw_strings(text):
    """Returns the text with the contents of its raw string literals hidden, which are text such as samples of other
    languages rather than code, without changing diagnostic offsets or line numbers."""
    def mask(match):
        value = match.group(0)
        return value if not RAW_STRING.match(value) else blank(value)
    return NON_CODE.sub(mask, text)


def python_literals(text):
    """Returns the comments and strings of Python `text`, as (start, end, comment). An f-string counts as one string,
    and a docstring, which is prose, counts as a comment."""
    docstrings = set()
    for node in ast.walk(ast.parse(text)):
        body = getattr(node, "body", None)
        if (isinstance(node, (ast.Module, ast.ClassDef, ast.FunctionDef, ast.AsyncFunctionDef))
                and body and isinstance(body[0], ast.Expr)
                and isinstance(body[0].value, ast.Constant)
                and isinstance(body[0].value.value, str)):
            docstrings.add((body[0].lineno, body[0].col_offset))
    starts = [0]
    for line in text.split("\n"):
        starts.append(starts[-1] + len(line) + 1)
    offset = lambda position: starts[position[0] - 1] + position[1]
    literals = []
    opened = None
    for token in tokenize.generate_tokens(io.StringIO(text).readline):
        if token.type == tokenize.FSTRING_START:
            opened = opened if opened is not None else offset(token.start)
        elif token.type == tokenize.FSTRING_END:
            literals.append((opened, offset(token.end), False))
            opened = None
        elif opened is None and token.type in (tokenize.STRING, tokenize.COMMENT):
            prose = token.type == tokenize.COMMENT or token.start in docstrings
            literals.append((offset(token.start), offset(token.end), prose))
    return literals


def rewrap_fix(path):
    """Returns the command that fixes a comment's wrapping or alignment in `path`, or None if rewrap leaves the file's
    language alone."""
    return REWRAP if path.endswith(rewrap.EXTENSIONS) else None


def check_line_length(report, path, text, literals=None):
    """A line ends by LINE_LIMIT, except for text that cannot break there (long_lines). `literals` are the comments and
    literals of `text`, as (start, end, comment), or None for prose."""
    for number, line, comment in long_lines(text, literals):
        # A whole-line comment rewraps.
        fix = rewrap_fix(path) if comment and line.lstrip().startswith("//") else None
        report.add(path, number, "line-length", "line is %d columns, past %d" % (len(line), LINE_LIMIT), fix)


def binary_extensions():
    """Returns the extensions that .gitattributes marks binary, as `*.png binary` does, each with its dot."""
    extensions = set()
    path = os.path.join(ROOT, ".gitattributes")
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            for line in f:
                parts = line.split()
                if len(parts) == 2 and parts[1] == "binary" and parts[0].startswith("*."):
                    extensions.add(parts[0][1:])
    return extensions


def check_whitespace(report, path, data):
    """A text file's lines end with LF alone, never with a space or a tab, and its last line ends too. `data` is the
    file's bytes, as a text read would hide a CR. A diff's context lines may end with a space, so a patch may too."""
    if not data or b"\0" in data:
        return
    trailing = not path.endswith(".patch")
    for number, line in enumerate(data.split(b"\n"), 1):
        if line.endswith(b"\r"):
            report.add(path, number, "whitespace", "line ends with CRLF, not LF")
        elif trailing and line.endswith((b" ", b"\t")):
            report.add(path, number, "whitespace", "line ends with whitespace")
    if not data.endswith(b"\n"):
        report.add(path, data.count(b"\n") + 1, "whitespace", "file does not end with a newline")


def check_comment_columns(report, path, text):
    """A comment beside code continues at its own column on the following lines. A comment-only line that follows such
    a comment, indented past the code, starts where that comment starts. Comments beside consecutive lines of code at
    one indentation start at one column (comment_run_column)."""
    column = None       # the column of the comment beside code that the line may continue
    indent = 0          # that code's indentation
    run = []            # the lines of code with comments beside them: (number, end of code, column)

    def check_run():
        shared = comment_run_column(run)
        for number, _, at in run:
            if at != shared:
                report.add(path, number, "comment-align",
                           "comment beside code starts at column %d, not %d" % (at + 1, shared + 1), rewrap_fix(path))

    for number, line in enumerate(mask_raw_strings(text).split("\n"), 1):
        stripped = line.lstrip()
        own = len(line) - len(stripped)
        if stripped.startswith("//"):
            if column is not None and own > indent and own != column:
                report.add(path, number, "comment-column",
                           "comment continues at column %d, not %d" % (own + 1, column + 1))
            if column is None or own <= indent:
                column = None
                if run:
                    check_run()
                run = []
            continue
        code = re.sub(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', lambda m: " " * len(m.group(0)),
                      line)
        at = code.find("//")
        if at > own and (not run or own == indent):
            run.append((number, len(code[:at].rstrip()), at))
        else:
            if run:
                check_run()
            run = [(number, len(code[:at].rstrip()), at)] if at > own else []
        column, indent = (at, own) if at > own else (None, 0)
    if run:
        check_run()


def check_indentation(report, path, text):
    """Code is indented four spaces a level, and never by tabs, as layout lays it out."""
    for number, line in enumerate(text.split("\n"), 1):
        own = len(line) - len(line.lstrip())
        if "\t" in line[:own]:
            report.add(path, number, "indentation", "indented with a tab, not spaces")
    for number, own, expected, _ in layout(text)[0]:
        if expected is not None and own != expected:
            report.add(path, number, "indentation", "begins at column %d, not %d" % (own + 1, expected + 1), LAYOUT)


def check_line_breaks(report, path, text):
    """A line reaches toward the column limit before it breaks, as layout_problems describes."""
    for number, check, message, _ in layout_problems(text):
        # The line-length check reports a line that runs too long.
        if check != "long":
            report.add(path, number, check, message, LAYOUT)


def check_ternaries(report, path, text):
    """A conditional expression fits on one line. One that does not reads more easily as statements: an `if`, or a
    variable given its value in each branch."""
    code = mask_non_code(text)
    for start, end in conditional_spans(code):
        if "\n" in code[start:end].strip():
            report.add(path, line_of(text, start + len(code[start:end]) - len(code[start:end].lstrip())), "ternary",
                       "a conditional expression spans lines; fit it on one, or write it as statements")


def check_blank_lines(report, path, text):
    """Code is separated by at most one blank line."""
    for match in re.finditer(r"\n[ \t]*\n[ \t]*\n", text):
        report.add(path, line_of(text, match.start()) + 2, "blank-lines",
                   "two blank lines in a row")


def whole_line_comments(text):
    """Returns the 0-based numbers of the lines that are only a // comment, outside literals."""
    starts, offset = [], 0
    lines = text.split("\n")
    for line in lines:
        starts.append(offset)
        offset += len(line) + 1
    comments = [(start, end) for start, end, comment in c_literals(text) if comment and text.startswith("//", start)]
    found, at = set(), 0
    for number, start in enumerate(starts):
        first = start + len(lines[number]) - len(lines[number].lstrip())
        while at < len(comments) and comments[at][1] <= first:
            at += 1
        if at < len(comments) and comments[at][0] == first:
            found.add(number)
    return found


def check_comment_placement(report, path, text):
    """A comment covers the declarations below it, up to the next blank line. A comment that directly follows a
    declaration would read as part of the run above it, so outside function bodies a blank line separates them."""
    comments = whole_line_comments(text)
    lines = text.split("\n")
    code = mask_non_code(text).split("\n")
    scopes = []
    for number, line in enumerate(lines):
        if number in comments and number > 0 and "body" not in scopes and number - 1 not in comments:
            above = code[number - 1]
            indent = len(line) - len(line.lstrip())
            if above.rstrip().endswith(";") and indent <= len(above) - len(above.lstrip()):
                report.add(path, number + 1, "comment-placement",
                           "a comment covers the declarations below it up to the next blank line, so this one reads "
                           "as part of the run above. Put a blank line above it. If it is about only some of the "
                           "declarations below it, put a blank line after those too, or rewrite it to be true of the "
                           "whole run")
        for column, char in enumerate(code[number]):
            if char == "{":
                head = " ".join(code[max(0, number - 3):number]) + " " + code[number][:column]
                scope = re.search(r'\b(struct|enum|union|namespace|class)\b[^;()]*$|extern\s*$|=\s*$', head)
                scopes.append("scope" if scope or re.search(r'extern "C"\s*$', " ".join(
                    lines[max(0, number - 1):number]) + lines[number][:column]) else "body")
            elif char == "}" and scopes:
                scopes.pop()


def check_comment_wrap(report, path, text):
    """A comment line breaks where it reaches the limit, so the next line's first word would not fit on it. A line
    indented past the comment's text, a list item and a row of aligned columns break where they are written."""
    lines = text.split("\n")
    comments = line_comments(text)
    for number, (column, _) in sorted(comments.items()):
        following = comments.get(number + 1)
        if following is None or following[0] != column or following[1]:
            continue
        current, _ = comment_words(lines[number], column)
        rest, indented = comment_words(lines[number + 1], column)
        if (not current or not rest or indented or LIST_ITEM.match(rest) or "  " in current or "  " in rest
                or SPEC_LINE.match(rest)
                or SECTION_RULE.match(lines[number]) or SUBSECTION.match(lines[number])
                or SUBSECTION.match(lines[number + 1])):
            continue
        if len(lines[number].rstrip()) + 1 + len(rest.split()[0]) <= LINE_LIMIT:
            report.add(path, number + 2, "comment-wrap",
                       "a comment line breaks where it reaches column %d; the first word of this line fits on the "
                       "line above" % LINE_LIMIT, rewrap_fix(path))


def check_trailing_comments(report, path, text):
    """A comment beside code continues on the lines below it, aligned with it. A comment line directly below it at
    another column would read as either its continuation or a comment on what follows, so a comment on what follows
    is set apart by a blank line."""
    comments = line_comments(text)
    for number, (column, beside) in sorted(comments.items()):
        if not beside:
            continue
        end = number
        while comments.get(end + 1) == (column, False):
            end += 1
        following = comments.get(end + 1)
        if following is not None and not following[1]:
            report.add(path, end + 2, "trailing-comment",
                       "a comment line below a comment beside code is aligned with it as its continuation, or set "
                       "apart by a blank line")


# Matches a comment's first phrase if it ends in a possessive with its noun left out: "a stroke's", "the round's, by
# node", "as PrKitNumber's".
LEANING = re.compile(r"^(?:(?:a|an|the|its|their|as|of)\s+)?[\w`.\- ]*?(?:'s|s')(?=\s*(?:$|[,;(]))")


def check_leaning_comments(report, path, text):
    """A comment beside a declaration says what the declaration holds in a phrase that stands on its own. A comment
    whose first phrase is a possessive with its noun left out leans on the name that it sits beside, which the reader
    must supply as the noun."""
    lines = text.split("\n")
    for number, (column, beside) in sorted(line_comments(text).items()):
        if not beside:
            continue
        body, _ = comment_words(lines[number], column)
        found = LEANING.match(body)
        # A clause may leave a possessive's noun to be read from earlier in the clause ("its margin collapses with its
        # first child's"), so only a phrase too short to have named the noun leans on the declaration.
        words = found.group(0).split() if found else []
        if found and len(words) <= 4 and words[0] != "and":
            report.add(path, number + 1, "leaning-comment",
                       "a comment beside a declaration leans on its name: \"%s\" leaves out the noun its possessive "
                       "names; say what the declaration holds" % body.split(",")[0])


# Matches lines in a run of declarations that declare nothing themselves: preprocessor conditions, the regions that
# the conventions wrap declarations in, scopes opening and closing, and lines that only import or check a name.
UNDECLARING = re.compile(
    r"^\s*(?:#\s*(?:if|ifdef|ifndef|elif|else|endif|error|pragma|include|import)\b"
    r"|PR_(?:ASSUME_NONNULL|NO_PADDING)_(?:BEGIN|END)\b"
    r"|(?:inline\s+)?namespace\b[^;]*\{|extern\s+\"C\"\s*\{|\}"
    r"|using\b|PR_STATIC_ASSERT\b|PR_SIZE_AUDIT\b|static_assert\b"
    r"|(?:struct|class)\s+\w+\s*;|@class\s+[\w\s,]+;)")


def check_documented(report, path, text):
    """Every declaration in a header is under a comment. A comment covers the declarations below it up to the next
    blank line, so one comment documents a run of declarations. The members of an Objective-C interface are documented
    as a struct's are, with the interface's comment covering them."""
    code = mask_non_code(text).split("\n")
    lines = text.split("\n")
    comments = whole_line_comments(text)
    inside = set()      # the lines that a literal continues onto, whose blank lines do not end a run
    for start, end, comment in c_literals(text):
        if not comment:
            inside.update(range(line_of(text, start), line_of(text, end)))
    scopes = []         # each open brace: whether it opens a namespace or an extern "C" block
    run = None          # the lines of the current run at namespace scope
    runs = []
    interface = False   # the line is a member of an Objective-C interface
    for number, line in enumerate(lines):
        if interface and code[number].strip() == "@end":
            interface = False
            continue
        top = all(scopes) and not interface
        if top and re.match(r"\s*@(?:interface|protocol)\b", code[number]) and not code[number].rstrip().endswith(";"):
            interface = True
        if top:
            if line.strip() == "" and number not in inside:
                if run:
                    runs.append(run)
                run = None
            else:
                run = (run or []) + [number]
        for column, char in enumerate(code[number]):
            if char == "{":
                head = " ".join(code[max(0, number - 3):number]) + " " + code[number][:column]
                scopes.append(re.search(r'\bnamespace\b[^;{}()]*$', head) is not None or re.search(
                    r'extern\s+"C"\s*$', " ".join(lines[max(0, number - 1):number]) + lines[number][:column])
                    is not None)
            elif char == "}" and scopes:
                scopes.pop()
    if run:
        runs.append(run)
    for run in runs:
        rest = [n for n in run if not (number_is_section(lines, n) or (n not in comments and UNDECLARING.match(
            lines[n])))]
        if rest and rest[0] not in comments:
            report.add(path, rest[0] + 1, "undocumented",
                       "a declaration in a header is under a comment, which may cover the run of declarations up to "
                       "the next blank line")


def number_is_section(lines, number):
    """Returns true if the line is a section's rule or name, or a subsection, which titles code without documenting
    it."""
    return (SECTION_RULE.match(lines[number]) is not None or SUBSECTION.match(lines[number]) is not None
            or (number > 0 and SECTION_RULE.match(lines[number - 1]) is not None))


def check_sections(report, path, text):
    """A section opens with a rule that reaches the line limit, then its name on the next line, and no rule below it. A
    subsection is one line, `// --- Name ---`."""
    lines = text.split("\n")
    closing = set()
    for number, line in enumerate(lines):
        if SUBSECTION.match(line) or number in closing:
            continue
        match = SECTION_RULE.match(line)
        if match is None:
            if re.match(r"^[ \t]*(//|#) ?-{2,}.*-{2,}[ \t]*$", line):
                report.add(path, number + 1, "section",
                           "a subsection is written `%s --- Name ---`, with one space inside each set of three "
                           "dashes" % match_marker(line))
            continue
        marker = match.group(2)
        expected = match.group(1) + marker + " " + "-" * (LINE_LIMIT - len(match.group(1)) - len(marker) - 1)
        name = lines[number + 1] if number + 1 < len(lines) else ""
        if line != expected:
            report.add(path, number + 1, "section",
                       "a section's rule is `%s ` and dashes out to column %d" % (marker, LINE_LIMIT))
        elif not re.match(r"^[ \t]*%s \S" % re.escape(marker), name) or SECTION_RULE.match(name):
            report.add(path, number + 1, "section",
                       "a section's rule is followed by its name, `%s Name`, on the next line. Name the section, "
                       "or remove the rule" % marker)
        elif number + 2 < len(lines) and SECTION_RULE.match(lines[number + 2]):
            closing.add(number + 2)
            report.add(path, number + 3, "section", "a section has a rule above its name only; remove this one")


def match_marker(line):
    return "#" if line.lstrip().startswith("#") else "//"


def check_allocation(report, path, text):
    """Reports ordinary new and delete, which need no include, so the header allowlist cannot catch them. The managed
    layer constructs and destroys in place, through pr/construct.h's placement form, and is exempt."""
    if is_managed_header(path):
        return
    code = mask_non_code(text)
    for match in re.finditer(r"^[ \t]*#[ \t]*include[^\n]*", code, re.M):
        directive = text[match.start():match.end()]
        if re.search(r'#\s*include\s*[<"]new[>"]', directive):
            report.add(path, line_of(text, match.start()), "allocation",
                       "<new> is forbidden; use pr/alloc.h")

    code = re.sub(r"^[ \t]*#[ \t]*include[^\n]*",
                  lambda m: " " * len(m.group(0)), code, flags=re.M)
    for match in re.finditer(r"\b(new|delete)\b", code):
        if match.group(0) == "delete" and re.search(r"=\s*$", code[max(0, match.start() - 64):match.start()]):
            continue  # A deleted function is not a deallocation expression.
        if path.endswith(".mm") and match.group(0) == "new" and re.match(r"\s*\]", code[match.end():]):
            continue  # [Class new] is an Objective-C message, which Objective-C's own reference counting owns.
        report.add(path, line_of(text, match.start()), "allocation",
                   "%s is forbidden; use alloc<T>/prMemoryFree" % match.group(0))


# The headers of core's managed layer, as they are included: types that construct, copy and destroy their contents,
# which applications and tests use. An implementation in lib/ manages memory explicitly, so it includes none of them.
MANAGED = {"pr/array.h", "pr/blob_ref.h", "pr/construct.h", "pr/defer.h", "pr/function.h", "pr/lock.h", "pr/map.h",
           "pr/print.h", "pr/set.h", "pr/string.h"}


def is_implementation(path):
    """Returns true for a file of a library's implementation: under lib, and not a test."""
    return posix(path).startswith(posix(os.path.join(ROOT, "lib")) + "/") and not is_test(path)


def is_managed_header(path):
    """Returns true for a header of the managed layer, which applications and tests use."""
    return any(posix(path).endswith("/lib/core/cpp/include/" + name) for name in MANAGED)


# The C++ layers that are toolkits for implementations rather than APIs for applications: core's, which every
# implementation is written with, and SIMD's, which an implementation's vector kernels are written with.
TOOLKITS = ("core", "simd")


def is_cpp_api_layer(path):
    """Returns true for a file of a module's C++ API, lib/<module>/cpp, rather than a toolkit (TOOLKITS). A C++ API is
    for applications, and its classes own their state with constructors and destructors, as C++ classes do."""
    match = re.search(r"/lib/([\w/]+)/cpp/", posix(path))
    return match is not None and match.group(1) not in TOOLKITS


# The destructors that an implementation may declare, each of a type that owns nothing: a profiling scope's, which
# records the end of its block (PR_PERF_SCOPE), since a scope that its block ends is what makes profiling quick to add
# and remove.
SCOPE_DESTRUCTORS = ("PerfScope",)


def check_destructors(report, path, text):
    """An implementation manages memory explicitly: an owner resets what it owns, and no type runs code when it goes
    away. So a file of lib declares no destructor, except a header of the managed layer, a file of a C++ layer, and a
    scope that owns nothing (SCOPE_DESTRUCTORS)."""
    if not is_implementation(path) or is_managed_header(path) or is_cpp_api_layer(path):
        return
    code = mask_non_code(text)
    for match in re.finditer(r"^[ \t]*(?:virtual[ \t]+)?(?:\w+::)?~[ \t]*(\w+)[ \t]*\([ \t]*\)", code, re.M):
        if match.group(1) in SCOPE_DESTRUCTORS:
            continue
        report.add(path, line_of(text, match.start(1)), "destructor",
                   "~%s is a destructor; an implementation resets what it owns explicitly" % match.group(1))


def check_managed_includes(report, path, text):
    """The managed layer is for applications and tests. A file of lib includes none of its headers, apart from the
    headers of the layer itself and the files of a C++ layer, which is an API for applications."""
    if not is_implementation(path) or is_managed_header(path) or is_cpp_api_layer(path):
        return
    for match in re.finditer(r'^[ \t]*#[ \t]*include[ \t]*"([^"]+)"', text, re.M):
        if match.group(1) in MANAGED:
            report.add(path, line_of(text, match.start()), "managed-include",
                       "%s is the managed layer's, which applications and tests use" % match.group(1))


ALIASES = ("u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64", "f32", "f64",
           "usize", "isize")


def check_type_names(report, path, text):
    """Types use their standard spellings everywhere. A public C header cannot use an alias, so an alias in the
    implementation would give two names to every type that crosses the boundary."""
    for match in re.finditer(r"(?<![\w:.>])(%s)\b" % "|".join(ALIASES), mask_non_code(text)):
        report.add(path, line_of(text, match.start()), "type-name",
                   "%s is an alias; write the standard type" % match.group(1))


def check_null(report, path, text):
    """A public C header compiles as C and as C++, so its null pointer is PR_NULL: MSVC's NULL is the
    integer 0 in C++, which converts to no pointer where a conditional expression gives it."""
    for match in re.finditer(r"\bNULL\b", mask_non_code(text)):
        line = text[text.rfind("\n", 0, match.start()) + 1:match.start()]
        if not re.match(r"[ \t]*#[ \t]*define[ \t]+PR_NULL\b", line):
            report.add(path, line_of(text, match.start()), "null", "NULL in a public header; write PR_NULL")


def enum_typedefs(text):
    """Returns the fixed-width typedefs that a file declares, which include the names of its enumerations."""
    return set(re.findall(r"^typedef \w+ (\w+);", text, re.M))


def check_enums(report, path, text, typedefs=None):
    """An enumeration whose values share a prefix is a type. A typedef names it right after the block, and its members
    are named for it: `X_A` for a type X, or `XFlag_A` for a set of flags XFlags or for flags that combine with the
    values of X in its own enumeration. A value made of other values of the set is a member of the set, not a separate
    constant. A cast of one of the set's own values to the set's type does nothing, wherever the type is declared.
    `typedefs` are those of every header, or the file's own if it is None. An arm of a conditional is the exception,
    because there the cast gives both arms the set's type."""
    # Another language's source in a string literal, such as a shader's, follows that language's rules.
    # An empty scoped enum of a fixed type is no set of values but an integer type of its own, which no other integer
    # converts to.
    # A named enumeration inside a class or a function breaks the rule as one at namespace scope does.
    for match in re.finditer(r"^[ \t]*enum\s+(?:class\s+)?\w+(?:\s*:\s*\w+)?\s*\{(\};)?", mask_non_code(text), re.M):
        if match.group(1) and "class" in match.group(0):
            continue
        report.add(path, line_of(text, match.start()), "enum-form",
                   "use an anonymous enum followed by a fixed-width typedef")
    for match in re.finditer(r"^enum(?: : \w+)? \{\n((?:    .*\n|\n)*?)\};\n(.*)$", text, re.M):
        names = re.findall(r"^    (\w+)", match.group(1), re.M)
        prefixes = {n.split("_", 1)[0] for n in names if "_" in n}
        if len(names) > 1 and len(prefixes) == 1 and not match.group(2).startswith("typedef"):
            report.add(path, line_of(text, match.start()), "enum-typedef",
                       "enum %s_ has no typedef naming its type" % prefixes.pop())
        typedef = re.match(r"typedef \w+ (\w+);", match.group(2))
        if typedef is None:
            continue
        name = typedef.group(1)
        allowed = (name + "_", name[:-1] + "_") if name.endswith("s") else (name + "_", name + "Flag_")
        for member in names:
            if not member.startswith(allowed):
                report.add(path, line_of(text, match.start()), "enum-member-name",
                           "%s is a member of %s, whose members start %s"
                           % (member, name, " or ".join(allowed)))
    for match in re.finditer(
            r"^(?:static\s+)?(?:const|constexpr)\s+\w+\s+(k\w+)\s*=\s*(\w+)_\w+\s*\|", text, re.M):
        report.add(path, line_of(text, match.start()), "enum-member",
                   "%s combines %s_ values; make it a %s_ member" % (match.group(1), match.group(2),
                                                                     match.group(2)))
    if typedefs is None:
        typedefs = enum_typedefs(text)
    code = mask_non_code(text)
    for match in re.finditer(r"\b(\w+)\((\w+)_\w+\)", code):
        arm = re.search(r"[?:]\s*$", code[:match.start()]) or re.match(r"\s*:", code[match.end():])
        if match.group(1) in typedefs and match.group(1).startswith(match.group(2)) and not arm:
            report.add(path, line_of(text, match.start()), "enum-cast",
                       "%s is already a %s" % (match.group(0), match.group(1)))


def check_cpp_form(report, path, text):
    """C++ is written as C++: `struct X {};` and `inline`, not the C spellings that the public headers need."""
    for match in re.finditer(r"^typedef struct\b|^static inline\b|\bNULL\b", mask_non_code(text), re.M):
        report.add(path, line_of(text, match.start()), "cpp-form",
                   "%s is the C spelling; write it as C++" % match.group(0))


def check_count_of(report, path, text):
    """A fixed-size array's count comes from countOf (pr/count_of.h). Dividing the sizes, or the standard
    library's spelling, would be a second way to say the same thing."""
    code = mask_non_code(text)
    pattern = (r"\bsizeof\s*\(?\s*([\w.:>-]+)\s*\)?\s*/\s*sizeof\s*\(?\s*(?:\*\s*\1|\1\s*\[\s*0\s*\])\s*\)?"
               r"|\bstd::size\s*\(")
    for match in re.finditer(pattern, code):
        report.add(path, line_of(text, match.start()), "count-of",
                   "%s is countOf's; use pr/count_of.h" % match.group(0).strip())


# Parentheses with at most three levels of parentheses inside them.
NESTED_PARENS = r"\([^()]*\)"
for _ in range(3):
    NESTED_PARENS = r"\((?:[^()]|%s)*\)" % NESTED_PARENS

# A cast of what pr/memory.h allocates to a pointer to a type, whose size is the argument: its type, the allocator, and
# the size.
RAW_TYPED_ALLOCATION = re.compile(
    r"static_cast<\s*(?P<type>[\w:]+(?:<[^<>()]*>)?)\s*\*\s*>\s*\(\s*(?P<allocator>prMemoryAlloc(?:Zeroed)?)\s*\("
    r"(?P<size>(?:[^()]|%s)*)\)\s*\)" % NESTED_PARENS)


def outside_parens(expression):
    """Returns `expression` with what each outermost pair of parentheses holds left out."""
    while True:
        stripped = re.sub(r"\([^()]*\)", "", expression)
        if stripped == expression:
            return stripped
        expression = stripped


def wrapped(expression):
    """Returns true if one pair of parentheses holds all of `expression`."""
    return expression.startswith("(") and expression.endswith(")") and outside_parens(expression) == ""


def typed_allocation(match):
    """Returns the call of pr/alloc.h that a raw allocation's match stands for, or None if its size is not one `T` or
    a count of `T`, as a record with a tail of another size is not."""
    type_name = match.group("type")
    zeroed = match.group("allocator") == "prMemoryAllocZeroed"
    size = match.group("size").strip()
    one = r"sizeof\s*\(\s*" + re.escape(type_name) + r"\s*\)"
    if re.fullmatch(one, size):
        return "%s<%s>()" % ("allocZeroed" if zeroed else "alloc", type_name)
    array = re.fullmatch(one + r"\s*\*\s*(?P<after>.+)|(?P<before>.+?)\s*\*\s*" + one, size)
    if array is None:
        return None
    count = (array.group("after") or array.group("before")).strip()
    # Outside parentheses, a count holds only products: an operator that binds as loosely as `*` or more loosely, as a
    # sum, a quotient or a comparison does, makes a size that is not a count of `T`, or one that means another count
    # once it moves into the call. A member access is part of an operand.
    if re.search(r"[/%+\-<>=&|^?:,!]", outside_parens(count).replace("->", ".")):
        return None
    if wrapped(count):
        count = count[1:-1].strip()
    return "%s<%s>(%s)" % ("allocZeroedArray" if zeroed else "allocArray", type_name, count)


def reaches_typed_allocation(path):
    """Returns true for C++ that can include pr/alloc.h: all but core's own sources, beneath the C++ layer that has it,
    and pr/alloc.h itself."""
    relative = os.path.relpath(path, ROOT).replace(os.sep, "/")
    if path.endswith(".c") or relative == "lib/core/cpp/include/pr/alloc.h":
        return False
    return not relative.startswith("lib/core/") or relative.startswith("lib/core/cpp/")


def check_typed_allocation(report, path, text):
    """Storage for a type, or for a count of it, is allocated through pr/alloc.h, which names the type once. Casting
    what pr/memory.h returns is a second way to say the same thing, which may name a size of another type."""
    if not reaches_typed_allocation(path):
        return
    for match in RAW_TYPED_ALLOCATION.finditer(mask_non_code(text)):
        call = typed_allocation(match)
        if call is not None:
            report.add(path, line_of(text, match.start()), "typed-allocation",
                       "%s is %s; use pr/alloc.h" % (re.sub(r"\s+", " ", match.group(0)), call))


# An operand of a rounding: anything on one line, with at most one level of parentheses inside it.
ROUNDED = r"(?:[^()\n]|\([^()\n]*\))+?"

# Rounding a value up to a multiple by hand: `(v + m - 1) / m * m`, `(v + m - 1) & ~(m - 1)`, and the same with a
# literal `m - 1`, as in `(v + 15) / 16 * 16` and `(v + 15) & ~15`.
HAND_ALIGN = re.compile(
    r"\(\s*" + ROUNDED + r"\+\s*(?P<m>[\w.:>()-]+?)\s*-\s*1\s*\)\s*"
    r"(?:/\s*\(?\s*(?P=m)\s*\)?\s*\*\s*\(?\s*(?P=m)\s*\)?|&\s*~\s*\(\s*(?P=m)\s*-\s*1\s*\))"
    r"|\(\s*" + ROUNDED + r"\+\s*(?P<low>\d+)\s*\)\s*/\s*(?P<step>\d+)\s*\*\s*(?P=step)\b"
    r"|\(\s*" + ROUNDED + r"\+\s*(?P<mask>\d+)\s*\)\s*&\s*~\s*(?:\w+\s*\(\s*(?P=mask)u?\s*\)|(?P=mask)u?\b)")


def check_align_up(report, path, text):
    """A value is rounded up to a multiple with alignUp (pr/align.h). Spelling the rounding out is a second way to say
    the same thing, and its mask form is right only for a power of two."""
    if path.endswith("pr/align.h"):
        return
    for match in HAND_ALIGN.finditer(mask_non_code(text)):
        if match.group("step") is not None and int(match.group("low")) + 1 != int(match.group("step")):
            continue
        if match.group("mask") is not None and int(match.group("mask")) & (int(match.group("mask")) + 1) != 0:
            continue
        report.add(path, line_of(text, match.start()), "align-up",
                   "%s rounds up to a multiple; use alignUp from pr/align.h" % match.group(0).strip())


# A PrStringView of a string literal and its length: written as a temporary, or as a declaration's initializer.
LITERAL_VIEW = re.compile(r'\bPrStringView\s*(?:\w+\s*=\s*|\w+\s*)?[({]\s*"((?:[^"\\\n]|\\.)*)"\s*,\s*(\d+)\s*[)}]')


# A PrStringView made of a lone string literal, and the characters around it.
LONE_VIEW = re.compile(r'(\S?)\s*\bPrStringView\s*[({]\s*"(?:[^"\\\n]|\\.)*"\s*[)}]\s*(\S?)')


def check_literal_views(report, path, text):
    """A string literal converts to a PrStringView at compile time, so a view of a whole literal is the literal alone.
    Giving its length as well is a second way to say the same thing, and goes stale when the literal changes, and a
    literal converts where a view is expected without naming the type. A literal that holds a NUL needs its length,
    since the conversion stops at the NUL. An arm of a ternary names the type, since the other arm decides the
    conversion otherwise, and so does a view that is used in place, as a left operand or a range."""
    for match in LITERAL_VIEW.finditer(text):
        decoded = codecs.escape_decode(match.group(1).encode("utf-8"))[0]
        if b"\0" in decoded or len(decoded) != int(match.group(2)):
            continue
        report.add(path, line_of(text, match.start()), "literal-view",
                   'a view of a whole literal is the literal: write the literal where a view is expected, or '
                   'PrStringView{"%s"} where the type must be named' % match.group(1))
    for match in LONE_VIEW.finditer(text):
        before, after = match.group(1), match.group(2)
        if before in ("?", ":") or after not in (",", ")", ";", "}"):
            continue
        report.add(path, line_of(text, match.start() + len(before)), "literal-view",
                   "a literal converts to a view where one is expected; write the literal alone")


# A view built from the data() and size() of one object, such as `PrStringView{name.data(), name.size()}`: the view's
# type, and the object, a name with members and subscripts.
CONTAINER_VIEW = re.compile(
    r"\b(Pr(?:String|Byte)View)\s*[({]\s*([A-Za-z_]\w*(?:(?:\.|->)\w+|\[[^\]\n]*\])*)\.data\(\)\s*,\s*\2\.size\(\)"
    r"\s*[)}]")


def check_container_views(report, path, text):
    """A contiguous run with data() and size() converts to a view implicitly: a run of chars, such as std::string, to a
    PrStringView, and a run of bytes, such as std::vector<uint8_t>, to a PrByteView. Building the view from its data()
    and its size() spells out that conversion, and so does a helper that only returns such a view. Pass the object where
    a view is expected, or name the view's type around it where the type must be named."""
    for match in CONTAINER_VIEW.finditer(mask_non_code(text)):
        view, name = match.group(1), match.group(2)
        report.add(path, line_of(text, match.start()), "container-view",
                   "%s converts to a %s; pass it where a view is expected, or write %s(%s) where the type must be "
                   "named" % (name, view, view, name))


def enclosed_by_braces(code, at):
    """Returns true if the innermost bracket open around offset `at` is a braced initializer's brace, rather than a
    parenthesis, a subscript or a block's brace. A block's brace follows a parenthesis, a statement or a keyword."""
    depth = 0
    for i in range(at - 1, -1, -1):
        c = code[i]
        if c in ")]}":
            depth += 1
        elif c in "([{":
            if depth > 0:
                depth -= 1
                continue
            if c != "{":
                return False
            before = code[:i].rstrip()
            return not (before == "" or before[-1] in "){};" or re.search(r"\b(else|do|try)$", before))
    return False


# A designated initializer whose value is a ternary of two constants, as `.kind = c ? Kind_A : Kind_B`.
CONSTANT_TERNARY = re.compile(r"(?:^|[{,])\s*\.\w+\s*=\s*[^,;{}()?]+\?\s*([A-Za-z_]\w*)\s*:\s*([A-Za-z_]\w*)\s*(?=[,}])",
                              re.M)


# An enum whose typedef names an unsigned type at least as wide as an int: `enum { A }; typedef uint32_t T;`.
WIDE_ENUM = re.compile(r"\benum\s*\{[^{}]*\}\s*;\s*typedef\s+(?:uint32_t|uint64_t)\s+(\w+)\s*;", re.S)


def wide_enum_typedefs(texts):
    """Returns the typedefs of enums whose type is unsigned and at least as wide as an int."""
    return {match.group(1) for text in texts for match in WIDE_ENUM.finditer(mask_non_code(text))}


def check_enum_ternaries(report, path, text, constants, wide):
    """A ternary of two enum constants has the enum's type, whose underlying type MSVC takes to be int. A braced
    initializer rejects narrowing a value that is not a constant, and MSVC rejects the change of sign from an int to
    an unsigned type as wide (C2397). So a designated initializer whose value is such a ternary, of an enum whose type
    is `uint32_t` or `uint64_t`, casts an arm to that type, as `.states = c ? PrSemanticStateFlags(A) : B` does."""
    code = mask_non_code(text)
    for match in CONSTANT_TERNARY.finditer(code):
        kind = constants.get(match.group(1))
        if kind is not None and kind in wide and constants.get(match.group(2)) == kind:
            report.add(path, line_of(text, match.start()), "enum-ternary",
                       "a ternary of %s and %s in a braced initializer narrows on MSVC; cast an arm to %s"
                       % (match.group(1), match.group(2), kind))


# An enum's constants and the typedef that names its type: `enum { A, B }; typedef uint8_t T;`.
ENUM_WITH_TYPEDEF = re.compile(r"\benum\s*(?::\s*\w+\s*)?\{([^{}]*)\}\s*;\s*typedef\s+\w+\s+(\w+)\s*;", re.S)
ENUMERATOR = re.compile(r"(?:^|,)\s*([A-Za-z_]\w*)\s*(?==|,|$)")


def enum_constants(texts):
    """Returns each enum constant that a typedef names the type of, mapped to that typedef."""
    constants = {}
    for text in texts:
        for match in ENUM_WITH_TYPEDEF.finditer(mask_non_code(text)):
            for constant in ENUMERATOR.finditer(match.group(1)):
                constants[constant.group(1)] = match.group(2)
    return constants


CAST = re.compile(r"(?<![\w.>:])(?:static_cast\s*<\s*(\w+)\s*>|(\w+))\s*\(")


def cast_argument(code, open_at):
    """Returns the text between the parenthesis at `open_at` and the one that closes it, or None."""
    depth = 0
    for i in range(open_at, len(code)):
        if code[i] == "(":
            depth += 1
        elif code[i] == ")":
            depth -= 1
            if depth == 0:
                return code[open_at + 1:i]
    return None


def check_redundant_casts(report, path, text, constants):
    """A cast says that a value would not otherwise convert. A constant of an enum converts to the enum's type anywhere,
    except as a ternary's arm, whose other arm may make the ternary an int. A combination of flags by `|` converts to
    the flags' type wherever it is assigned, passed or returned, because the compiler knows that it fits, but a braced
    initializer rejects narrowing any value that is not a constant."""
    code = mask_non_code(text)
    for match in CAST.finditer(code):
        target = match.group(1) or match.group(2)
        if not target or not target[0].isupper():
            continue
        line = text[text.rfind("\n", 0, match.start()) + 1:match.start()]
        if line.lstrip().startswith("#"):
            continue
        argument = cast_argument(code, match.end() - 1)
        if argument is None:
            continue
        operands = [operand.strip() for operand in argument.split("|")]
        if len(operands) == 1:
            # A ternary's arm takes the cast, so that the other arm's type does not make the ternary an int.
            end = match.end() + len(argument) + 1
            before = code[:match.start()].rstrip()
            after = code[end:].lstrip()
            arm = before.endswith("?") or (before.endswith(":") and not before.endswith("::")) or after[:1] == ":"
            redundant = constants.get(operands[0]) == target and not arm
        else:
            simple = all(re.fullmatch(r"[A-Za-z_][\w.]*(?:->\w+)*|0", operand) for operand in operands)
            ours = any(constants.get(operand) == target for operand in operands)
            redundant = (target.endswith("Flags") and simple and ours
                         and not enclosed_by_braces(code, match.start()))
        if redundant:
            report.add(path, line_of(text, match.start()), "redundant-cast",
                       "%s(%s) converts without the cast" % (target, argument.strip()))


def check_auto(report, path, text):
    """A declaration names its type, so that the code says what a value is. `auto` stands only where there is no type
    to name: a lambda, a structured binding, a generic lambda's parameter, and a template parameter that is a value of
    any type."""
    code = mask_non_code(text)
    for match in re.finditer(r"\bauto\b", code):
        after = code[match.end():]
        if re.match(r"\s*\w+\s*=\s*\[", after) or re.match(r"\s*&{0,2}\s*\[", after):
            continue
        line_start = code.rfind("\n", 0, match.start()) + 1
        before = code[line_start:match.start()]
        template = re.match(r"\s*template\s*<", before)
        if template and ">" not in before[template.end():].replace("->", ""):
            continue
        if in_lambda_parameters(code, match.start()):
            continue
        report.add(path, line_of(text, match.start()), "auto", "a declaration names its type instead of auto")


def in_lambda_parameters(code, at):
    """Returns whether `at` is in the parameter list of a lambda."""
    depth = 0
    i = at - 1
    while i >= 0:
        c = code[i]
        if c == ")":
            depth += 1
        elif c == "(":
            if depth == 0:
                return re.search(r"\]\s*(?:<[^<>]*>\s*)?$", code[max(0, i - 200):i]) is not None
            depth -= 1
        elif c in ";{}":
            return False
        i -= 1
    return False


COMPILER_ATTRIBUTES = re.compile(r"\[\[\s*(?:gnu|clang|msvc)::|\b__attribute__\b|\b__declspec\b"
                                 r"|\b_(?:Nullable|Nonnull|Null_unspecified)\b")

# The header that spells the compiler's attributes, as core's macros.
ATTRIBUTE_HEADER = "lib/core/include/pr/base.h"


def check_compiler_attributes(report, path, text):
    """A compiler's own attribute or nullability qualifier is spelled through core's macros (pr/base.h), such as
    PR_NOINLINE and PR_NULLABLE, which give each compiler its spelling, or none. Only that header writes one."""
    if os.path.relpath(path, ROOT).replace(os.sep, "/") == ATTRIBUTE_HEADER:
        return
    code = mask_non_code(text)
    for match in COMPILER_ATTRIBUTES.finditer(code):
        report.add(path, line_of(text, match.start()), "compiler-attribute",
                   "a compiler's attribute is spelled through a macro of pr/base.h, such as PR_NOINLINE or PR_NULLABLE")


# The values that the web platform defines whose text names other implementations: the PDF viewer plugin names
# (html/#pdf-viewer-plugin-names). A literal that holds one names an implementation as the platform fixes, and cites
# nothing.
PLATFORM_VALUES = re.compile(r"Chrome PDF Viewer|Chromium PDF Viewer|Microsoft Edge PDF Viewer|WebKit built-in PDF")

# Other implementations. A CSS vendor prefix, such as -webkit-, is syntax and not a reference.
IMPLEMENTATION = re.compile(r"(?<![-\w.])(Chrome|Chromium|Blink|Safari|WebKit|Firefox|Gecko|Servo|Ladybird|LayoutNG"
                            r"|Yoga|Taffy"
                            r"|ICU|ICU4C|ICU4J|ICU4X"
                            r"|V8|SpiderMonkey|JavaScriptCore|Hermes"
                            r"|Skottie|lottie-web|rlottie|ThorVG|thorvg"
                            r"|Skia|tiny-skia|Cairo|Blend2D|Vello|NanoVG|Direct2D|CoreGraphics|Core Graphics|Quartz"
                            r"|resvg|librsvg"
                            r"|SQLite|LevelDB|RocksDB|LMDB"
                            r"|libjpeg|libpng|font-rs|stb_truetype"
                            r"|Tailwind|tailwindcss)(?![-\w])")

# Matches other implementations as a group, cited for a behavior: "as the browsers do", "all three browsers agree".
IMPLEMENTATIONS = re.compile(r"\b(?:(?:as|like) (?:the |all three |other |major )?(?:browsers|engines)"
                             r"|(?:the|all three|other|major|every) (?:browsers|engines)"
                             r"|(?:every|each|any other|another) (?:browser|engine)(?!'s| object| type| state)"
                             r"|(?:web|other) players)\b", re.IGNORECASE)

# The backends that are the library's own implementations rather than wrappers of another. Their comments cite
# specifications, as the rest of the library's do.
OWN_BACKENDS = ("builtin", "cpu", "fragment", "pdf", "svg", "triangles")


def check_implementation_names(report, path, text):
    """The library's comments and literals cite specifications, not other implementations. The library's behavior is
    its own decision, and what another implementation does belongs to the plan that weighed it. A backend names what it
    wraps. A string literal that is the name alone is a value that the web platform defines, as navigator.product is
    "Gecko", and cites nothing, as does a name in a string literal that is part of such a value (PLATFORM_VALUES)."""
    for start, end, comment in c_literals(text):
        values = [] if comment else [m.span() for m in PLATFORM_VALUES.finditer(text, start, end)]
        for match in IMPLEMENTATION.finditer(text, start, end):
            if not comment and text[start:end] == '"%s"' % match.group(1):
                continue
            if any(value[0] <= match.start() and match.end() <= value[1] for value in values):
                continue
            report.add(path, line_of(text, match.start()), "implementation",
                       "%s is another implementation; state the engine's behavior and its reason" % match.group(1))
        for match in IMPLEMENTATIONS.finditer(text, start, end):
            report.add(path, line_of(text, match.start()), "implementation",
                       "'%s' cites other implementations; state the engine's behavior and its reason" % match.group(0))


# The module words that begin the names of internal functions, as `layoutBlock` and `cssParse` begin with theirs.
MODULE_WORDS = ("layout|css|dom|html|js|kit|ui|draw|text|font|path|svg|lottie|url|image|cpu|sfnt|woff|gpu|app"
                "|fragment|triangles|jpeg|png|gif|brotli|inflate|deflate")

# Matches a name that a comment or a document refers to: a public name (`Pr`, `pr`, `kPr`) wherever it is, and a
# constant (`k`) or an internal function that begins with its module's word where it is cited as a name -- in
# backquotes, alone in parentheses, or called. Elsewhere such a word is as likely to be prose (kHz, textPath).
REFERENCED_NAME = re.compile(r"(?<![-\w./])((?:k?Pr|pr)[A-Z]\w+)(?![-\w])"
                             r"|(?<=[`(])((?:%s|k)[A-Z]\w+)(?=[`)])"
                             r"|(?<![-\w./])((?:%s|k)[A-Z]\w+)(?=\()" % (MODULE_WORDS, MODULE_WORDS))

# Matches a comment, so that the code without them can be read for its names.
COMMENT = re.compile(r"//[^\n]*|/\*.*?\*/", re.S)

# The documents whose names are illustrations rather than references to the code.
ILLUSTRATING_DOCS = ("conventions.md", "technical_writing.md")


def defined_names(paths):
    """Returns every identifier that the code of `paths` uses outside its comments, the words of its string literals
    included, so that a name the code spells only in a table (an element's, a unit's) counts as one it has."""
    names = set()
    for path in paths:
        with open(path, encoding="utf-8") as f:
            names.update(re.findall(r"[A-Za-z_]\w*", COMMENT.sub(" ", f.read())))
    return names


def check_dangling_names(report, path, text, defined):
    """A comment or a document that names a function, type or constant names one that the code has. A rename or a
    removal elsewhere leaves a reference that names nothing, which is drift between files that no compiler sees."""
    if os.path.basename(path) in ILLUSTRATING_DOCS:
        return
    spans = ([(m.start(), m.end()) for m in COMMENT.finditer(text)]
             if not path.endswith(".md") else [(m.start(), m.end()) for m in re.finditer(r"`[^`\n]+`", text)])
    for start, end in spans:
        for match in REFERENCED_NAME.finditer(text, start, end):
            name = match.group(match.lastindex)
            # A name that ends in `*` stands for every name it begins.
            if text.startswith("*", match.end()):
                if any(other.startswith(name) for other in defined):
                    continue
            if name not in defined:
                report.add(path, line_of(text, match.start()), "dangling-name",
                           "%s names nothing in the code; it was renamed or removed" % name)


# The documents whose subject is other implementations, which they name: how a behavior is decided by comparing them,
# how the engine is measured and tested against them, and the backends that wrap them. Every other document states the
# engine's behavior and its reasons, as the library's comments do.
COMPARING_DOCS = ("behavior.md", "performance.md", "testing.md", "draw.md")


def check_doc_implementation_names(report, path, text):
    """A document cites specifications, not other implementations, as check_implementation_names asks of comments."""
    if os.path.basename(path) in COMPARING_DOCS:
        return
    for match in IMPLEMENTATION.finditer(text):
        report.add(path, line_of(text, match.start()), "implementation",
                   "%s is another implementation; state the engine's behavior and its reason" % match.group(1))
    for match in IMPLEMENTATIONS.finditer(text):
        report.add(path, line_of(text, match.start()), "implementation",
                   "'%s' cites other implementations; state the engine's behavior and its reason" % match.group(0))


# Matches a reference from code to one of the repository's own documents, by its name under docs.
DOC_LINK = re.compile(r"\b(?:docs/)?(%s)\.md\b" % "|".join(
    re.escape(os.path.splitext(os.path.basename(p))[0]) for p in glob.glob(os.path.join(ROOT, "docs", "*.md"))))


def check_doc_links(report, path, text):
    """Code refers only to specifications, which a reader reaches by URL. The repository's own documents explain the
    code, and the code does not refer back to them."""
    for match in DOC_LINK.finditer(text):
        report.add(path, line_of(text, match.start()), "doc-link",
                   "%s.md is the repository's own document; state the fact here" % match.group(1))


def check_include_paths(report, path, text):
    """Includes are path-qualified, so that an include names the module that the header comes from. A third-party
    header is named as its checkout names it."""
    for match in re.finditer(r'#include "([^"/]+)"', text):
        if match.group(1) in THIRD_PARTY:
            continue
        report.add(path, line_of(text, match.start()), "include-path",
                   "include %s is not path-qualified" % match.group(1))


# The headers of the dependencies that the build fetches, and the sources that may include each, as fnmatch patterns in
# which * crosses directories: the allocator's wrapper, the bindings and the code that drives them, and the tests. The
# harness's doctest header stands in for doctest's own, so it sorts and is allowed as doctest is (check_test_include).
THIRD_PARTY = {
    "wayland-protocols/fractional-scale-v1-client-protocol.h": ("lib/app/backends/wayland/src/app_wayland.h",),
    "wayland-protocols/pointer-constraints-unstable-v1-client-protocol.h": ("lib/app/backends/wayland/src/app_wayland.h",),
    "wayland-protocols/relative-pointer-unstable-v1-client-protocol.h": ("lib/app/backends/wayland/src/app_wayland.h",),
    "wayland-protocols/viewporter-client-protocol.h": ("lib/app/backends/wayland/src/app_wayland.h",),
    "wayland-protocols/wlr-layer-shell-unstable-v1-client-protocol.h": ("lib/app/backends/wayland/src/app_wayland.h",),
    "wayland-protocols/xdg-activation-v1-client-protocol.h": ("lib/app/backends/wayland/src/app_wayland.h",),
    "wayland-protocols/xdg-output-unstable-v1-client-protocol.h": ("lib/app/backends/wayland/src/app_wayland.h",),
    "wayland-protocols/xdg-shell-client-protocol.h": ("lib/app/backends/wayland/src/app_wayland.h",),
    "tools/harness/test.h": ("lib/*/tests/*", "examples/*/tests/*", "apps/*/tests/*", "tools/*/tests/*",
                             "tools/harness/arimo_font.h", "tools/harness/kit_fixture.h", "tools/harness/test.cpp",
                             "tools/harness/ui_fixture.h", "tools/harness/test_files.cpp"),
    "mimalloc.h": ("lib/core/backends/mimalloc/src/core_mimalloc.cpp",),
    "doctest/doctest.h": DOCTEST_OWNERS,
    "rlottie.h": ("compare/lottie/rlottie_reference.cpp",),
    "wasm3.h": ("compare/wasm/wasm_compare.cpp",),
    "kb_text_shape.h": ("lib/text/backends/kb/src/text_kb.cpp",),
    "vterm.h": ("compare/vterm/libvterm_engine.cpp",),
    "cmark-gfm.h": ("compare/markdown/cmark_gfm_reference.cpp",),
    "cmark-gfm-core-extensions.h": ("compare/markdown/cmark_gfm_reference.cpp",),
    "zstd.h": ("compare/compress/*.cpp",),
    "zlib.h": ("compare/compress/compress_compare.cpp",),
    "brotli/decode.h": ("compare/compress/compress_compare.cpp",),
    "brotli/encode.h": ("compare/compress/compress_compare.cpp",),
    "common/xxhash.h": ("compare/compress/compress_compare.cpp",),
    "hb.h": ("lib/text/backends/harfbuzz/src/text_harfbuzz.cpp",),
    "tree_sitter/api.h": ("lib/syntax/backends/treesitter/src/syntax_treesitter.cpp",),
    "freetype/freetype.h": ("lib/font/backends/freetype/src/font_freetype.cpp", "compare/font/font_compare.cpp"),
    "freetype/ftadvanc.h": ("compare/font/font_compare.cpp",),
    "freetype/ftmm.h": ("lib/font/backends/freetype/src/font_freetype.cpp", "compare/font/font_compare.cpp"),
    "freetype/ftmodapi.h": ("lib/font/backends/freetype/src/font_freetype.cpp",),
    "freetype/ftoutln.h": ("lib/font/backends/freetype/src/font_freetype.cpp", "compare/font/font_compare.cpp"),
    "freetype/ftsizes.h": ("lib/font/backends/freetype/src/font_freetype.cpp",),
    "freetype/tttables.h": ("lib/font/backends/freetype/src/font_freetype.cpp",),
}

DIRECTIVE = re.compile(r"^\s*#\s*(?:if|ifdef|ifndef|elif|else|endif|define|undef)\b")


def check_include_order(report, path, text):
    """Includes form up to five sections, in this order: the file's own header, public headers, internal headers,
    third-party headers, and system headers. The sections are one blank line apart, each sorted, and all quoted except
    the system headers. A directive between two includes, such as a conditional around one, separates them, and
    neither the section checks nor the sort check reads across it. A third-party header is included only where
    THIRD_PARTY allows."""
    relative = os.path.relpath(path, ROOT).replace(os.sep, "/")
    lines = text.split("\n")
    entries = []
    for number, line in enumerate(lines, 1):
        match = INCLUDE.match(line)
        if match:
            entries.append((number, match.group(1), match.group(2).strip()))
    own = own_headers(relative, [name for _, _, name in entries])
    sections = []
    for number, bracket, name in entries:
        section = include_section(name, bracket, own, THIRD_PARTY)
        sections.append(section)
        if name in THIRD_PARTY:
            if bracket == "<":
                report.add(path, number, "include-order", "%s needs quotes" % name)
            if not any(fnmatch.fnmatchcase(relative, place) for place in THIRD_PARTY[name]):
                report.add(path, number, "include-order", "%s is not included here" % name)
        elif section == 4 and name.startswith("pr/"):
            report.add(path, number, "include-order", "%s needs quotes" % name)
    for (a, b) in zip(range(len(entries)), range(1, len(entries))):
        number, bracket, name = entries[a]
        next_number, next_bracket, next_name = entries[b]
        spanned = lines[number:next_number - 1]
        if any(DIRECTIVE.match(line) for line in spanned):
            continue
        if any(line.strip() for line in spanned):
            report.add(path, number + 1, "include-order", "text between includes")
            continue
        section, next_section = sections[a], sections[b]
        if len(spanned) > 1:
            report.add(path, next_number, "include-order",
                       "more than one blank line before %s" % next_name, fix=INCLUDES)
        elif spanned and next_section <= section:
            report.add(path, next_number, "include-order", "%s belongs with %s"
                       % (next_name, INCLUDE_SECTIONS[section]), fix=INCLUDES)
        elif not spanned and next_section != section:
            report.add(path, next_number, "include-order", "%s needs a blank line between %s and %s"
                       % (next_name, INCLUDE_SECTIONS[section], INCLUDE_SECTIONS[next_section]), fix=INCLUDES)
        elif not spanned and section == 0:
            if own.index(next_name) < own.index(name):
                report.add(path, next_number, "include-order",
                           "%s belongs before %s" % (next_name, name), fix=INCLUDES)
        elif not spanned and include_sort_key(next_name, next_bracket) <= include_sort_key(
                name, bracket):
            report.add(path, next_number, "include-order",
                       "%s is out of order after %s" % (next_name, name), fix=INCLUDES)


def declarations(text):
    """Returns the function names declared at namespace scope, in order."""
    return [m.group(1) for m in SIGNATURE.finditer(text) if m.group(2) == ";"]


def definitions(text):
    """Returns the function names defined at namespace scope, in order, skipping file-local helpers."""
    names = []
    for match in SIGNATURE.finditer(text):
        if match.group(2) != "{":
            continue
        if match.group(0).lstrip().startswith("static"):
            continue
        names.append(match.group(1))
    return names


def check_defined(report, headers, sources, texts):
    """Every function that a header declares is defined, so the header promises nothing that a caller cannot link
    against. An inline function may be defined later in a header. A name with no capital, such as strlen, belongs to
    the platform, as does a compiler's intrinsic, whose name starts with an underscore."""
    defined = set()
    for path in sources + headers:
        defined.update(definitions(texts[path]))
    for path in headers:
        for match in SIGNATURE.finditer(texts[path]):
            if (match.group(2) == ";" and match.group(1) not in defined
                    and match.group(1) != match.group(1).lower() and not match.group(1).startswith("_")
                    and not match.group(0).startswith("typedef")
                    and re.search(r"\b%s\s*\(" % match.group(1), match.group(0))
                    and not re.search(r"\(\s*\*", match.group(0))):
                report.add(path, line_of(texts[path], match.start()), "undefined",
                           "%s is declared and never defined" % match.group(1))


# A type's lifetime follows one of two vocabularies. Either its caller destroys it (Create/Destroy),
# or its holders share it (Create/Retain/Release). The name says which.
LIFETIME = re.compile(r"\b([a-z]+[A-Z]\w*?)(Destroy|Retain|Release|Free|Ref|Unref|AddRef|Dispose)\s*\(")


def check_lifetime(report, paths, texts):
    """The lifetime functions that the headers declare for each type are Destroy alone, or Retain and Release
    together. A function is one of a type's if its first parameter is a pointer to the type that it names, so freeing
    raw memory (prMemoryFree) is not."""
    verbs = {}
    for path in paths:
        for match in LIFETIME.finditer(texts[path]):
            if SIGNATURE.match(texts[path], texts[path].rfind("\n", 0, match.start()) + 1) is None:
                continue
            name = match.group(1)
            first = texts[path][match.end():].split(",")[0].split(")")[0]
            if not re.search(r"\b%s%s\s*\*" % (name[0].upper(), re.escape(name[1:])), first):
                continue
            verbs.setdefault(match.group(1),
                             []).append((match.group(2), path, line_of(texts[path], match.start())))
    for name, found in sorted(verbs.items()):
        kinds = {verb for verb, _, _ in found}
        for verb, path, line in found:
            if verb not in ("Destroy", "Retain", "Release"):
                problem = ("%s%s is no lifetime function: a type has Destroy, or Retain and Release"
                           % (name, verb))
            elif verb != "Destroy" and "Destroy" in kinds:
                problem = ("%s has Destroy and %s: a type has Destroy, or Retain and Release"
                           % (name, verb))
            elif verb != "Destroy" and not {"Retain", "Release"} <= kinds:
                problem = "%s has %s alone: Retain and Release come together" % (name, verb)
            else:
                continue
            report.add(path, line, "lifetime", problem)


# Matches the functions that make or end a handle, which name the handle: pr<Handle>Create..., Destroy, Retain,
# Release, Begin and End.
HANDLE_LIFETIME = re.compile(r"\bpr([A-Z]\w*?)(Create\w*|Destroy|Retain|Release|Begin|End)\s*\(")

def public_module(path):
    """Returns the module that a public header belongs to: the directory that holds its include tree."""
    return posix(path).split("/include/")[0]


# Matches a record of functions, which a backend's state starts with. Its first member destroys the backend.
RECORD = re.compile(r"^struct Pr(\w+) \{\s*void \(\*(?:PR_NULLABLE )?destroyFn\)\(Pr(\w+)\*", re.M)


def public_handles(paths, texts):
    """Returns the handles of the public headers, by name without the Pr prefix, each with its module: the types with
    lifetime functions, and the records of functions that backends start with."""
    handles = {}
    for path in paths:
        code = mask_non_code(texts[path])
        for match in HANDLE_LIFETIME.finditer(code):
            handles.setdefault(match.group(1), public_module(path))
        for match in RECORD.finditer(code):
            if match.group(1) == match.group(2):
                handles.setdefault(match.group(1), public_module(path))
    return handles


def check_backend_names(report, paths, texts):
    """An interface's record is named for what callers hold, never `Backend`. A backend's own header declares the
    function that makes the record, pr<Interface><Backend>Create, named for the backend's directory,
    lib/<interface>/backends/<backend>. Only the record is the backend: any
    other handle of its interface that a backend makes, as a family of core's makes a PrBlob, is named for what it
    does."""
    handles = public_handles(paths, texts)
    records = set()
    for path in paths:
        records.update(m.group(1) for m in RECORD.finditer(mask_non_code(texts[path])) if m.group(1) == m.group(2))
    for path in paths:
        text = texts[path]
        code = mask_non_code(text)
        for match in re.finditer(r"\btypedef struct (Pr\w*Backend)\b", code):
            report.add(path, line_of(text, match.start()), "backend-name",
                       "%s is named for its role, not Backend" % match.group(1))
        backend = backend_of(path)
        if backend is None:
            continue
        for match in MAKES.finditer(code):
            name = match.group(2)
            made = [match.group(1)] if match.group(1) else []
            made += [m.group(1) for m in OUT_HANDLE.finditer(match.group(3))]
            for made_type in made:
                if made_type not in records or handles.get(made_type) not in interfaces_of(backend):
                    continue
                expected = "pr" + backend_file_prefix(backend).replace("_", "") + "create"
                if name.lower() != expected:
                    report.add(path, line_of(text, match.start()), "backend-name",
                               "%s makes a Pr%s, so it is named like %s" % (name, made_type, expected))


# The libraries that may include each other's implementation headers: the web engine's, for now.
SHARED_IMPLEMENTATION = ("lib/css/", "lib/dom/", "lib/html/", "lib/mathml/", "lib/svg/", "lib/xhr/")

# The directories of applications. An application's files include each other by their paths from the root, such as
# apps/<name>/<header>.
APPLICATIONS = ("examples/", "apps/")


def check_private_includes(report, path, text):
    """A library reaches another through its public headers, never through its implementation (`<module>/src/`) or its
    tests (`<module>/tests/`). Its own tests, bindings and backends sit inside it, and the libraries under
    SHARED_IMPLEMENTATION share their implementations. A backend reaches what its interface's backends share
    (lib/<interface>/backends/shared)."""
    relative = os.path.relpath(path, ROOT).replace(os.sep, "/")
    for match in re.finditer(r'^#include "((?:[\w]+/)+?)src/[^"]+"', text, re.M):
        module = "lib/" + match.group(1)
        if relative.startswith(module):
            continue
        shared = re.match(r"lib/(\w+)/backends/shared/$", module)
        if shared is not None and re.match(r"lib/%s/backends/" % shared.group(1), relative):
            continue
        if relative.startswith(SHARED_IMPLEMENTATION) and module.startswith(SHARED_IMPLEMENTATION):
            continue
        report.add(path, line_of(text, match.start()), "private-include",
                   "%s reaches into %s's implementation; include its public headers" % (relative, module[:-1]))
    # A module's tests are as private as its implementation, with no library that shares them, except that a codec's
    # tests read the fixtures of the format library that it adapts: lib/<interface>/backends/<format>/tests reads
    # lib/<format>/tests. An application's tests are private in the same way. An application includes them by their
    # paths from the root.
    codec = re.match(r"lib/\w+/backends/(\w+)/tests/", relative)
    for match in re.finditer(r'^#include "((?:[\w]+/)+?)tests/[^"]+"', text, re.M):
        owner = match.group(1)
        module = owner if owner.startswith(APPLICATIONS) else "lib/" + owner
        if codec is not None and module == "lib/%s/" % codec.group(1):
            continue
        if not relative.startswith(module):
            report.add(path, line_of(text, match.start()), "private-include",
                       "%s reaches into %s's tests; what they share with others belongs in tools" % (relative,
                                                                                                     module[:-1]))


def binding_layer(path):
    """Returns the lib/js layer that a file belongs to, as <module>/js/ or <module>/js_cpp/ in include form, or None.
    lib/js's own C++ layer is one, as js/js_cpp/."""
    match = re.search(r"(?:^|/)lib/((?:\w+/)+?js(?:_cpp)?/)", posix(path))
    return match.group(1) if match is not None else None


def check_binding_includes(report, path, text):
    """A binding reaches every module through its public API, its own module's too. It includes public headers, which
    include the language layers of core and of other modules, and its own layer's implementation, never a module's
    implementation. Its tests also include the test harness, and the files and the clock that every test reads with."""
    layer = binding_layer(path)
    harness = ("tools/harness/test.h", "tools/harness/test_files.h", "tools/harness/harness_clock.h")
    for match in re.finditer(r'^#include "([^"]+)"', text, re.M):
        header = match.group(1)
        if not (header.startswith("pr/") or header.startswith(layer) or header in harness):
            report.add(path, line_of(text, match.start()), "binding-include",
                       "a binding includes %s, which is not public API" % header)


def backend_of(path):
    """Returns the backend that a file belongs to, as lib/<interface>/backends/<backend>, or None."""
    parts = os.path.relpath(path, ROOT).replace(os.sep, "/").split("/")
    if len(parts) > 4 and parts[0] == "lib" and parts[2] == "backends":
        return "/".join(parts[:4])
    return None


def backend_file_prefix(backend):
    """Returns the prefix of a backend's file names, <interface>_<backend>."""
    parts = backend.split("/")
    return parts[1] + "_" + parts[3]


def interfaces_of(backend):
    """Returns the modules that a backend may implement, as absolute paths: its interface, and a backend of that
    interface whose name its name extends, as fragment_metal extends fragment."""
    parts = backend.split("/")
    words = parts[3].split("_")
    found = [os.path.join(ROOT, "lib", parts[1])]
    found += [os.path.join(ROOT, "lib", parts[1], "backends", "_".join(words[:i])) for i in range(1, len(words))]
    return [posix(module) for module in found]


# Patterns for a declaration that makes a handle. MAKES matches the declaration, which returns a pointer to the handle
# or writes one through `out`, and OUT_HANDLE matches an `out` parameter of a handle.
MAKES = re.compile(r"^(?!\s)(?!typedef)(?:const\s+)?(?:Pr(\w+)\s*\*\s*(?:PR_NULLABLE\s+)?)?[\w ]*?\b(pr[A-Z]\w*)\("
                   r"([^;{]*?)\)\s*;", re.M)
OUT_HANDLE = re.compile(r"(?:const\s+)?Pr(\w+)\s*\*\s*PR_NULLABLE\s*\*\s*PR_NONNULL\s+out\b")


def check_creators(report, paths, texts):
    """A handle that its caller destroys is made by its Create or Begin function, because every lifetime function is
    named for the handle that it makes or ends. A function named Create makes the handle that it is named for, and
    every opaque type is a handle here, so a member that makes one is the handle's Create, as Document's createElement
    is prDomElementCreate. A record of functions is instead made by its backends' constructors, whose names extend the
    record's, as prStorageDiskCreate makes a PrStorage.

    A handle with Destroy is made by Create, used any number of times, and destroyed, so that an operation that
    produces one fills a handle that its caller made and can reuse, rather than making a new one for each call."""
    opaque = set(public_handles(paths, texts))
    for path in paths:
        opaque.update(re.findall(r"^typedef struct Pr(\w+) Pr\1;", mask_non_code(texts[path]), re.M))
    records = set()
    for path in paths:
        records.update(m.group(1) for m in RECORD.finditer(mask_non_code(texts[path])) if m.group(1) == m.group(2))
    made = {}
    for path in paths:
        code = mask_non_code(texts[path])
        for match in MAKES.finditer(code):
            name, parameters = match.group(2), match.group(3)
            types = [match.group(1)] if match.group(1) else []
            types += [m.group(1) for m in OUT_HANDLE.finditer(parameters)]
            for made_type in types:
                made.setdefault(made_type, set()).add(name)
                creator = re.match(r"pr(\w+?)(Create|Begin)", name)
                if (creator is not None and not creator.group(1).startswith(made_type) and made_type in opaque
                        and made_type not in records and not backend_of(path)):
                    report.add(path, line_of(texts[path], match.start()), "creator",
                               "%s makes a Pr%s, so it is named pr%s%s..." % (name, made_type, made_type,
                                                                             creator.group(2)))
        for match in re.finditer(r"^void\s+pr(\w+)Destroy\(", code, re.M):
            handle = match.group(1)
            if handle in records:
                continue
            if not any(re.match(r"pr%s(Create|Begin)" % handle, f) for f in made.get(handle, ())):
                if not re.search(r"\bpr%s(Create|Begin)\w*\(" % handle, "\n".join(texts[p] for p in paths)):
                    report.add(path, line_of(texts[path], match.start()), "creator",
                               "Pr%s has Destroy but no Create or Begin that makes it: an operation that "
                               "produces one fills a Pr%s that its caller made and reuses" % (handle, handle))


def check_shared_includes(report, path, text):
    """What an interface's backends share, lib/<interface>/backends/shared, is theirs alone: only the backends of that
    interface include its headers (pr/<interface>_shared_*.h). Clients see the interface."""
    relative = os.path.relpath(path, ROOT).replace(os.sep, "/")
    for match in re.finditer(r'^#include "pr/((\w+?)_shared(?:_\w+)?)\.h"', text, re.M):
        interface = match.group(2)
        if not re.match(r"lib/%s/backends/" % re.escape(interface), relative):
            report.add(path, line_of(text, match.start()), "shared-include",
                       "pr/%s.h is shared by the backends of lib/%s, and only they include it"
                       % (match.group(1), interface))


def check_backend_includes(report, path, text):
    """A backend reaches its interface, and every other module, through the public API. It includes public headers,
    which include core's C++ layer, never another module's implementation, except what its interface's backends share
    (lib/<interface>/backends/shared). A backend's tests also reach what its interface's tests share with them
    (lib/<interface>/tests), as the interface's own tests run on every backend, the fixtures of the format library
    that a codec adapts (lib/<format>/tests), and what every test shares (tools/harness)."""
    own = backend_of(path)[len("lib/"):] + "/"
    interface = own.split("/")[0]
    allowed = ("pr/", own, interface + "/backends/shared/")
    if "/tests/" in os.path.relpath(path, ROOT).replace(os.sep, "/"):
        allowed += (interface + "/tests/", own.split("/")[2] + "/tests/", "tools/harness/")
    for match in re.finditer(r'^#include "([^"]+)"', text, re.M):
        header = match.group(1)
        if not (header.startswith(allowed) or header in THIRD_PARTY):
            report.add(path, line_of(text, match.start()), "backend-include",
                       "a backend includes %s, which is not public API" % header)


# The modules that only programs use, beside the backends and selectors: a font bundle is the fonts that a program
# ships, so a library that shows text takes its fonts from its caller's set.
PROGRAM_MODULES = ("font_bundle",)


@functools.cache
def program_headers():
    """Returns the headers that only programs and tests include, by name, each with the directories whose files include
    it too: a backend's pr/<name>.h its backend's and its module's selector's, a selector's its own, and a header of a
    module of PROGRAM_MODULES its module's. What an interface's backends share is not a backend."""
    found = {}
    for header in glob.glob(os.path.join(ROOT, "lib/*/backends/*/include/pr/*.h")):
        parts = os.path.relpath(header, ROOT).replace(os.sep, "/").split("/")
        if parts[3] != "shared":
            found[parts[-1]] = ("lib/%s/backends/%s/" % (parts[1], parts[3]), "lib/%s/select/" % parts[1])
    for header in glob.glob(os.path.join(ROOT, "lib/*/select/include/pr/*.h")):
        parts = os.path.relpath(header, ROOT).replace(os.sep, "/").split("/")
        found[parts[-1]] = ("lib/%s/select/" % parts[1],)
    for module in PROGRAM_MODULES:
        for header in glob.glob(os.path.join(ROOT, "lib", module, "include/pr/*.h")):
            found[os.path.basename(header)] = ("lib/%s/" % module,)
    return found


def check_program_headers(report, path, text, headers):
    """A library never chooses what a program is made of, so that a program chooses each backend, or brings its own,
    and the fonts that it ships (README.md). A library takes its objects from its caller and reaches them through their
    interfaces. So only programs, tests and the directories that program_headers names include a backend's header, a
    selector's or a program module's. A test is a host, so it is not checked. Core binds its platform's backends at
    compile time instead (lib/core/src/config.h, PR_USER_CONFIG), as a call through a table of functions would cost too
    much for an operation as small as locking a mutex, so its own files are not checked either."""
    relative = os.path.relpath(path, ROOT).replace(os.sep, "/")
    if relative.startswith("lib/core/"):
        return
    for match in re.finditer(r'^#include "pr/([^"]+)"', text, re.M):
        owners = headers.get(match.group(1))
        if owners is None or relative.startswith(owners):
            continue
        report.add(path, line_of(text, match.start()), "program-header",
                   "pr/%s is %s's, which only programs include; a library takes the object from its caller" %
                   (match.group(1), owners[0][:-1]))


@functools.cache
def header_home(path):
    """Returns the module directory and basename of a file. For a header, they are those of the source that defines
    what the header declares."""
    path = posix(path)
    root = path.split("/include/")[0] if "/include/" in path else os.path.dirname(path)
    if "/include/" not in path and root.endswith(("/src", "/tests", "/js")):
        root = os.path.dirname(root)
    return root, os.path.splitext(os.path.basename(path))[0]


# The words that end the name of a source that implements its header for one platform.
PLATFORM_WORDS = ("posix", "windows", "apple")


def check_homes(report, headers, sources, texts):
    """A header's functions are defined in the source with the same basename, in its module, so a reader finds a
    definition by its header's name."""
    homes = {}
    for path in sources:
        module = header_home(path)[0]
        base = os.path.splitext(os.path.basename(path))[0]
        # A generated source pairs with the hand-written header whose name its name extends, as unicode_data pairs
        # with unicode.
        bases = [base] + (["_".join(base.split("_")[:i]) for i in range(1, base.count("_") + 1)]
                          if is_generated(texts[path]) else [])
        # A header that each platform implements in a source of its own pairs with each of them, as
        # net_sockets_platform_posix pairs with net_sockets_platform.
        platform = re.match(r"(\w+)_(?:%s)$" % "|".join(PLATFORM_WORDS), base)
        if platform is not None:
            bases.append(platform.group(1))
        for name in definitions(texts[path]):
            homes.setdefault(name, set()).update((module, b) for b in bases)
    for path in headers:
        home = header_home(path)
        text = texts[path]
        for match in SIGNATURE.finditer(text):
            name = match.group(1)
            if match.group(2) == ";" and name in homes and home not in homes[name]:
                report.add(path, line_of(text, match.start()), "home",
                           "%s is defined in %s, not %s"
                           % (name, sorted(homes[name])[0][1], home[1]))


# The tags that each module owns, where they are not the one tag of its directory's name. The vocabulary modules, whose
# types appear in other modules' signatures more than in their own, own a tag for each vocabulary. A numeric variant,
# as PrIRect is of PrRect, is a tag of its own.
TAGS = {
    "lib/core": ("Adler32", "Ascii", "Base64", "Blob", "ByteView", "Condition", "Core", "Crash", "Crc32",
                 "DVec2", "Environment", "F32", "F64", "Fail", "FilePath", "Float16", "Hash", "I64", "IVec2", "Mem",
                 "Memory", "Mutex", "Notifier", "Perf", "Pixel", "Pixels", "Random", "RawString", "StackTrace", "Status",
                 "Stdio", "String", "TextBuffer", "Thread", "Time", "U64", "UVec2", "Utf8", "Vec2", "Vec3", "Vmem", "Wtf8",
                 "Xxh64"),
    "lib/date_time": ("DateTime", "TimeZone"),
    "lib/geom": ("Affine2", "Affine4", "Corner", "DAffine2", "DMatrix3", "DMatrix4", "IRect", "Matrix3", "Matrix4",
                 "Rect"),
    "lib/locale": ("Calendar", "CaseFirst", "Collation", "HourCycle", "Language", "Locale", "MeasurementSystem",
                   "NumberingSystem", "Region", "Script"),
    "lib/webidl": ("WebIdl",),
    "lib/websocket": ("WebSocket",),
    "lib/webview": ("WebView",),
    "lib/mathml": ("MathMl",),
    "lib/icons": ("Icon",),
    "lib/resource": ("Resource", "Resources"),
}

# The vocabulary modules, whose headers declare names of several tags rather than of their own.
VOCABULARY = ("lib/core", "lib/geom", "lib/locale")


def tag_module(path):
    """Returns the module that owns the names in a public header. The names of a backend or a selector belong to the
    module of its interface."""
    module = os.path.relpath(public_module(path), ROOT).replace(os.sep, "/")
    return re.split(r"/backends/", module)[0].removesuffix("/select")


def module_tags(module):
    """Returns the tags that `module` owns. A lib/js layer and its C++ toolkit own their module's tags before Js."""
    if module in TAGS:
        return TAGS[module]
    if module == "lib/js/js_cpp":
        return module_tags("lib/js")
    if (module.endswith("/js") or module.endswith("/js_cpp")) and module != "lib/js":
        return tuple(tag + "Js" for tag in module_tags(os.path.dirname(module)))
    return ("".join(word.capitalize() for word in module.split("/")[-1].split("_")),)


def macro_spelling(tag):
    """Returns `tag` as a macro spells it: ByteView as BYTE_VIEW."""
    return re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", tag).upper()


# Patterns for the names that a public header declares: typedefs, function pointer typedefs, the tags of structures and
# enumerations, enumerations' members, functions, constants and macros.
DECLARED_NAME = (re.compile(r"\btypedef\b[^;(]*?\b(\w+)\s*;"),
                 re.compile(r"\btypedef\b[^;]*?\(\s*\*\s*(\w+)\s*\)"),
                 re.compile(r"\b(?:struct|union|enum)\s+(\w+)\s*[{:]"),
                 re.compile(r"^(?!typedef\b|return\b|#)[A-Za-z_][\w \t*]*?[\s*](\w+)\s*\(", re.M),
                 re.compile(r"^(?:static\s+const|PR_CONSTANT)\b[^=;(]*?\b(\w+)\s*=", re.M),
                 re.compile(r"^[ \t]*#\s*define\s+(\w+)", re.M))
ENUM_BODY = re.compile(r"\benum\b[^{;]*\{([^}]*)\}")


def declared_public_names(code):
    """Returns the prefixed names that the masked code of a public header declares, each with its offset."""
    found = []
    for pattern in DECLARED_NAME:
        found += [(m.group(1), m.start(1)) for m in pattern.finditer(code)]
    for body in ENUM_BODY.finditer(code):
        found += [(m.group(1), body.start(1) + m.start(1))
                  for m in re.finditer(r"(?:^|,)\s*(\w+)", body.group(1))]
    return [(name, at) for name, at in found if re.match(r"(?:Pr|pr|kPr)[A-Z]|PR_[A-Z]", name)]


def check_tags(report, paths, texts):
    """Every public name begins with a tag that its module owns, as a whole word, and each tag has one owner, so that a
    name leads to its module. A name is read by the longest tag that it begins with, so that a module cannot declare
    names under a tag that another module's tag begins with, as lib/font cannot declare PrFontBundle names. Core's
    macros, the annotations of every header, are PR_ alone."""
    owners = {}
    for path in paths:
        module = tag_module(path)
        for tag in module_tags(module):
            if owners.setdefault(tag, module) != module:
                report.add(path, 1, "tag", "%s and %s both own the tag %s" % (owners[tag], module, tag))
    tags = sorted(owners, key=len, reverse=True)
    for path in paths:
        module = tag_module(path)
        text = texts[path]
        for name, at in sorted(set(declared_public_names(mask_non_code(text)))):
            macro = name.startswith("PR_")
            if macro and module == "lib/core":
                continue
            rest = name[3:] if macro else re.sub(r"^(?:kPr|Pr|pr)", "", name)
            tag = next((t for t in tags
                        if re.match(r"%s(?![%s])" % (re.escape(macro_spelling(t) if macro else t),
                                                     "A-Z" if macro else "a-z"), rest)), None)
            if tag is None:
                report.add(path, line_of(text, at), "tag", "%s begins with no module's tag; %s owns %s"
                           % (name, module, ", ".join(module_tags(module))))
            elif owners[tag] != module:
                report.add(path, line_of(text, at), "tag",
                           "%s has the tag %s, which %s owns" % (name, tag, owners[tag]))


# The modules whose handles present Web IDL interfaces, and so name their members as Web IDL does, Get included.
WEB_IDL = ("lib/canvas", "lib/css", "lib/dom", "lib/html", "lib/mathml", "lib/svg", "lib/url", "lib/webidl")

# The public names that a header of a C++ layer declares outside its namespace, because C++ requires them there: the tag
# of core's placement form of new (pr/construct.h), which a global operator new takes.
CPP_GLOBAL_NAMES = ("PrPlacementTag",)


def check_function_names(report, paths, texts):
    """A public function is named for its subject and what it does to it. A getter is named for what it returns, with
    no Get, except a Web IDL member, which keeps its interface's name. A lookup from another form is From<Source>, so
    `Of` and `Named` end no name: prLocaleFromTag, not prLocaleOf, and prFontFamilyFromName, not prFontFamilyNamed."""
    for path in paths:
        module = tag_module(path)
        text = texts[path]
        for match in SIGNATURE.finditer(mask_non_code(text)):
            name = match.group(1)
            if not name.startswith("pr"):
                continue
            words = re.findall(r"[A-Z][a-z0-9]*", name)
            if words[-1] in ("Of", "Named"):
                report.add(path, line_of(text, match.start(1)), "function-name",
                           "%s ends in %s: a lookup from another form is ...From<Source>, and a getter is named for "
                           "what it returns" % (name, words[-1]))
            elif "Get" in words and module not in WEB_IDL:
                report.add(path, line_of(text, match.start(1)), "function-name",
                           "%s has Get: a getter is named for what it returns" % name)


# The words that a module owns besides its tags: the formats that its implementation reads, whose names identify the
# module as surely as its tag does.
FORMAT_WORDS = {
    "lib/text": ("ot", "aat"),
    "lib/font": ("sfnt", "cff", "colr", "glyf", "hvgl", "woff"),
    "lib/image": ("png", "gif", "jpeg", "ico", "tiff", "emjc"),
    "lib/webp": ("vp8", "vp8l"),
    "lib/compress": ("inflate", "deflate", "brotli", "lzfse"),
}


def module_words(path):
    """Returns the words that begin the names an internal header of `path` declares: its module's tags, the format
    words that the module owns, `js` in a binding, and a backend's own name."""
    relative = os.path.relpath(path, ROOT).replace(os.sep, "/")
    module = re.split(r"/(?:backends|src|tests|js|js_cpp|cpp)/", relative)[0]
    words = [tag.lower() for tag in module_tags(module)] + list(FORMAT_WORDS.get(module, ()))
    backend = re.search(r"/backends/(\w+)/", relative)
    if backend is not None:
        words.append(backend.group(1).replace("_", ""))
    if any("/%s/" % layer in relative for layer in ("js", "js_cpp")):
        words.append("js")
    return words


def begins_with_word(name, words):
    """Returns true if `name` begins with one of `words`, ignoring case, as a whole word."""
    return any(name[:len(w)].lower() == w and (len(name) == len(w) or not name[len(w)].islower()) for w in words)


def check_module_words(report, path, text):
    """Every module's implementation shares pr_impl, so a function or a type that an internal header declares at
    namespace scope begins with a word of its module (module_words), as layoutBlock and CssValue do, and two modules
    cannot declare the same name. A source's own names live in its anonymous namespace and need none."""
    words = module_words(path)
    code = mask_non_code(text)
    found = [(m.group(1), m.start(1)) for m in SIGNATURE.finditer(code)
             if m.group(1)[0].islower() and not m.group(1).startswith(("pr", "operator"))
             and m.group(1) not in ("void", "bool", "static_assert", "sizeof", "decltype", "alignof")]
    found += [(m.group(1), m.start(1)) for m in
              re.finditer(r"^(?:struct|enum class|enum|union|using)\s+([A-Z]\w*)\b(?!\s*;)", code, re.M)]
    for name, at in found:
        if not name.startswith("Pr") and not begins_with_word(name, words):
            report.add(path, line_of(text, at), "module-word",
                       "%s begins with none of its module's words: %s" % (name, ", ".join(words)))


def check_header_names(report, paths, texts):
    """A public header is named for the tag of the names that it declares: pr/<tag>.h for a module's main header, and
    pr/<tag>_<topic>.h for the others. The names of a backend's headers start with its directories,
    <interface>_<backend>. An umbrella header declares nothing: its code is only the includes of the module's other
    headers."""
    for path in paths:
        code = mask_non_code(texts[path])
        if all(re.fullmatch(r"\s*(#pragma once|#include\s.*)?\s*", line) for line in code.splitlines()):
            continue
        stem = os.path.basename(path)[:-2]
        module = os.path.relpath(public_module(path), ROOT).replace(os.sep, "/")
        backend = backend_of(path)
        if backend is not None and not (stem + "_").startswith(backend_file_prefix(backend) + "_"):
            report.add(path, 1, "header-name", "a header of %s is named %s_..." % (backend,
                                                                                  backend_file_prefix(backend)))
        if module in VOCABULARY:
            continue
        tag = stem.split("_")[0]
        if not re.search(r"\b[Pp]r%s" % tag, texts[path], re.I):
            report.add(path, 1, "header-name", "%s declares no Pr%s names, the tag its name starts with"
                       % (os.path.basename(path), tag.capitalize()))


def file_module(path):
    """Returns the module that a file belongs to, and the kind of directory that it is in: include, src or tests."""
    parts = os.path.relpath(path, ROOT).replace(os.sep, "/").split("/")
    for index, part in enumerate(parts):
        if part in ("include", "src", "tests"):
            return "/".join(parts[:index]), part
    return os.path.dirname(path), ""


def check_unique_names(report, paths):
    """A basename names a file of one module. Within a module, a public header, an internal header and a source may
    share a basename, as a source shares the name of its headers."""
    seen = {}
    for path in paths:
        module, kind = file_module(path)
        stem, extension = os.path.splitext(os.path.basename(path))
        role = "public" if kind == "include" else "header" if extension == ".h" else "source"
        for other, other_module, other_role in seen.get(stem, []):
            if other_module != module or other_role == role:
                report.add(path, 1, "unique-name", "%s shares its name with %s"
                           % (os.path.basename(path), posix(os.path.relpath(other, ROOT))))
                break
        seen.setdefault(stem, []).append((path, module, role))


def parameter_names(signature):
    """Returns the names of a function signature's parameters, in order, with None for a parameter without a name."""
    start = signature.index("(")
    depth = 0
    for end in range(start, len(signature)):
        depth += {"(": 1, ")": -1}.get(signature[end], 0)
        if depth == 0:
            break
    args = re.sub(r"//[^\n]*|/\*.*?\*/", "", signature[start + 1:end], flags=re.S)
    parts, depth, current = [], 0, ""
    for char in args:
        depth += {"(": 1, "<": 1, "[": 1, ")": -1, ">": -1, "]": -1}.get(char, 0)
        if char == "," and depth == 0:
            parts.append(current)
            current = ""
        else:
            current += char
    parts.append(current)
    names = []
    for part in parts:
        part = part.split("=")[0].strip()
        if not part or part == "void" or part == "...":
            continue
        pointer = re.search(r"\(\s*[*&]\s*(?:PR_\w+\s+)?(\w+)\s*\)", part)
        if pointer:
            names.append(pointer.group(1))
            continue
        part = re.sub(r"\[[^\]]*\]", "", part).strip()
        # A type ending in a pointer or reference, or a qualified type alone, has no name.
        if part.endswith(("*", "&")) or re.fullmatch(r"const\s+[\w:]+", part):
            names.append(None)
            continue
        words = re.findall(r"\w+", part)
        # A lone type, or a type ending in a nullability or other macro, has no name.
        names.append(words[-1] if len(words) > 1 and not re.fullmatch(r"PR_[A-Z_]+|const|unsigned|signed|long|short|"
                                                                      r"int|char|float|double|bool", words[-1])
                     else None)
    return names


def check_parameter_names(report, header_path, header_text, source_path, source_text):
    """A function's definition names its parameters as its declaration does, if the name declares and defines one
    function."""
    declared = {}
    for match in SIGNATURE.finditer(header_text):
        if match.group(2) == ";":
            declared.setdefault(match.group(1), []).append(match.group(0))
    defined = {}
    for match in SIGNATURE.finditer(source_text):
        if match.group(2) == "{":
            defined.setdefault(match.group(1), []).append((match.group(0), line_of(source_text, match.start())))
    for name, signatures in defined.items():
        if len(signatures) != 1 or len(declared.get(name, [])) != 1:
            continue
        here, line = signatures[0]
        there = parameter_names(declared[name][0])
        names = parameter_names(here)
        if len(there) != len(names):
            continue
        for index, (a, b) in enumerate(zip(names, there)):
            if a and b and a != b:
                report.add(source_path, line, "parameter-names",
                           "parameter %d of %s is `%s`, and `%s` in %s" % (index + 1, name, a, b,
                                                                         os.path.basename(header_path)))


def check_correspondence(report, header_path, header_text, source_path, source_text):
    """A declaration and its implementation correspond: same basename, same order."""
    declared = declarations(header_text)
    defined = definitions(source_text)
    if not declared or not defined:
        return

    # Only the declarations that this source actually implements take part, so a header split across several sources
    # still lines up.
    implemented = [name for name in declared if name in defined]
    ordered = [name for name in defined if name in implemented]
    if implemented != ordered:
        report.add(source_path, 1, "correspondence",
                   "definitions are ordered %s but %s declares %s"
                   % (", ".join(ordered[:6]), os.path.basename(header_path),
                      ", ".join(implemented[:6])))


# ----------------------------------------------------------------------------------------------------------------------
# Spec references

WEBREF = os.path.join(ROOT, "third_party", "webref", "ed")

SHORTNAME = r"\b([a-z][a-z0-9]*(?:-[a-z0-9]+)*)"

# Matches a spec reference such as `css-syntax-3/#consume-escaped-code-point`: a spec's shortname and the id of the
# passage. An id may hold balanced parentheses, as in `attribute-value-(double-quoted)-state`, may end in a question
# mark if a closing parenthesis follows, as the ids of Fetch's algorithms named as questions do, and does not end in the
# punctuation of the surrounding sentence. A shortname inside a URL is not a reference. A shortname may hold capitals,
# as SVG2 and DOM-Parsing do.
SPEC_ID = re.compile(r"(?<![\w./:-])([A-Za-z][A-Za-z0-9]*(?:-[A-Za-z0-9]+)*)" +
                     r"/#((?:[A-Za-z0-9_%]|[./:\-](?=[A-Za-z0-9_%(\-])|'(?=[A-Za-z]+-)|\([A-Za-z0-9_.,:%\-]*\)|\?(?=\)))+)")

# Matches the legend of a spec that a file names, `// html - https://html.spec.whatwg.org/...`, whose address may
# end in the id of a passage, which is a reference too.
SPEC_LEGEND = re.compile(r"^// " + SHORTNAME + r" - https?://[^\s#]*(?:#(\S+))?$", re.M)

# Matches a shortname followed by a section number or a quoted name, which a reference does not use, on one line or
# across a comment's line break.
SPEC_OTHER = re.compile(SHORTNAME + r'(?: |\n\s*(?://|#|\*) *)'
                        r'(?:\d+(?:\.\d+)*\b|[A-Z](?:\.\d+)*\b|\\?")')

# The source files a reference can be in, by extension.
SPEC_FILES = (".h", ".hpp", ".c", ".cpp", ".py", ".md", ".js", ".txt")


# The standards that a source names by their own shortname, the one in their address, where webref extracts them under
# another: by their own shortname, webref's.
STANDARD_NAMES = {
    "ecma262": "ecmascript",
}


def standard_names(ids):
    """Returns the ids by shortname with each standard of STANDARD_NAMES also under its own shortname."""
    named = dict(ids)
    for name, extracted in STANDARD_NAMES.items():
        if extracted in ids:
            named[name] = ids[extracted]
    return named


def spec_ids():
    """Returns the ids of every passage of each spec that webref extracts (its headings, its definitions, and the steps
    and other elements that carry an id), by shortname."""
    extracts = os.path.join(WEBREF, "ids")
    if not os.path.isdir(extracts):
        sys.exit("no webref ids at %s; run ./dev.sh fetch webref" % extracts)
    ids = {}
    for file in os.listdir(extracts):
        with open(os.path.join(extracts, file), encoding="utf-8") as f:
            urls = json.load(f)["ids"]
        spec = file[:-len(".json")]
        ids[spec] = without_legacy_ids({urllib.parse.unquote(url[url.index("#") + 1:]) for url in urls if "#" in url},
                                       spec_current_ids(spec))
    ids.update(text_spec_ids())
    return standard_names(ids)


def spec_current_ids(spec):
    """Returns the ids of the headings and the definitions that webref extracts of a spec."""
    current = set()
    for kind, key in (("headings", "headings"), ("dfns", "dfns")):
        path = os.path.join(WEBREF, kind, spec + ".json")
        if os.path.isfile(path):
            with open(path, encoding="utf-8") as f:
                current |= {entry["id"] for entry in json.load(f)[key] if "id" in entry}
    return current


def without_legacy_ids(ids, current):
    """Returns the ids without the legacy ones of a spec that ecmarkup builds, as ECMA-262 is: a section's id is
    `sec-...`, and one that no heading or definition carries is an old id, which the spec keeps for a passage it
    renamed or removed."""
    return {i for i in ids if not i.startswith("sec-") or i in current}


def passage_id(text):
    """Returns the id of a passage that a text spec names by `text`, as a Markdown heading's is made: its text in
    lowercase with each run of spaces made a hyphen and any other character than a letter, a digit or a hyphen
    dropped."""
    return re.sub(r"[^a-z0-9-]", "", re.sub(r"\s+", "-", text.strip().lower()))


def markdown_passages(text):
    """Returns the names of the passages of a Markdown specification: its headings, and its definitions, each written
    `[term](@)`."""
    return re.findall(r"\[([^\]\n]+)\]\(@\)", text) + re.findall(r"^#{1,6} +(.+)$", text, re.M)


def re2_passages(text):
    """Returns the names of the sections of RE2's syntax reference: each is a line that ends in a colon and holds no
    tab, which a table of the section's syntax follows, as "Empty strings:"."""
    return [line[:-1] for line in text.split("\n") if line.endswith(":") and "\t" not in line]


# The specifications that webref does not extract, by shortname: the checkout that dev.sh fetches each in, its file,
# and what names its passages.
TEXT_SPECS = {
    "commonmark": ("commonmark", os.path.join(ROOT, "third_party", "commonmark-spec", "spec.txt"), markdown_passages),
    "gfm": ("cmark_gfm", os.path.join(ROOT, "third_party", "cmark-gfm", "test", "spec.txt"), markdown_passages),
    "re2": ("re2", os.path.join(ROOT, "third_party", "re2", "doc", "syntax.txt"), re2_passages),
}


def text_spec_ids():
    """Returns the ids of the passages of each specification of TEXT_SPECS, by shortname (passage_id)."""
    ids = {}
    for spec, (checkout, path, passages) in TEXT_SPECS.items():
        if not os.path.isfile(path):
            sys.exit("no %s specification at %s; run ./dev.sh fetch %s" % (spec, path, checkout))
        with open(path, encoding="utf-8") as f:
            ids[spec] = {passage_id(name) for name in passages(f.read())}
    return ids


def check_spec_references(report, path, text, ids):
    for match in SPEC_ID.finditer(text):
        spec, anchor = match.group(1), match.group(2)
        if spec not in ids:
            report.add(path, line_of(text, match.start()), "spec-reference",
                       "%s is not a spec that lint knows" % spec)
        elif anchor not in ids[spec]:
            report.add(path, line_of(text, match.start()), "spec-reference",
                       "%s has no passage #%s" % (spec, anchor))
    for match in SPEC_LEGEND.finditer(text):
        spec, anchor = match.group(1), match.group(2)
        if spec in ids and anchor is not None and urllib.parse.unquote(anchor) not in ids[spec]:
            report.add(path, line_of(text, match.start()), "spec-reference",
                       "%s has no passage #%s" % (spec, anchor))
    for match in SPEC_OTHER.finditer(text):
        if match.group(1) in ids:
            report.add(path, line_of(text, match.start()), "spec-reference",
                       "%s: name the passage by its id, as %s/#..."
                       % (" ".join(match.group(0).split()), match.group(1)))


# The libraries that no spec defines, which serve every producer alike. They state in their own terms what one spec's
# terms or passages would explain.
SPEC_FREE = ("lib/core/", "lib/geom/", "lib/path/", "lib/font/", "lib/text/", "lib/draw/")

SPEC_LINK = re.compile(r"^// " + SHORTNAME + r" - https?://", re.M)


def check_spec_free(report, path, text, ids):
    for match in list(SPEC_ID.finditer(text)) + list(SPEC_LINK.finditer(text)):
        if match.group(1) in ids:
            report.add(path, line_of(text, match.start()), "spec-free",
                       "%s is a spec-free library, which names no spec" % "/".join(
                           os.path.relpath(path, ROOT).replace(os.sep, "/").split("/")[:2]))


# ----------------------------------------------------------------------------------------------------------------------
# Applications

def is_application(path):
    """Returns true for a file of an application, under examples, apps or tools, which keeps its own namespace. The
    rules of structure and naming apply there as anywhere."""
    return os.path.relpath(path, ROOT).replace(os.sep, "/").startswith(("examples/", "apps/", "tools/"))


# The applications that are written on core, which are the examples and the apps: they reach the standard library
# through it, as the library does, and lint checks their includes as it checks the library's.
ON_CORE = ("examples/", "apps/")

# The harness, whose headers the tests include, and so are compiled with every test that includes them. Its sources
# compile once each, and the headers of TOOL_HARNESS serve only the tools' programs, which are written on the standard
# library.
HARNESS = "tools/harness/"
TOOL_HARNESS = ("tools/harness/draw_renderers.h", "tools/harness/harness_streams.h")


def is_on_core(path):
    """Returns true for a file of an application that is written on core (ON_CORE), or a header of the harness that the
    tests may include (HARNESS)."""
    relative = os.path.relpath(path, ROOT).replace(os.sep, "/")
    if relative.startswith(HARNESS):
        return relative.endswith(".h") and relative not in TOOL_HARNESS
    return relative.startswith(ON_CORE)


# The C++ layers of a library, lib/<module>/<layer>, whose public headers are C++: core's toolkit, and the toolkits that
# the bindings of lib/js are written with.
CPP_LAYERS = ("cpp", "js_cpp")


def is_cpp_layer(path):
    """Returns true for a public header of a library's C++ layer, such as lib/core/cpp's or lib/webidl/js_cpp's:
    public, and C++, so the C++ rules apply to it as to an implementation's headers."""
    return any("/%s/include/" % layer in posix(path) for layer in CPP_LAYERS)


def is_cpp_api(path):
    """Returns true for a header of the C++ API, namespace pr, which applications use: a language layer's public
    header."""
    return path.endswith(".h") and is_cpp_layer(path)


def is_public(path):
    """Returns true for a public C header: the C++ rules do not apply to it, and the public API's do."""
    return "/include/" in posix(path) and not is_cpp_layer(path)


def is_c_header(path):
    """Returns true for an internal header that a C source of the same name implements, which C and C++ both include:
    the C++ rules do not apply to it, and it gives its declarations C linkage."""
    return path.endswith(".h") and not is_public(path) and os.path.exists(path[:-2] + ".c")


# The modules that every target may use without linking them by name: core, and its C++ layer, which every
# implementation is written with.
FOUNDATION = ("core", "core_cpp")


def check_module_dependencies(report):
    """A target links each module whose public headers its files include, so the build's CMake states every dependency
    and a new one shows in its link lines. A public header includes only what the target links publicly, because its
    clients include it too. A target links no module that it includes nothing of, unless the module is a program's
    implementation, such as a backend that it calls through an interface. Every engine target that a target links is
    declared, on every platform, because CMake reports a missing one only when it configures the branch that links
    it."""
    graph = modules.targets(ROOT)
    owners = modules.header_owners(ROOT, graph)
    implementations = modules.source_owners(graph)
    for target in sorted(graph.values(), key=lambda target: target.name):
        if target.kind is None:
            continue
        used = set()
        for path in sorted(modules.files(ROOT, target)):
            public = "/include/pr/" in path.replace(os.sep, "/")
            with open(path, encoding="utf-8") as f:
                text = f.read()
            # An internal header uses its module as a public header does, and the modules whose headers it includes,
            # which its includer needs on its include path.
            for match in re.finditer(r'^#include "(([\w/]+)/[^/"]+\.h)"', text, re.M):
                if match.group(2) not in implementations:
                    continue
                used.add(implementations[match.group(2)])
                internal = os.path.join(ROOT, "lib", match.group(1))
                if os.path.exists(internal):
                    with open(internal, encoding="utf-8") as header:
                        for name in re.findall(r'^#include "pr/([^"]+)"', header.read(), re.M):
                            if owners.get(name) is not None:
                                used.add(owners[name])
            # A shared header of the tools, such as a test fixture, uses the modules whose headers it includes for each
            # target that includes it, since the target is what links them.
            for match in re.finditer(r'^#include "(tools/[^"]+\.h)"', text, re.M):
                shared = os.path.join(ROOT, match.group(1))
                if os.path.exists(shared):
                    with open(shared, encoding="utf-8") as header:
                        for name in re.findall(r'^#include "pr/([^"]+)"', header.read(), re.M):
                            if owners.get(name) is not None:
                                used.add(owners[name])
            for match in re.finditer(r'^#include "pr/([^"]+)"', text, re.M):
                owner = owners.get(match.group(1))
                if owner is None or owner == target.name:
                    continue
                used.add(owner)
                visibility = target.links.get(owner)
                if visibility is None and owner not in FOUNDATION:
                    report.add(path, line_of(text, match.start()), "module-dependency",
                               "%s includes pr/%s, of %s, which it does not link" %
                               (target.name, match.group(1), owner))
                elif public and visibility == "PRIVATE":
                    report.add(path, line_of(text, match.start()), "module-dependency",
                               "a public header of %s includes pr/%s, of %s, which it links privately" %
                               (target.name, match.group(1), owner))
        for linked, (cmake, line) in sorted(target.link_lines.items()):
            declared = graph.get(linked)
            undeclared = declared is None or (declared.kind is None and declared.alias is None)
            if linked in target.engine_links and undeclared:
                report.add(os.path.join(ROOT, cmake), line, "module-dependency",
                           "%s links prax::%s, which no target is" % (target.name, linked))
            elif linked in owners.values() and linked not in used and linked not in FOUNDATION:
                report.add(os.path.join(ROOT, cmake), line, "module-dependency",
                           "%s links %s, but includes none of its headers" % (target.name, linked))


# The modules of tools/gen that drive the generators rather than generate: they run a generator, cache its run and
# serve dev.sh, and no generator imports them.
GENERATOR_DRIVERS = ("tools/gen/commands.py", "tools/gen/generate.py")


def tool_modules(path, text):
    """Returns the modules of tools that the Python `text` at `path` imports, anywhere in it, as (line, module). An
    import of a name from a module counts as an import of the module, and an import of a submodule from a package as
    one of the submodule."""
    package = posix(os.path.relpath(os.path.dirname(path), ROOT)).split("/")
    found = []
    for node in ast.walk(ast.parse(text)):
        if isinstance(node, ast.Import):
            found += [(node.lineno, alias.name) for alias in node.names]
        elif isinstance(node, ast.ImportFrom):
            base = ".".join(package[:len(package) - node.level + 1] + ([node.module] if node.module else [])) \
                if node.level else node.module
            for alias in node.names:
                submodule = base + "." + alias.name
                parts = os.path.join(ROOT, *submodule.split("."))
                found.append((node.lineno, submodule if os.path.isfile(parts + ".py") or os.path.isdir(parts)
                              else base))
    return [(line, module) for line, module in found if module == "tools" or module.startswith("tools.")]


def check_tool_imports(report, path, text):
    """A generator stands alone: it imports tools itself, tools.gen and tools.style, and nothing else of tools. The key
    of a generator's cached run is its code (tools/gen/generate.py), so a change elsewhere leaves the cache as it is.
    The generators' drivers (GENERATOR_DRIVERS) are not generators. tools.style, which the generators share with lint
    and its fixers, stands alone too: it imports nothing else of tools."""
    relative = posix(os.path.relpath(path, ROOT))
    for line, module in tool_modules(path, text):
        within = lambda *packages: any(module == p or module.startswith(p + ".") for p in packages)
        if relative.startswith("tools/style/") and not within("tools.style"):
            report.add(path, line, "tool-imports", "tools.style imports nothing else of tools, but this imports %s"
                       % module)
        elif (relative.startswith("tools/gen/") and relative not in GENERATOR_DRIVERS
              and module != "tools" and not within("tools.gen", "tools.style")):
            report.add(path, line, "tool-imports", "a generator imports only tools, tools.gen and tools.style, but "
                       "this imports %s" % module)


def is_test(path):
    """Returns true for a unit test, its fixture, or a program beside them, such as a conformance runner."""
    return "/tests/" in posix(path)


def is_program(text):
    """Returns true if a source defines main, as a harness or the shell does."""
    return re.search(r"^int main\(", text, re.M) is not None


# The tables that every file's checks read, which main builds before the workers fork so that each has them uncopied.
shared = None


def check_code_file(path):
    """Runs the checks of one file of the library, the examples, the apps or the shell, and returns their report's
    problems and fixes."""
    report = Report()
    text = shared.texts[path]
    header = path.endswith(".h")
    c_header = is_c_header(path)
    namespace = "pr" if header_home(path) in shared.cpp_api_homes else "pr_impl"
    check_include_paths(report, path, text)
    check_shared_includes(report, path, text)
    check_compiler_attributes(report, path, text)
    if is_public(path):
        check_macro_constants(report, path, text)
        check_public_includes(report, path, text)
        check_null(report, path, text)
    elif not c_header:
        # Internal C++: its own names, its own types, and C++ spellings.
        check_internal_names(report, path, text, shared.names, shared.classes)
        # A C++ layer names its types for the C types that they are the C++ face of, as UiBuilder wraps PrUiBuilder.
        if not is_cpp_api_layer(path):
            check_shadowed_types(report, path, text, shared.types, shared.bases)
        check_parallel_enums(report, path, text)
        check_cpp_form(report, path, text)
        check_redundant_casts(report, path, text, shared.constants)
        check_enum_ternaries(report, path, text, shared.constants, shared.wide_enums)
        check_auto(report, path, text)
    check_builtins(report, path, text)
    if header and not is_public(path) and "/src/" in posix(path) and not posix(path).startswith(
            posix(os.path.join(ROOT, "lib/core/"))):
        check_module_words(report, path, text)
    if header:
        check_pragma_once(report, path, text)
        check_nullability_region(report, path, text)
    else:
        check_global_definitions(report, path, text)
    check_test_include(report, path, text)
    if is_test(path):
        check_test_cases(report, path, text)
    if binding_layer(path) is not None:
        check_binding_includes(report, path, text)
    if is_application(path) and is_on_core(path):
        check_stdlib(report, path, text)
    if not is_application(path):
        check_allocation(report, path, text)
        check_destructors(report, path, text)
        check_managed_includes(report, path, text)
        check_stdlib(report, path, text)
        if header and not c_header:
            check_namespace(report, path, text, False, namespace)
        elif not header and not is_program(text):
            base = os.path.splitext(os.path.basename(path))[0]
            implements = (header_home(path)[0], base) in shared.public_bases
            check_namespace(report, path, text, implements or is_test(path), namespace)
    if not is_generated(text):
        check_anonymous_namespace(report, path, text)
        check_enums(report, path, text, shared.typedefs)
        check_constant_names(report, path, text)
        check_padding_names(report, path, text)
        check_type_names(report, path, text)
        check_index_domains(report, path, text, shared.declared)
        if not is_application(path) and not is_public(path):
            if header and not c_header:
                check_header_namespace_layout(report, path, text, namespace)
            elif not is_program(text):
                check_namespace_layout(report, path, text, namespace)
    if not header:
        # The header that this source implements: the one with its basename in its module.
        for home in shared.headers:
            if header_home(home) == header_home(path):
                check_correspondence(report, home, shared.texts[home], path, text)
                check_parameter_names(report, home, shared.texts[home], path, text)
    return report.problems, report.fixes


def check_any_source(path):
    """Runs the checks of one hand-written C or C++ file, the tools' harnesses included, and returns their report's
    problems and fixes."""
    report = Report()
    with open(path, encoding="utf-8") as f:
        text = f.read()
    if not is_generated(text):
        check_dangling_names(report, path, text, shared.defined)
        check_self_parameter(report, path, text)
        check_line_length(report, path, text, c_literals(text))
        check_comment_columns(report, path, text)
        check_indentation(report, path, text)
        check_line_breaks(report, path, text)
        check_ternaries(report, path, text)
        check_blank_lines(report, path, text)
    check_qualified(report, path, text)
    check_using_directives(report, path, text)
    if is_application(path):
        check_application_namespace(report, path, text)
    check_private_includes(report, path, text)
    if not is_public(path) and not is_c_header(path):
        check_linkage(report, path, text)
    if not path.endswith(".c") and not is_public(path):
        check_count_of(report, path, text)
        check_align_up(report, path, text)
        check_typed_allocation(report, path, text)
    if not path.endswith(".c"):
        check_literal_views(report, path, text)
        check_container_views(report, path, text)
    check_application_includes(report, path, text)
    check_application_run(report, path, text)
    if os.path.relpath(path, ROOT).replace(os.sep, "/").startswith("lib/"):
        check_example_includes(report, path, text)
        if not is_test(path):
            check_program_headers(report, path, text, program_headers())
        backend = backend_of(path)
        if backend is None or backend.split("/")[-1] in OWN_BACKENDS:
            check_implementation_names(report, path, text)
    if backend_of(path) is not None:
        check_backend_includes(report, path, text)
    check_include_order(report, path, text)
    check_doc_links(report, path, text)
    check_comment_placement(report, path, text)
    check_comment_wrap(report, path, text)
    check_trailing_comments(report, path, text)
    check_leaning_comments(report, path, text)
    check_sections(report, path, text)
    if path.endswith(".h"):
        check_documented(report, path, text)
    return report.problems, report.fixes


def set_shared(value, root):
    """Sets the state that the checks share, and the root they check under, in a worker that did not fork from the
    process that computed them."""
    global shared, ROOT
    shared = value
    ROOT = root


def check_each(report, check, paths):
    """Runs `check` on each of `paths`, across the machine's cores, and adds what it finds to `report`. A worker forks
    with the shared state and the root where the system forks, and is handed a copy of them where it does not, as on
    Windows."""
    if "fork" in multiprocessing.get_all_start_methods():
        pool = multiprocessing.get_context("fork").Pool()
    else:
        pool = multiprocessing.get_context("spawn").Pool(initializer=set_shared, initargs=(shared, ROOT))
    with pool:
        for problems, fixes in pool.map(check, paths, chunksize=8):
            report.problems.extend(problems)
            report.fixes.update(fixes)


def main():
    argparse.ArgumentParser().parse_args()

    report = Report()

    # Paths are spelled with forward slashes on every platform, as the rules match them.
    def code_files(*patterns):
        return sorted({p.replace(os.sep, "/") for pattern in patterns
                       for p in glob.glob(os.path.join(ROOT, pattern), recursive=True)})

    # Every hand-written C and C++ file of the library, its tests and bindings, the examples, and the tools. The rules
    # below apply to each file that their subject covers: a C++ rule to C++, a header rule to headers.
    headers = code_files("lib/**/*.h", "examples/**/*.h", "apps/**/*.h", "tools/**/*.h")
    sources = code_files("lib/**/*.cpp", "lib/**/*.mm", "examples/**/*.cpp", "examples/**/*.mm", "apps/**/*.cpp",
                         "apps/**/*.mm", "tools/**/*.cpp", "tools/**/*.mm")

    texts = {}
    for path in headers + sources:
        with open(path, encoding="utf-8") as f:
            texts[path] = f.read()

    # The public headers by module and name. A source with the same module and name implements each.
    public_headers = [p for p in headers if is_public(p)]
    public_bases = {(p.split("/include/")[0], os.path.basename(p)[:-2]) for p in public_headers}
    # The headers of the C++ API, and the sources that implement them, by module and name.
    cpp_api_homes = {header_home(p) for p in headers if is_cpp_api(p)}
    names = public_names(texts[p] for p in public_headers)
    typedefs = set().union(*(enum_typedefs(texts[p]) for p in headers))
    types = public_types(texts[p] for p in public_headers)
    bases = handle_bases(texts.values())
    declared = declared_types(texts.values())
    constants = enum_constants(texts.values())
    wide_enums = wide_enum_typedefs(texts.values())
    classes = objc_classes(texts.values())

    global shared
    shared = argparse.Namespace(texts=texts, headers=headers, public_bases=public_bases,
                                cpp_api_homes=cpp_api_homes, names=names,
                                typedefs=typedefs, types=types, bases=bases, declared=declared,
                                constants=constants, wide_enums=wide_enums, classes=classes, defined=None)
    check_each(report, check_code_file, headers + sources)

    # Every hand-written C and C++ file, including the harnesses of tools.
    every_source = code_files("lib/**/*.[ch]", "lib/**/*.cpp", "lib/**/*.mm", "examples/**/*.[ch]",
                              "examples/**/*.cpp", "examples/**/*.mm", "apps/**/*.[ch]", "apps/**/*.cpp",
                              "apps/**/*.mm", "tools/**/*.[ch]", "tools/**/*.cpp", "tools/**/*.mm",
                              "compare/**/*.[ch]", "compare/**/*.cpp", "compare/**/*.mm",
                              "embed/**/*.[ch]", "embed/**/*.cpp")
    # Shaders define names too, such as the macros of pr/gpu.slang that the C headers cite, and so do the JavaScript
    # libraries that the web's backends link, whose names the C++ and the headers cite.
    defined = defined_names(every_source + code_files("lib/**/*.slang", "lib/**/*.js"))
    shared.defined = defined
    check_each(report, check_any_source, every_source)
    for path in sorted(glob.glob(os.path.join(ROOT, "tools", "**", "*.py"), recursive=True)
                       + glob.glob(os.path.join(ROOT, "compare", "**", "*.py"), recursive=True)
                       + glob.glob(os.path.join(ROOT, "embed", "**", "*.py"), recursive=True)):
        with open(path, encoding="utf-8") as f:
            text = f.read()
        check_line_length(report, path, text, python_literals(text))
        check_sections(report, path, text)
        check_tool_imports(report, path, text)
    for path in sorted(glob.glob(os.path.join(ROOT, "tools", "**", "*.js"), recursive=True)) + code_files("lib/**/*.js"):
        with open(path, encoding="utf-8") as f:
            text = f.read()
        check_line_length(report, path, text, c_literals(text))
    # Shaders are Slang, whose comments and literals are C's.
    for path in code_files("lib/**/*.slang", "examples/**/*.slang"):
        with open(path, encoding="utf-8") as f:
            text = f.read()
        check_line_length(report, path, text, c_literals(text))
        check_comment_wrap(report, path, text)
    prose = (glob.glob(os.path.join(ROOT, "docs", "*.md"))
             + glob.glob(os.path.join(ROOT, "suites", "*", "*.txt"))
             + glob.glob(os.path.join(ROOT, "README.md"))
             + glob.glob(os.path.join(ROOT, "dev.sh"))
             + glob.glob(os.path.join(ROOT, "CMakeLists.txt"))
             + glob.glob(os.path.join(ROOT, "cmake", "*"))
             + glob.glob(os.path.join(ROOT, "lib", "**", "CMakeLists.txt"), recursive=True)
             + glob.glob(os.path.join(ROOT, "lib", "**", "*.cmake"), recursive=True)
             + glob.glob(os.path.join(ROOT, "tools", "**", "CMakeLists.txt"), recursive=True)
             + glob.glob(os.path.join(ROOT, "tools", "**", "*.sh"), recursive=True)
             + glob.glob(os.path.join(ROOT, "compare", "**", "CMakeLists.txt"), recursive=True)
             + glob.glob(os.path.join(ROOT, "compare", "**", "*.cmake"), recursive=True)
             + glob.glob(os.path.join(ROOT, "compare", "*.md"))
             + glob.glob(os.path.join(ROOT, "embed", "**", "CMakeLists.txt"), recursive=True)
             + glob.glob(os.path.join(ROOT, "embed", "**", "*.swift"), recursive=True)
             + glob.glob(os.path.join(ROOT, "embed", "*.md"))
             + glob.glob(os.path.join(ROOT, "examples", "CMakeLists.txt"))
             + glob.glob(os.path.join(ROOT, "apps", "**", "CMakeLists.txt"), recursive=True))
    for path in sorted(prose):
        with open(path, encoding="utf-8") as f:
            text = f.read()
        check_line_length(report, path, text)
        if os.path.dirname(path) == os.path.join(ROOT, "docs"):
            check_doc_implementation_names(report, path, text)
            check_dangling_names(report, path, text, defined)

    # The C sources of the implementation define what their headers declare.
    c_sources = [p for p in code_files("lib/**/*.c") if not is_test(p)]
    for path in c_sources:
        with open(path, encoding="utf-8") as f:
            texts[path] = f.read()
    # The generators' tables, which the build writes and the repository does not hold, define what their headers
    # declare.
    generated = {os.path.join(ROOT, path).replace(os.sep, "/"): text for path, text in generate.tables().items()
                 if path.endswith((".c", ".cpp"))}
    check_defined(report, headers, sources + c_sources + sorted(generated), {**texts, **generated})
    check_homes(report, headers, sources + c_sources, texts)
    check_lifetime(report, headers, texts)
    check_backend_names(report, public_headers, texts)
    check_creators(report, public_headers, texts)
    check_header_names(report, public_headers, texts)
    check_tags(report, public_headers, texts)
    check_function_names(report, public_headers, texts)
    check_unique_names(report, code_files("lib/**/*.[ch]", "lib/**/*.cpp", "lib/**/*.mm"))
    check_module_dependencies(report)

    # Every text file of the working tree, tracked or new, has the line endings that .gitattributes keeps. A file whose
    # extension .gitattributes marks binary is not text, whatever its bytes.
    files = subprocess.run(["git", "-C", ROOT, "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
                           capture_output=True, text=True, check=True).stdout.split("\0")
    binary = binary_extensions()
    for path in sorted(set(files) - {""}):
        path = os.path.join(ROOT, path)
        if os.path.isfile(path) and os.path.splitext(path)[1] not in binary:
            with open(path, "rb") as f:
                check_whitespace(report, path, f.read())

    # Every spec reference in the repository names a passage that the spec has.
    ids = spec_ids()
    # The working tree's files, staged or not: tracked files that still exist, and new files that are not ignored.
    files = subprocess.run(["git", "-C", ROOT, "ls-files", "--cached", "--others",
                            "--exclude-standard", "lib", "tools", "compare", "docs"],
                           capture_output=True, text=True, check=True).stdout.split()
    # test_lint.py holds wrong references on purpose, as fixtures.
    referring = [os.path.join(ROOT, p) for p in sorted(set(files))
                 if p.endswith(SPEC_FILES) and p != "tools/lint/test_lint.py"
                 and os.path.exists(os.path.join(ROOT, p))]
    for path in referring:
        with open(path, encoding="utf-8") as f:
            text = f.read()
        check_spec_references(report, path, text, ids)
        if os.path.relpath(path, ROOT).replace(os.sep, "/").startswith(SPEC_FREE):
            check_spec_free(report, path, text, ids)

    # Our pages are indexed, and walk through the specifications as they are numbered now (tools/suite/prax/suite.py).
    # The pages belong to the checkout, so a lint of another root, as the tests run, has none.
    if os.path.realpath(ROOT) == os.path.realpath(suite.ROOT):
        for path, line, message, fixable in suite.check():
            report.add(path, line, "suite", message, SUITE_FIX if fixable else None)

    return report.print()


if __name__ == "__main__":
    sys.exit(main())
