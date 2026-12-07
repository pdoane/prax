#!/usr/bin/env python3
"""Tests the compiler of hyphenation rules (tools/gen/hyphen_rules.py): how it reads each format, the errors that it
reports, and that its tables hold what it read, which a reader of the tables here walks as lib/text does.

Usage: python3 -m tools.gen.test_hyphen_rules
"""

import os
import unittest

from tools.gen import hyphen_rules as r


class Compiled:
    """Compiled rules, read back."""

    def __init__(self, tables):
        self.t = tables

    def minimums(self):
        return self.t.minimums

    def symbol(self, c):
        t = self.t
        if c == ".":
            return r.SYMBOL_EDGE
        if t.direct is not None:
            at = ord(c) - t.alphabet_first
            return t.direct[at] if 0 <= at < len(t.direct) else 0
        return t.sorted.index(ord(c)) + r.SYMBOL_FIRST_LETTER if ord(c) in t.sorted else 0

    def lookup(self, level, letters):
        """Returns the numbers that the pattern of `letters` gives each place, or None if no pattern of those letters
        ends at a node of `level`."""
        t = self.t
        slots = t.levels[0 if level == "compound" else 1]
        base = 0
        op = 0
        for i, c in enumerate(letters):
            s = self.symbol(c)
            if s == 0 or (i > 0 and base == 0) or base + s >= len(slots):
                return None
            slot = slots[base + s]
            if slot & ((1 << t.symbol_bits) - 1) != s:
                return None
            base = (slot >> t.symbol_bits) & ((1 << t.link_bits) - 1)
            op = slot >> (t.symbol_bits + t.link_bits)
        if op == 0:
            return None
        values, first, count = t.ops[op - 1]
        numbers = [0] * (len(letters) + 1)
        for k in range(count):
            numbers[first + k] = t.values[values + k]
        return numbers

    def exceptions(self):
        t = self.t
        return [(t.text[text:text + size].decode("utf-8"), list(t.breaks[breaks:breaks + count]))
                for text, size, breaks, count in t.exceptions]

    def no_hyphen(self):
        t = self.t
        out = []
        start = 0
        for end in t.no_hyphen_ends:
            out.append("".join(map(chr, t.no_hyphen[start:end])))
            start = end
        return out


def tex(patterns, exceptions="", **kwargs):
    return Compiled(r.compile_tex(patterns, exceptions, **kwargs))


def dictionary(data, **kwargs):
    return Compiled(r.compile_dictionary(data, **kwargs))


class TeX(unittest.TestCase):
    def test_numbers(self):
        rules = tex("a1b2c 3d")
        self.assertEqual(rules.lookup("word", "abc"), [0, 1, 2, 0])
        self.assertEqual(rules.lookup("word", "d"), [3, 0])
        self.assertIsNone(rules.lookup("word", "ab"))
        self.assertIsNone(rules.lookup("word", "e"))

    def test_last_digit_counts(self):
        self.assertEqual(tex("a12b").lookup("word", "ab"), [0, 2, 0])

    def test_later_pattern_wins(self):
        self.assertEqual(tex("a1b a2b").lookup("word", "ab"), [0, 2, 0])

    def test_edges(self):
        rules = tex(".a1 1z.")
        self.assertEqual(rules.lookup("word", ".a"), [0, 0, 1])
        self.assertEqual(rules.lookup("word", "z."), [1, 0, 0])

    def test_comments_and_white_space(self):
        rules = tex("a1b % c1d\n\t e1f\f")
        self.assertIsNotNone(rules.lookup("word", "ef"))
        self.assertIsNone(rules.lookup("word", "cd"))

    def test_minimums_and_flags(self):
        self.assertEqual(tex("a1b").minimums(), (2, 2, 0, 0))
        rules = tex("a1b", before=1, after=3, capitalized=True)
        self.assertEqual(rules.minimums(), (1, 3, 0, 0))
        self.assertTrue(rules.t.capitalized)
        self.assertFalse(rules.t.compound)

    def test_exceptions(self):
        rules = tex("1b", "ta-ble  ab-c zé-ro ta-bl-e")
        # Sorted by their bytes, and a later exception of the same word wins.
        self.assertEqual(rules.exceptions(), [("abc", [2]), ("table", [2, 4]), ("zéro", [2])])

    def test_malformed_exceptions(self):
        for exceptions in ("-ab", "ab-", "a--b", "-"):
            with self.subTest(exceptions=exceptions), self.assertRaises(r.RulesError) as e:
                r.compile_tex("1b", exceptions)
            self.assertEqual(e.exception.kind, "Syntax")

    def test_sparse_alphabet(self):
        # Letters that span many code points are listed rather than tabled.
        rules = tex("a1b 一1丁")
        self.assertIsNone(rules.t.direct)
        self.assertIsNotNone(rules.lookup("word", "一丁"))
        self.assertIsNotNone(tex("a1b").t.direct)

    def test_shared_ops_and_subtrees(self):
        rules = tex("xa1b ya1b za1b")
        self.assertEqual(len(rules.t.ops), 1)
        # The subtree under x, y and z is one: three root slots, `a` and `b`.
        self.assertLessEqual(len(rules.t.levels[1]), 8)


