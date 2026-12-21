#!/usr/bin/env python3
"""A census of what lib/draw's GPU renderer is asked to draw on the sites that people load, for decisions about what the
renderer must compute and what it may lower.

`run` loads each of the most loaded sites of Tranco's ranking (tools/pages/pages.py) live over the network in pr_shell,
renders it on the GPU renderer in a tall viewport, so that one plan holds most of the page, and writes the plan that it
drew (pr_shell --plan-dump) into a directory, as <rank>-<domain>.txt. A site that does not load in time, or has no page,
leaves no plan. Nothing is captured: a census needs what a page draws, not the page, so it reaches far more sites than
a capture can keep. The pages are live, so no two runs are the same measurement.

`tally` reads the plans of a directory and counts the draws by what they ask of the renderer: the form of their
coverage (its kind; upright or turned; square, elliptic, elliptic whose corners' boxes meet, or other corners), the
form of their clip, their paint, their flags and their blending. Each form is reported by the number of sites whose
plans hold it, with those sites named when they are few, and by draws and pixels. A decision about a form rests on the
sites that need it: a form that no site holds may be lowered to a general one; one that many hold must be fast.

Usage:
    python3 -m tools.pages.census run [--sites N] [--jobs N] [--timeout S] DIR
    python3 -m tools.pages.census tally [--named N] DIR...
"""

import argparse
import collections
import concurrent.futures
import os
import re
import struct
import subprocess
import sys
import urllib.parse

from tools.pages import pages

ROOT = pages.ROOT
SHELL = os.path.join(ROOT, "build", "pr_shell")

# The viewport that a site is laid out and drawn in, in CSS pixels: a desktop's width, and tall enough to hold most of
# a page, which the plan then covers whole.
VIEWPORT = "1280x8000"


def render(rank, url, directory, timeout):
    """Loads the site and writes its plan. Returns the site's file name, or None if it left no plan."""
    domain = urllib.parse.urlparse(url).hostname
    name = "%05d-%s.txt" % (rank, domain)
    path = os.path.join(directory, name)
    if os.path.exists(path):
        return name
    command = [SHELL, "--network", "--renderer", "gpu", "--timeout", str(timeout * 1000), "--viewport", VIEWPORT,
               "--plan-dump", path, "--html", url]
    try:
        subprocess.run(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=timeout + 15)
    except subprocess.TimeoutExpired:
        pass
    return name if os.path.exists(path) else None


def run(args):
    if not os.path.exists(SHELL):
        sys.exit("no %s; run ./dev.sh build --target pr_shell" % SHELL)
    os.makedirs(args.directory, exist_ok=True)
    pages.AGENT = pages.user_agent()
    urls = list(pages.tranco(args.sites))
    planned = 0
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        futures = [pool.submit(render, rank + 1, url, args.directory, args.timeout) for rank, url in enumerate(urls)]
        for done, future in enumerate(concurrent.futures.as_completed(futures), 1):
            planned += future.result() is not None
            if done % 100 == 0 or done == len(futures):
                print("%d of %d sites tried, %d planned" % (done, len(futures), planned), flush=True)


# ----------------------------------------------------------------------------------------------------------------------
# Tally

NUM = r"-?(?:Infinity|nan|[0-9.]+(?:e[-+]?[0-9]+)?)"


def numbers(text):
    return [float(x) for x in re.findall(NUM, text)]


def upright(by):
    """Whether a transform's linear part keeps the axes upright: a scale, or a scale and a quarter turn."""
    if by is None:
        return True
    a, b, c, d = by[:4]
    return (abs(b) < 1e-6 and abs(c) < 1e-6) or (abs(a) < 1e-6 and abs(d) < 1e-6)


def take_by(rest):
    m = re.match(r"\s*by((?:\s+%s){6})" % NUM, rest)
    if not m:
        return None, rest
    return numbers(m.group(1)), rest[m.end():]


def f32(x):
    """Rounds a number to the nearest float, as the renderer's arithmetic does."""
    return struct.unpack("f", struct.pack("f", x))[0]


def corners_meet(rect, radii):
    """Whether the boxes of an elliptic rectangle's corners' radii meet, so that the GPU renderer lowers it to a path
    (draw_gpu_segment.cpp's disjointCorners): those along a side span more than it, or opposite ones overlap."""
    width = f32(rect[2] - rect[0])
    height = f32(rect[3] - rect[1])
    r = []
    for k in range(4):
        x, y = f32(radii[2 * k]), f32(radii[2 * k + 1])
        r.append((min(x, width), min(y, height)) if x > 0 and y > 0 else (0.0, 0.0))
    apart = lambda a, b: f32(r[a][0] + r[b][0]) <= width or f32(r[a][1] + r[b][1]) <= height
    return not (f32(r[0][0] + r[1][0]) <= width and f32(r[3][0] + r[2][0]) <= width and
                f32(r[0][1] + r[3][1]) <= height and f32(r[1][1] + r[2][1]) <= height and apart(0, 2) and apart(1, 3))


def corner(rest):
    """Reads a rect with shaped corners: square, elliptic (`round`, or `meeting` where its corners' boxes meet), or
    other superellipses (`super`)."""
    m = re.match(r"\s*\(((?:\s*%s){4})\s*\)" % NUM, rest)
    rect = numbers(m.group(1))
    rest = rest[m.end():]
    kind = "square"
    m = re.match(r"\s*radii((?:\s+%s){8})" % NUM, rest)
    if m:
        kind = "meeting" if corners_meet(rect, numbers(m.group(1))) else "round"
        rest = rest[m.end():]
        m = re.match(r"\s*shapes((?:\s+%s){4})" % NUM, rest)
        if m:
            kind = "super"
            rest = rest[m.end():]
    return kind, rest


