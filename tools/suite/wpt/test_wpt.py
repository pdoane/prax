"""Tests of the WPT runner that need neither WPT's checkout nor a shell: how it finds the tests of a directory. The
tests that drive pr_shell against the checkout and its server are a stress test (tools/suite/wpt/stress_runner.py).
"""

import os
import tempfile
import unittest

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


if __name__ == "__main__":
    unittest.main()