class Libhyphen(unittest.TestCase):
    def test_options(self):
        rules = dictionary(b"UTF-8\nLEFTHYPHENMIN 1\nRIGHTHYPHENMIN  4x\nCOMPOUNDLEFTHYPHENMIN 300\n% x\n1b\n")
        self.assertEqual(rules.minimums(), (1, 4, 255, 4))
        self.assertTrue(rules.t.compound)
        # Minimums given to the compiler take the place of the dictionary's.
        self.assertEqual(dictionary(b"UTF-8\nLEFTHYPHENMIN 1\n1b\n", before=3).minimums()[:2], (3, 2))

    def test_charset(self):
        rules = dictionary(b"ISO8859-1\n\xe41b\n")
        self.assertIsNotNone(rules.lookup("word", "\xe4b"))

    def test_charset_errors(self):
        with self.assertRaises(r.RulesError) as e:
            r.compile_dictionary(b"X-UNKNOWN\n1b\n")
        self.assertEqual(e.exception.kind, "NotSupported")
        with self.assertRaises(r.RulesError) as e:
            r.compile_dictionary(b"UTF-8\na1\xff\n")
        self.assertEqual(e.exception.kind, "InvalidData")

    def test_default_compound_level(self):
        rules = dictionary(b"UTF-8\n1b\n")
        self.assertIsNotNone(rules.lookup("word", "b"))
        self.assertEqual(rules.lookup("compound", "-"), [1, 1])
        self.assertIsNotNone(rules.lookup("compound", "–"))
        self.assertEqual(rules.no_hyphen(), ["'", "–", "’", "-"])
        self.assertEqual(rules.minimums(), (2, 2, 3, 3))
        legacy = dictionary(b"ISO8859-1\nLEFTHYPHENMIN 1\n1b\n")
        self.assertIsNone(legacy.lookup("compound", "–"))
        self.assertEqual(legacy.no_hyphen(), ["'", "-"])
        self.assertEqual(legacy.minimums(), (1, 2, 1, 3))

    def test_next_level(self):
        rules = dictionary(b"UTF-8\nLEFTHYPHENMIN 1\nCOMPOUNDLEFTHYPHENMIN 2\nNOHYPHEN x,y\nc1\nNEXTLEVEL\n"
                           b"LEFTHYPHENMIN 4\nNOHYPHEN z\n1b\nNEXTLEVEL\n1d\n")
        self.assertIsNotNone(rules.lookup("compound", "c"))
        self.assertIsNone(rules.lookup("word", "c"))
        self.assertIsNotNone(rules.lookup("word", "b"))
        # A third level is not read, and the options are the first section's.
        self.assertIsNone(rules.lookup("word", "d"))
        self.assertEqual(rules.minimums(), (1, 2, 2, 0))
        self.assertEqual(rules.no_hyphen(), ["x", "y"])

    def test_change_is_not_supported(self):
        # A word breaks without changing its spelling, so a pattern that changes it does not compile.
        for data in (b"UTF-8\nf1fa/ff=f,1,2\n", b"UTF-8\na1b\n.c1k/k=k trailing\n"):
            with self.subTest(data=data):
                with self.assertRaises(r.RulesError) as e:
                    r.compile_dictionary(data)
                self.assertEqual(e.exception.kind, "NotSupported")

    def test_line_ends(self):
        rules = dictionary(b"UTF-8\r\na1b\r\nc1d e1f\n")
        self.assertIsNotNone(rules.lookup("word", "ab"))
        self.assertIsNotNone(rules.lookup("word", "cd"))
        self.assertIsNone(rules.lookup("word", "ef"))


class BuiltIns(unittest.TestCase):
    """Every pattern of the languages that hyph-utf8 publishes reads back from its compiled rules as it was read."""

    def test_patterns_read_back(self):
        from tools.gen import gen_hyphen
        if not os.path.isdir(gen_hyphen.SOURCE):
            self.skipTest("hyph-utf8 is not checked out; run ./dev.sh fetch hyphenation")
        for tag in ("en-us", "de-1996", "sa", "hu"):
            with self.subTest(tag=tag):
                rules = r.Rules()
                r.read_tex(rules, gen_hyphen.read(tag, "pat"))
                compiled = Compiled(r.Compiler(rules).compile())
                self.assertIn("const PrTextHyphenator kTest = {{", r.cpp("kTest", compiled.t))
                last = {}
                for p in rules.levels[1]:
                    last["".join(p.symbols)] = p
                for letters, p in last.items():
                    self.assertEqual(compiled.lookup("word", letters), p.values, letters)


if __name__ == "__main__":
    unittest.main()
