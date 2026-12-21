"""The draw domain: lib/draw's renderers beside Blend2D and CoreGraphics (draw/draw_compare.cpp), on draw_features'
drawings and workloads and draw_gallery's scenes, each recorded as a lib/draw picture at the draw benchmark's size, and
on the captured pages of third_party/pages, loaded and laid out as the draw-pages benchmark loads them.

Speed: each engine renders each drawing onto pixels in memory, and lib/draw's GPU renderer onto a texture where a
device exists. Blend2D and CoreGraphics draw through lib/draw's translator walk, which rasterizes with Prax's CPU
renderer what an engine has no form of. A row whose engine rasterized something counts the images in its "raster"
column, and the totals of each collection, "all <collection>", sum only the drawings that no engine rasterized, so they
compare like with like. The GPU renderer's row compares on time, which holds the device's work. Each page is measured
in a program of its own, two at a time, so that a page that stops the program, which fails the run, loses no other's
rows.

Agreement: each drawing rendered by Blend2D and by CoreGraphics is checked against Prax's CPU renderer, reduced to cells
of 8 by 8 pixels so that the engines' antialiasing averages out: only gross differences fail, as missing content, a
wrong color or an effect out of place. The errata (draw/errata.txt) record where the other engine is wrong or lacks the
feature.
"""

import argparse
import json
import os
import subprocess

from compare import agreement, build, speed
from tools.bench import common


def measured(command):
    """Returns the rows that a run of the speed program printed, one per line, whatever its exit status, and whether it
    exited cleanly: a run that stopped partway still measured the rows that it printed."""
    done = subprocess.run(command, stdout=subprocess.PIPE)
    if done.returncode != 0:
        print("draw: %s exited %d" % (" ".join(os.path.basename(arg) for arg in command), done.returncode))
    return [json.loads(line) for line in done.stdout.decode("utf-8").splitlines() if line.strip()], done.returncode == 0


def totals(rows):
    """Returns a row for each engine and collection, "all <collection> (<n> drawings)", that sums the counts of the
    drawings that no engine rasterized."""
    rasterized = {row["name"] for row in rows if row.get("rasterized")}
    sums = {}
    drawings = {}
    for row in rows:
        if row["name"] in rasterized:
            continue
        collection = row["name"].split(" ", 1)[0]
        drawings.setdefault(collection, set()).add(row["name"])
        total = sums.setdefault((collection, row["engine"]), {})
        for measure, values in row["counts"].items():
            into = total.setdefault(measure, {})
            for key, value in values.items():
                into[key] = into.get(key, 0) + value
    out = []
    for (collection, engine), counts in sums.items():
        name = "all %s (%d drawings)" % (collection, len(drawings[collection]))
        out.append({"engine": engine, "name": name, "time": counts["time"]["time"], "counts": counts})
    return out


# A captured page that reads nothing beyond itself, which the check renders in place of the corpus.
CHECK_PAGE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "draw", "check", "check.html")


def compare(pages, cases, measure, speed_alone=False, agreement_alone=False, images=None):
    """Checks agreement and measures speed on the cases, the pages' among them, as `run` describes; returns false if
    either failed."""
    program = build.program("draw_compare")
    pages = [arg for page in pages for arg in ("--page", page)]
    ok = True
    if not speed_alone:
        ok = agreement.check(program, "draw", "draw", options=["--agree"] + pages, match=cases) and ok
    if not agreement_alone:
        command = [program]
        if images:
            os.makedirs(images, exist_ok=True)
            command += ["--images", os.path.abspath(images)]
        # Each page runs in a program of its own, so that a page that stops the program loses no other's rows.
        rows, clean = measured(command + cases)
        ok = ok and clean
        for at in range(0, len(pages), 2):
            more, clean = measured(command + pages[at:at + 2] + (cases or ["pages"]))
            rows += more
            ok = ok and clean
        engines = {}
        for row in rows + totals(rows):
            engines.setdefault(row.pop("engine"), []).append(row)
        speed.print_engines({"engines": engines}, measure)
    return ok


def run(argv, measure):
    parser = argparse.ArgumentParser(prog="./dev.sh compare draw", description=__doc__.split("\n")[0])
    parser.add_argument("--images", metavar="DIR", help="write what each engine rendered into DIR as PNGs")
    parser.add_argument("--pages", default=common.PAGES, help="a directory of captured pages; third_party/pages")
    parser.add_argument("--speed", action="store_true", help="measure speed alone")
    parser.add_argument("--agreement", action="store_true", help="check agreement alone")
    parser.add_argument("cases", nargs="*", help="drawings by part of the name, as 'features 01'; every drawing by "
                        "default")
    args = parser.parse_args(argv)
    pages = []
    if os.path.exists(os.path.join(args.pages, "pages.json")):
        pages = common.pages(args.pages)[:-1]
    else:
        print("draw: no pages under %s; ./dev.sh fetch pages fetches them" % args.pages)
    return compare(pages, args.cases, measure, args.speed, args.agreement, args.images)


def check():
    """Compares on the check page alone (CHECK_PAGE), so that the pages' cases keep running without the corpus; returns
    false if the comparison failed."""
    return compare([CHECK_PAGE], ["pages"], "instructions")
