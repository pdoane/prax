#!/usr/bin/env python3
"""Compares lib/text's hyphenation of libhyphen dictionaries (pr/text_hyphen.h) with libhyphen's own tests.

Each of libhyphen's tests, which its tests/Makefile.am lists, is a dictionary (NAME.pat), the words that it hyphenates
(NAME.word), one to a line, and the words as libhyphen's example writes them (NAME.hyph). The build compiles each
dictionary into the harness (tools/gen/gen_hyphen.py). In the words of a test, each place that a word breaks is a `=`.
The tests whose dictionaries change the spelling at a break are cut. The words and their hyphenations are in the
dictionary's charset, which its first line names. As the example does, the runner lowercases a word's ASCII letters and
removes its trailing periods, and leaves out a word that is then empty, and it compares the bytes that the example
writes at most: twice the bytes of the word, less one.

A case is a test, which its name keys, and its tests are its words.
"""

import codecs
import os
import re
import sys

from tools.suite import corpus

TESTS = os.path.join(corpus.ROOT, "third_party", "libhyphen", "tests")


def listed(directory):
    """Returns the names of the tests that Makefile.am lists, in its order."""
    with open(os.path.join(directory, "Makefile.am"), encoding="utf-8") as f:
        text = f.read()
    match = re.search(r"^TESTS\s*=((?:[^\n]*\\\n)*[^\n]*)", text, re.M)
    if match is None:
        sys.exit("libhyphen's Makefile.am lists no tests")
    return [name[:-len(".test")] for name in match.group(1).replace("\\", " ").split() if name.endswith(".test")]


def charset_of(dictionary):
    """Returns the Python codec of a dictionary's first line, or UTF-8 for a line that names none."""
    label = dictionary.split(b"\n", 1)[0].strip().decode("ascii", "replace")
    try:
        return codecs.lookup(label).name
    except LookupError:
        return "utf-8"


def words_of(data, charset):
    """Returns the words of a word list as the example reads them: each line lowercased in ASCII, without its trailing
    periods, and none that is then empty."""
    words = []
    for line in data.split(b"\n"):
        line = line.rstrip(b"\r")
        line = bytes(c + 32 if 65 <= c <= 90 else c for c in line).rstrip(b".")
        if line:
            words.append(line)
    return words


def shown(data, charset):
    """Returns bytes in a charset as a line shows them."""
    return data.decode(charset, "replace")


def main():
    args = corpus.arguments(corpus.binary("text_hyphen_suite"), TESTS).parse_args()
    if not os.path.isfile(os.path.join(args.tests, "Makefile.am")):
        sys.exit("libhyphen's tests missing; run ./dev.sh fetch libhyphen")
    suite = corpus.Data("hyphen")
    names = listed(args.tests)
    cases = []
    for name in names:
        if not suite.runs(name, args.match):
            continue
        with open(os.path.join(args.tests, name + ".pat"), "rb") as f:
            dictionary = f.read()
        charset = charset_of(dictionary)
        with open(os.path.join(args.tests, name + ".word"), "rb") as f:
            words = words_of(f.read(), charset)
        with open(os.path.join(args.tests, name + ".hyph"), "rb") as f:
            expected = f.read().replace(b"\r", b"").split(b"\n")
        cases.append((name, charset, list(zip(words, expected))))
    if not cases:
        sys.exit("no libhyphen tests selected")
    if args.list:
        print("%d libhyphen tests" % len(cases))
        return 0
    corpus.require(args.binary, "hyphen")
    frames = []
    for name, charset, words in cases:
        frames.append(corpus.frame(name.encode("utf-8"), b"test"))
        frames.extend(corpus.frame(word.decode(charset).encode("utf-8"), b"word") for word, _ in words)
    results = iter(corpus.answers([args.binary], b"".join(frames), sum(len(case[2]) for case in cases)))
    outcome = corpus.Results(args, suite, keys=set(names))
    for name, charset, words in cases:
        passed = 0
        lines = []
        error = ""
        for word, hyphenated in words:
            result = next(results)
            error = result["error"]
            got = result.get("hyphenated")
            if got is not None:
                got = got.encode(charset)[:2 * len(word) - 1]
            if got == hyphenated:
                passed += 1
            elif len(lines) < 6:
                lines.append("%s: expected %s, got %s" % (shown(word, charset), shown(hyphenated, charset),
                                                          "none" if got is None else shown(got, charset)))
        detail = "" if error == "" else "the dictionary does not compile: " + error
        outcome.case(name, passed, len(words), detail=detail, lines=lines)
    return outcome.finish()


if __name__ == "__main__":
    sys.exit(main())