def classify(line):
    """Returns a draw's forms, by aspect, and its pixels."""
    m = re.match(r"\s*draw (\S+) \[ (%s) (%s) (%s) (%s) \](.*)" % (NUM, NUM, NUM, NUM), line)
    kind = m.group(1)
    x0, y0, x1, y1 = (float(m.group(i)) for i in range(2, 6))
    pixels = max(0, x1 - x0) * max(0, y1 - y0)
    rest = m.group(6)
    form = kind
    if kind in ("rect", "corner-rect", "ring", "shadow"):
        q = re.match(r"\s*quad\s*\(((?:\s*%s){4})\s*\)" % NUM, rest)
        rest = rest[q.end():]
        by, rest = take_by(rest)
        turn = "upright" if upright(by) else "turned"
        if kind == "rect":
            form = "rect/%s" % turn
        elif kind == "corner-rect":
            c, rest = corner(rest.replace(" shape", "", 1))
            form = "corner-rect/%s/%s" % (turn, c)
        elif kind == "ring":
            outer, rest = corner(rest.replace(" outer", "", 1))
            inner, rest = corner(rest.replace(" inner", "", 1))
            form = "ring/%s/%s-%s" % (turn, outer, inner)
        else:
            which = "inner" if rest.startswith(" inner") else "drop"
            c, rest = corner(rest.split(" ", 2)[2])
            form = "shadow/%s/%s/%s" % (turn, which, c)
    elif kind == "path":
        p = re.match(r"\s*contours (\d+) points (\d+)( even-odd)?", rest)
        form = "path" + ("/even-odd" if p.group(3) else "")
    paint = "none"
    pm = re.search(r" paint (\S+)", rest)
    if pm:
        paint = pm.group(1)
        paint += "/nine-slice" if " nine-slice" in rest else ""
        paint += "/mapped" if " mapped" in rest else ""
    clip = "none"
    cm = re.search(r" clip \(((?:\s*%s){4})\s*\)(.*)" % NUM, rest)
    if cm:
        after = cm.group(2)
        clip = "rect"
        if after.startswith(" wedge"):
            clip = "wedge"
        elif after.startswith(" shape") or after.startswith(" outside"):
            which = after.split()[0]
            c, after = corner(after[len(which) + 1:])
            by, _ = take_by(after)
            clip = "%s/%s/%s" % (which, "upright" if upright(by) else "turned", c)
        if " mask-slot" in after:
            clip += "+mask"
    # The flags end the line, Linear last, so a paint named linear is never taken for the flag.
    words = rest.split()
    flags = [w for w in ("aliased", "reads", "writes", "knockout", "opaque") if w in words]
    if words[-1:] == ["linear"]:
        flags.append("linear-light")
    blend = []
    for word in ("composite", "blend"):
        bm = re.search(r" %s (\d+)" % word, rest)
        if bm:
            blend.append(word + bm.group(1))
    return {
        "coverage": [form], "clip": [clip], "paint": [paint], "flags": flags or ["-"], "blending": blend or ["-"],
        "coverage | clip": ["%s | %s" % (form, clip)], "coverage | paint": ["%s | %s" % (form, paint)],
    }, pixels


def tally(args):
    draws = collections.defaultdict(collections.Counter)
    pixels = collections.defaultdict(collections.Counter)
    sites = collections.defaultdict(lambda: collections.defaultdict(set))
    total = set()
    for directory in args.directories:
        for name in sorted(os.listdir(directory)):
            if not name.endswith(".txt"):
                continue
            site = name[:-4]
            total.add(site)
            with open(os.path.join(directory, name), errors="replace") as f:
                for line in f:
                    if not line.startswith("    draw "):
                        continue
                    forms, area = classify(line)
                    for aspect, values in forms.items():
                        for value in values:
                            draws[aspect][value] += 1
                            pixels[aspect][value] += area
                            sites[aspect][value].add(site)
    print("%d sites" % len(total))
    for aspect in draws:
        print("\n== %s" % aspect)
        for value, _ in sorted(sites[aspect].items(), key=lambda item: -len(item[1])):
            held = sites[aspect][value]
            named = " ".join(sorted(held)) if len(held) <= args.named else ""
            print("  %-56s sites %5d (%5.1f%%)  draws %8d  Mpx %9.2f  %s" % (
                value, len(held), 100.0 * len(held) / max(1, len(total)), draws[aspect][value],
                pixels[aspect][value] / 1e6, named))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    r = commands.add_parser("run")
    r.add_argument("--sites", type=int, default=2000, help="the most loaded sites to try; 2000 by default")
    r.add_argument("--jobs", type=int, default=4, help="sites loaded at once; 4 by default")
    r.add_argument("--timeout", type=int, default=20, help="seconds that a site may take to load; 20 by default")
    r.add_argument("directory")
    t = commands.add_parser("tally")
    t.add_argument("--named", type=int, default=5, help="name the sites of a form held by at most this many")
    t.add_argument("directories", nargs="+")
    args = parser.parse_args()
    (run if args.command == "run" else tally)(args)


if __name__ == "__main__":
    main()
