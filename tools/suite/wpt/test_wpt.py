"""Tests of the WPT runner that need neither WPT's checkout nor a shell: how it finds a checkout's tests, and how it
reads a crashtest's end. The tests that drive pr_shell against the checkout and its server are a
stress test (tools/suite/wpt/stress_runner.py).
"""

import os
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from tools.suite.wpt import wpt

class DiscoveryTests(unittest.TestCase):
    def test_finds_what_the_wpt_manifest_finds(self):
        harness = '<script src="/resources/testharness.js"></script>'
        pages = {
            "a.html": harness,
            "b-ref.html": "<p>reference",
            "b.html": '<link rel="match" href="b-ref.html"><p>reftest',
            "support/c.html": harness,
            "crashtests/d.html": "<p>crash",
            "charset/e.html": harness.encode("utf-16-le"),
            "notes.txt": harness,
            "f.any.js": "test(() => {});",
            "g.window.js": "test(() => {});",
            "h.worker.js": "test(() => {});",
        }
        with tempfile.TemporaryDirectory() as root:
            for name, text in pages.items():
                path = os.path.join(root, name)
                os.makedirs(os.path.dirname(path), exist_ok=True)
                data = b"\xff\xfe" + text if isinstance(text, bytes) else text.encode("utf-8")
                with open(path, "wb") as page:
                    page.write(data)
            found = [(name, kind) for _, name, kind in wpt.discover(root, [""])]
        self.assertEqual(found, [("a.html", wpt.TESTHARNESS),
                                 ("b.html", wpt.REFTEST),
                                 ("f.any.js", wpt.TESTHARNESS),
                                 ("g.window.js", wpt.TESTHARNESS),
                                 ("charset/e.html", wpt.TESTHARNESS),
                                 ("crashtests/d.html", wpt.CRASHTEST)])

    def test_a_test_runs_once_for_each_variant_it_names(self):
        harness = '<script src="/resources/testharness.js"></script>'
        pages = {
            "a.html": harness
            + '<meta name="variant" content="?x=1"><meta content="#y" name=variant>',
            "b.any.js": "// META: variant=?one\n// META: variant=?two\ntest(() => {});",
            "c.html": harness,
        }
        with tempfile.TemporaryDirectory() as root:
            for name, text in pages.items():
                with open(os.path.join(root, name), "w", encoding="utf-8", newline="\n") as page:
                    page.write(text)
            found = [name for _, name, _ in wpt.discover(root, [""])]
        self.assertEqual(found,
                         ["a.html?x=1", "a.html#y", "b.any.js?one", "b.any.js?two", "c.html"])
        self.assertEqual(wpt.page_of("a.html?x=1"), "a.html")
        self.assertEqual(wpt.module_of("css/css-a/a.html?x=a/b"),
                         "css/css-a")


class CrashtestTests(unittest.TestCase):
    def test_a_crashtest_passes_a_document_that_is_not_well_formed_and_fails_any_other_failure(self):
        def outcome(stderr):
            process = subprocess.CompletedProcess([], 1, "", stderr)
            # The shell's run is stood in for, with the script that it would wait on, which is WPT's checkout's.
            with patch.object(wpt.LANES, "run", return_value=process), patch.object(wpt, "capture_wait"):
                return wpt.crash("shell", wpt.Test("page.xhtml")).harness
        self.assertIsNone(outcome("page.xhtml: XML Parsing Error: an element is not closed\n"))
        self.assertEqual(outcome("page.xhtml: HTML load failed: Io\n"), "CRASH: page.xhtml: HTML load failed: Io")


if __name__ == "__main__":
    unittest.main()
