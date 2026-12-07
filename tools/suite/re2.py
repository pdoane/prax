#!/usr/bin/env python3
"""Compares lib/regex's RE2 syntax with the searches that RE2's tester recorded, as Go's regexp testdata keeps them.

re2-search.txt and re2-exhaustive.txt.bz2 hold groups of tests, each named on a line of its own, as
"Regexp.SearchTests". A group's tests are blocks: `strings`, a list of texts, then `regexps`, a list of patterns, each
followed by a line for each text. The line has four fields separated by `;`: the match of the whole text, the first
match in it, and the same two as POSIX's longest match chooses. A field is `-` for no match, or the start and end of
each group, `start-end` or `-` for a group that took no part, separated by spaces. Texts and patterns are Go's quoted
strings, whose `\\x` escapes may make bytes that are not UTF-8.

A case is a pattern, which a key names by its group and its index in the group, as "Regexp.SearchTests:12". Its tests
are its texts, each matched whole and searched, as RE2 chooses a match by default: the first to start, then the one
the pattern prefers. The longest match is an option of RE2's that lib/regex does not have, and its fields are not
read.

RE2 matches by bytes, where lib/regex matches by code points, as Go's regexp does, and the runner leaves out what Go's
own runner of these files (src/regexp/exec_test.go) leaves out for that reason: each pattern with `\\C`, which takes
one byte of a code point, and the texts past ASCII of each pattern with `\\B`, which RE2 finds between the bytes of a
code point.
"""

import bz2
import os
import sys

from tools.suite import corpus

TESTDATA = os.path.join(corpus.ROOT, "third_party", "go", "src", "regexp", "testdata")
FILES = ("re2-search.txt", "re2-exhaustive.txt.bz2")

# The escapes of a Go string literal that stand for one character.
SIMPLE = {"a": 7, "b": 8, "f": 12, "n": 10, "r": 13, "t": 9, "v": 11, "\\": 92, "'": 39, '"': 34}


def unquote(literal):
    """Returns the bytes that a Go quoted string stands for (go.dev/ref/spec#String_literals): a `\\x` and an octal
    escape stand for a byte, and a `\\u` and a `\\U` escape for a code point in UTF-8."""
    if len(literal) < 2 or literal[0] != '"' or literal[-1] != '"':
        sys.exit("not a quoted string: %r" % literal)
    text = literal[1:-1]
    out = bytearray()
    i = 0
    while i < len(text):
        c = text[i]
        if c != "\\":
            out += c.encode("utf-8")
            i += 1
            continue
        kind = text[i + 1]
        if kind in SIMPLE:
            out.append(SIMPLE[kind])
            i += 2
        elif kind == "x":
            out.append(int(text[i + 2:i + 4], 16))
            i += 4
        elif kind in "uU":
            digits = 4 if kind == "u" else 8
            out += chr(int(text[i + 2:i + 2 + digits], 16)).encode("utf-8", "surrogatepass")
            i += 2 + digits
        elif kind in "01234567":
            out.append(int(text[i + 1:i + 4], 8))
            i += 4
        else:
            sys.exit("an escape that Go does not have: %r" % literal)
    return bytes(out)


def groups(field):
    """Returns the groups of a recorded match, each (start, end) or None, or None for no match."""
    if field == "-":
        return None
    spans = []
    for span in field.split(" "):
        if span == "-":
            spans.append(None)
        else:
            start, end = span.split("-")
            spans.append((int(start), int(end)))
    return spans


def answered(numbers):
    """Returns the groups of a harness's match, as groups() returns a recorded one."""
    if numbers is None:
        return None
    return [None if numbers[i] < 0 else (numbers[i], numbers[i + 1]) for i in range(0, len(numbers), 2)]


def read(path):
    """Yields each pattern of a test file as (group, pattern, [(text, whole, first)]), with the recorded matches of
    each of its texts."""
    opener = bz2.open if path.endswith(".bz2") else open
    # A literal may hold a carriage return, which no line ends at.
    with opener(path, "rt", encoding="utf-8", newline="") as f:
        lines = f.read().split("\n")
    group = None
    texts = []
    i = 0
    while i < len(lines):
        line = lines[i]
        i += 1
        if not line or line.startswith("#"):
            continue
        if line == "strings":
            texts = []
            while lines[i].startswith('"'):
                texts.append(unquote(lines[i]))
                i += 1
        elif line == "regexps":
            while i < len(lines) and lines[i].startswith('"'):
                pattern = unquote(lines[i])
                results = lines[i + 1:i + 1 + len(texts)]
                i += 1 + len(texts)
                matches = []
                for text, result in zip(texts, results):
                    fields = result.split(";")
                    matches.append((text, groups(fields[0]), groups(fields[1])))
                yield group, pattern, matches
        else:
            group = line


def escapes(pattern, letter):
    """Returns whether a pattern has the escape of `letter`, as `\\C`, and not a backslash escaped before it."""
    i = 0
    while i < len(pattern):
        if pattern[i:i + 1] == b"\\":
            if pattern[i + 1:i + 2] == letter:
                return True
            i += 2
        else:
            i += 1
    return False


def compared(pattern, matches):
    """Returns the texts of a pattern that the runner compares, with their recorded matches, as Go's runner does: none
    for a pattern with `\\C`, and only the ASCII ones for a pattern with `\\B`."""
    if escapes(pattern, b"C"):
        return []
    if escapes(pattern, b"B"):
        return [match for match in matches if match[0].isascii()]
    return matches


def shown(data):
    """Returns bytes as a line shows them."""
    return repr(data)[1:]


def main():
    args = corpus.arguments(corpus.binary("regex_re2"), TESTDATA).parse_args()
    paths = [os.path.join(args.tests, name) for name in FILES]
    if not all(os.path.isfile(path) for path in paths):
        sys.exit("RE2's tests missing; run ./dev.sh fetch go_regexp")
    suite = corpus.Data("re2")
    cases = []
    keys = set()
    for path in paths:
        counts = {}
        for group, pattern, matches in read(path):
            index = counts.get(group, 0)
            counts[group] = index + 1
            key = "%s:%d" % (group, index)
            if key in keys:
                sys.exit("%s comes twice; the files' groups must differ" % key)
            matches = compared(pattern, matches)
            if not matches:
                continue
            keys.add(key)
            if suite.runs(key, args.match):
                cases.append((key, group, pattern, matches))
    if not cases:
        sys.exit("no RE2 cases selected")
    if args.list:
        print("%d RE2 cases" % len(cases))
        return 0
    corpus.require(args.binary, "re2")
    frames = []
    for _, _, pattern, matches in cases:
        frames.append(corpus.frame(pattern, b"pattern"))
        frames.extend(corpus.frame(text, b"text") for text, _, _ in matches)
    results = iter(corpus.answers([args.binary], b"".join(frames), sum(len(case[3]) for case in cases)))
    outcome = corpus.Results(args, suite, keys=keys)
    for key, group, pattern, matches in cases:
        passed = 0
        lines = ["pattern " + shown(pattern)]
        status = ""
        for text, whole, first in matches:
            result = next(results)
            status = result["status"]
            got = (answered(result.get("full")), answered(result.get("partial")))
            agrees = (got[0] == whole) + (got[1] == first)
            passed += agrees
            if agrees != 2 and len(lines) < 6:
                lines.append("text %s: expected %s, %s; got %s, %s" % (shown(text), whole, first, *got))
        detail = "" if status == "" else "the pattern does not compile: " + status
        outcome.case(key, passed, 2 * len(matches), detail=detail, lines=lines, part=group)
    return outcome.finish()


if __name__ == "__main__":
    sys.exit(main())
