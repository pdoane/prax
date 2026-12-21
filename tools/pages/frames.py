#!/usr/bin/env python3
"""Renders frames of each captured page with each renderer, and checks each against what it must be.

The corpus is the pages under third_party/pages that tools/pages/pages.py captured with everything that they load. Each
page runs in pr_shell on a virtual clock, which moves only while the page waits, so nothing that the page animates
moves between its frames. Once the page is ready, pr_shell renders it, paints it again and renders the second paint
with the same renderer and frame (pr_shell --render-again), as a host's next frame of a page at rest. Then it scrolls
the page down by half the viewport for each of --scroll-frames frames, as a browser's compositor scrolls between
paints, and renders each frame both with that renderer and with a new one, a fresh plan (pr_shell --scroll-frames).
The frames after the first reuse what the frames before left behind: what layout recorded, the planner's chunks and
retained surfaces, and the caches of the renderer and its executor.

A page and a renderer make two cases: <page>:<renderer>, which passes if the second frame's pixels are the first's, and
<page>:<renderer>:scrolled, which passes if each scrolled frame's pixels are those of its fresh plan within a level,
which the rounding of coordinates that a scroll moves makes. A failing case
keeps its frames in --keep's directory if it names one: <page>-<renderer>.png and <page>-<renderer>-again.png, and
<page>-<renderer>-scroll<N>.png and <page>-<renderer>-scroll<N>-fresh.png for the first scrolled frame that differs.

Usage: python3 -m tools.pages.frames [--binary PATH] [--pages DIR] [--renderer cpu|gpu]... [--viewport WxH]
                                     [--scroll-frames N] [--keep DIR] [--jobs N] [--timeout S] [PAGE]...
"""

import argparse
import concurrent.futures
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

from tools.suite import corpus

PAGES = os.path.join(corpus.ROOT, "third_party", "pages")
SHELL = corpus.binary("pr_shell")
RENDERERS = ("cpu", "gpu")


def check(args, capture, renderer, directory):
    """Renders the capture's frames with the renderer, written into `directory`. Returns why each check failed, the
    second frame's and the scrolled frames', or None for one that passed."""
    name = os.path.basename(capture)[:-len(".json")]
    screenshot = os.path.join(directory, "%s-%s.png" % (name, renderer))
    command = [args.binary, "--virtual-time", "--timeout", str(int(args.timeout * 1000)), "--viewport", args.viewport,
               "--renderer", renderer, "--render-again", "--scroll-frames", str(args.scroll_frames),
               "--screenshot", screenshot, "--html", capture]
    try:
        done = subprocess.run(command, capture_output=True, text=True, timeout=args.timeout * 2 * corpus.SLOWDOWN)
    except subprocess.TimeoutExpired:
        return "timed out", "timed out"
    again = re.search(r"the second rendering differs from the first in (\d+) pixels", done.stderr)
    scrolled = re.search(r"scrolled frame (\d+) differs from a fresh plan in (\d+) pixels", done.stderr)
    if done.returncode != 0 and not again and not scrolled:
        # A failed assertion says more than the stack that follows it.
        lines = [line for line in done.stderr.strip().splitlines() if line.strip()]
        asserted = [line for line in lines if "assertion failed" in line]
        why = (asserted or lines or ["exited %d" % done.returncode])[-1]
        return why, why
    if not again and not scrolled:
        os.remove(screenshot)
    return (("the second frame differs in %s pixels" % again.group(1)) if again else None,
            ("scrolled frame %s differs from a fresh plan in %s pixels" % scrolled.groups()) if scrolled else None)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    corpus.outcome_arguments(ap)
    ap.add_argument("--binary", default=SHELL, help="the shell that renders the pages")
    ap.add_argument("--pages", dest="directory", default=PAGES, help="the directory of captured pages")
    ap.add_argument("--renderer", dest="renderers", action="append", choices=RENDERERS,
                    help="a renderer to check, which may repeat; every one by default")
    ap.add_argument("--viewport", default="1280x900", help="the viewport that the pages are laid out in")
    ap.add_argument("--scroll-frames", type=int, default=8,
                    help="how many frames each page scrolls by half the viewport, each checked against a fresh plan")
    ap.add_argument("--keep", metavar="DIR", help="the directory that keeps the frames of each failing case")
    ap.add_argument("--jobs", type=int, default=os.cpu_count(), help="how many cases run at once")
    ap.add_argument("--timeout", type=float, default=60, help="seconds of the virtual clock that a page may take")
    ap.add_argument("pages", nargs="*", help="pages under third_party/pages by name; every captured one by default")
    args = ap.parse_args()
    corpus.require(args.binary, "pr_shell")
    renderers = args.renderers or list(RENDERERS)

    captures = sorted(glob.glob(os.path.join(args.directory, "*.json")))
    captures = [c for c in captures if os.path.basename(c) != "pages.json"]
    if args.pages:
        captures = [c for c in captures
                    if os.path.splitext(os.path.basename(c))[0] in args.pages
                    or os.path.basename(c)[:-len(".json")] + ".html" in args.pages]
    if not captures:
        sys.exit("no captured pages under %s; run ./dev.sh pages roll" % args.directory)

    directory = tempfile.mkdtemp(prefix="pr-frames-")
    try:
        cases = [(c, r) for c in captures for r in renderers]
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            running = {case: pool.submit(check, args, case[0], case[1], directory) for case in cases}
            failures = {}
            for (capture, renderer), f in running.items():
                again, scrolled = f.result()
                failures[(capture, renderer, "")] = again
                failures[(capture, renderer, ":scrolled")] = scrolled
        if args.keep:
            os.makedirs(args.keep, exist_ok=True)
            for frame in os.listdir(directory):
                shutil.move(os.path.join(directory, frame), os.path.join(args.keep, frame))
    finally:
        shutil.rmtree(directory, ignore_errors=True)

    def key(case):
        return "%s:%s%s" % (os.path.basename(case[0])[:-len(".json")], case[1], case[2])

    failed = [(key(case), why) for case, why in failures.items() if why is not None]
    print("%d of %d cases render frames that match their checks" % (len(failures) - len(failed), len(failures)))
    corpus.outcomes(args, {key(case): 0 if why is not None else 1 for case, why in failures.items()})
    if failed:
        print("\n%d case(s) failed:" % len(failed))
        for name, why in sorted(failed):
            print("  %s\n      %s" % (name, why))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
