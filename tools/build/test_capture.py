#!/usr/bin/env python3
"""Tests that a capture run of an example exits: it writes its picture and succeeds, or it fails once its timeout passes
and says what it waited for. Each run opens a window of its own while it lasts.

Usage: python3 -m tools.build.test_capture
"""

import os
import subprocess
import tempfile
import unittest

from tools import dev
from tools.suite import corpus

# The seconds past which a run that should have exited counts as one that never does.
RUN_LIMIT = 120


def run(*args):
    """Runs render_features with `args`, and returns the finished process, or skips the test if there is none."""
    path = dev.executable(corpus.BUILD, "render_features")
    if not os.path.exists(path) or not dev.darwin():
        raise unittest.SkipTest("no render_features in %s, or no window to run it in" % corpus.BUILD)
    return subprocess.run([path, *args], capture_output=True, text=True, timeout=RUN_LIMIT)


class CaptureTest(unittest.TestCase):
    def test_a_capture_writes_its_picture_and_succeeds(self):
        with tempfile.TemporaryDirectory() as directory:
            png = os.path.join(directory, "lights.png")
            done = run("--page", "lights", "--still", "--capture", png)
            self.assertEqual(done.returncode, 0, done.stderr)
            with open(png, "rb") as file:
                self.assertEqual(file.read(8), b"\x89PNG\r\n\x1a\n")

    def test_a_capture_that_never_comes_times_out_and_fails(self):
        # The path tracer never holds this many samples, so the capture waits for them until the timeout.
        with tempfile.TemporaryDirectory() as directory:
            png = os.path.join(directory, "never.png")
            done = run("--page", "lights", "--still", "--pathtrace", "--samples", "4000000000", "--capture-timeout",
                       "1", "--capture", png)
            if "with handles" not in done.stdout:
                self.skipTest("the device has no path tracer")
            self.assertEqual(done.returncode, 1)
            self.assertIn("the capture timed out waiting for the path tracer's samples", done.stderr)
            self.assertFalse(os.path.exists(png))


if __name__ == "__main__":
    unittest.main()
