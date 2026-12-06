#!/usr/bin/env python3
"""Tests how compare/errata.py accounts for a check's cases against a domain's errata.

Usage: python3 -m compare.test_errata
"""

import io
import os
import tempfile
import unittest
from contextlib import redirect_stdout

from compare import errata


class ErrataTest(unittest.TestCase):
    def account(self, text):
        directory = tempfile.mkdtemp()
        os.makedirs(os.path.join(directory, "domain"))
        with open(os.path.join(directory, "domain", "errata.txt"), "w") as f:
            f.write(text)
        path = errata.path
        errata.path = lambda domain: os.path.join(directory, domain, "errata.txt")
        try:
            return errata.Account("domain", "what")
        finally:
            errata.path = path

    def report(self, account):
        output = io.StringIO()
        with redirect_stdout(output):
            passed = account.report()
        return passed, output.getvalue()

    def test_a_difference_passes_only_with_an_entry(self):
        account = self.account("a\n    The other is wrong.\n")
        account.add("a", False)
        account.add("b", True)
        passed, output = self.report(account)
        self.assertTrue(passed)
        self.assertIn("2 cases: 1 agree, 1 differ as the errata record, 0 differ without an entry", output)
        account.add("c", False, "detail")
        passed, output = self.report(account)
        self.assertFalse(passed)
        self.assertIn("what: c: detail", output)

    def test_an_entry_whose_case_agrees_fails(self):
        account = self.account("a\n    The other is wrong.\n")
        account.add("a", True)
        passed, output = self.report(account)
        self.assertFalse(passed)
        self.assertIn("what: a: agrees, and its entry in the errata is to be removed", output)


if __name__ == "__main__":
    unittest.main()
