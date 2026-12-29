#!/usr/bin/env python3
"""Tests that ./dev.sh bench's subcommands answer a request for help with the usage, before they fetch or build.

Usage: python3 -m tools.bench.test_commands
"""

import contextlib
import io
import unittest
from unittest import mock

from tools.bench import commands


class HelpTest(unittest.TestCase):
    def help_of(self, argv):
        """Returns what `./dev.sh bench <argv>` prints, failing if it fetches or builds, or does not exit with 0."""
        printed = io.StringIO()
        with mock.patch.object(commands, "fetch", side_effect=AssertionError("fetched")), \
                mock.patch.object(commands, "build", side_effect=AssertionError("built")), \
                contextlib.redirect_stdout(printed), self.assertRaises(SystemExit) as exited:
            commands.bench(argv)
        self.assertEqual(exited.exception.code, 0)
        return printed.getvalue()

    def test_help_prints_the_usage_wherever_a_subcommand_takes_it(self):
        for argv in (["--help"], ["ab", "--help"], ["ab", "-h"], ["ab", "layout", "--base", "main", "--help"],
                     ["kept", "--help"]):
            with self.subTest(argv=argv):
                self.assertIn("./dev.sh bench ab", self.help_of(argv))


if __name__ == "__main__":
    unittest.main()
