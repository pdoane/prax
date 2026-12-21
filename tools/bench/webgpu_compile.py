"""./dev.sh bench webgpu-compile: what compiling lib/draw's GPU programs costs a frame on WebGPU, in headless Chrome on
the machine's GPU adapter.

A case is one frame of a drawing or of a captured page. draw_bench renders it on a device of the slots tier, as a device
without bindless renders it, and names the graphics pipelines that the device created for it (--pipelines): those of
lib/draw's programs (draw_gpu_programs.slang) are the case's pipelines. A device without target reads, as WebGPU's,
reads the destination from a snapshot (drawReadSnapshot) where the slots tier reads its target. Each entry point is
compiled to WGSL as the build compiles it for WebGPU (cmake/shader_library.cmake), whose bytes the run reports.

The page (webgpu_compile.html) creates a case's pipelines as a frame asks for them, each entry point's code
beginning with a nonce: a fresh one in a fresh browser compiles cold; the same one again in the same browser finds its
cache warm. Its row's measures are the milliseconds until every pipeline compiled, cold and warm, over --rounds rounds
whose cases run in an order that turns each round. A frame draws once the pipelines that it cannot draw without have
compiled together, the generic program's among them; then those of the programs that the generic program stands in for
(specialized) compile together behind it: a row's "first" is the milliseconds until the former compiled, cold, and
"all" until every one did. Every pipeline of the cases also compiles alone, cold, one at a time, in a row of its own."""

import json
import os
import random
import re
import shutil
import statistics
import subprocess
import sys

from tools.bench import common

ROOT = common.ROOT
SOURCE = os.path.join(ROOT, "lib", "draw", "backends", "gpu", "src", "draw_gpu_programs.slang")
SLANGC = os.path.join(ROOT, "third_party", "downloads", "slang-src", "bin", "slangc")
PAGE = os.path.join(common.HERE, "webgpu_compile.html")

# The cases: a name, and draw_bench's arguments that render its frame first.
# The fragment entry points of the programs whose draws the generic program draws until their pipelines compile, and
# those of the programs whose variants other than zero (word 1) the program's variant zero draws until they compile.
SPECIALIZED = {"drawSolid", "drawGlyph", "drawImage"}
VARIED = {"drawGeneric", "drawRead", "drawReadSnapshot"}


def specialized(p):
    """Returns true if the generic program or a variant of its own stands in for a pipeline while it compiles."""
    return p["fragment"] in SPECIALIZED or (p["fragment"] in VARIED and len(p["words"]) > 1 and p["words"][1] != 0)

CASES = [
    ("features 01 fills", ["--collection", "features", "1"]),
    ("features 30 blend-modes", ["--collection", "features", "30"]),
    ("features 48 text-effects", ["--collection", "features", "48"]),
    ("gallery 03 koi", ["--collection", "gallery", "3"]),
    ("gallery 09 sunroom", ["--collection", "gallery", "9"]),
    ("page tranco-youtube-com", ["--collection", "pages", "--page",
                                 os.path.join(common.PAGES, "tranco-youtube-com.html")]),
    ("page regional-yahoo-co-jp", ["--collection", "pages", "--page",
                                   os.path.join(common.PAGES, "regional-yahoo-co-jp.html")]),
]


def options(parser):
    parser.add_argument("--rounds", type=int, default=3, help="rounds of every case, cold and warm; 3 by default")


def entry_points():
    """Returns the names of the source's entry points and their stages."""
    text = open(SOURCE, encoding="utf-8").read()
    out = {}
    for m in re.finditer(r'\[shader\("(\w+)"\)\][\s\\]*\n\s*[\w<>]+ (\w+)\(', text):
        out[m.group(2)] = m.group(1)
    return out


def wgsl(entry, stage, scratch):
    """Returns an entry point's WGSL, as the build compiles it for WebGPU."""
    out = os.path.join(scratch, entry + ".wgsl")
    command = [SLANGC, SOURCE, "-D", "PR_GPU_WEBGPU=1", "-D", "PR_DRAW_GPU_SLOTS=1", "-warnings-as-errors", "all",
               "-O2", "-matrix-layout-row-major", "-target", "wgsl", "-entry", entry, "-stage", stage,
               "-bindless-space-index", "2", "-I", os.path.join(ROOT, "lib"), "-I",
               os.path.join(ROOT, "lib", "gpu", "include"), "-o", out]
    subprocess.run(command, check=True)
    text = open(out, encoding="utf-8").read()
    text = re.sub(r"@interpolate\([a-z, ]*\) +([A-Za-z_])", r"\1", text)
    return "diagnostic(off, derivative_uniformity);\n" + text


def pipelines_of(args, case):
    """Returns the pipelines of lib/draw's programs that a case's first frame creates, and the count of other ones."""
    command = [common.binary(args.bin, "draw_bench"), "--renderer", "gpu", "--slots", "--pipelines"] + case
    rows = common.run_json(command, "draw_bench")
    entries = entry_points()
    out = []
    others = 0
    for p in rows[0].get("created", []):
        if p["vertex"] not in entries or p["fragment"] not in entries:
            others += 1
            continue
        if p["reads"]:
            p = dict(p, fragment="drawReadSnapshot", reads=False)
        out.append(p)
    return out, others


def timed(ms):
    """A measure of `ms` milliseconds, which no instructions of the engine's count."""
    return {"instructions": 0, "cycles": 0, "time": ms / 1000}


def run_page(scratch, job, together, nonces):
    """Runs the page for a job once per nonce in one browser, and returns each run's milliseconds by pipeline and its
    total."""
    from tools.build import commands
    import time
    runs = []
    with commands.ChromePage() as chrome:
        for nonce in nonces:
            chrome.logged.clear()
            chrome.open(os.path.join(scratch, "index.html"),
                        ["job=" + job, "together=" + ("1" if together else "0"), "nonce=" + str(nonce)])
            deadline = time.monotonic() + 120
            while time.monotonic() < deadline and not any("pr-done" in line for line in chrome.logged):
                chrome.message()
            errors = [line for line in chrome.logged if line.startswith("pr-error")]
            if errors:
                sys.exit("webgpu-compile: " + errors[0])
            pipes = [float(line.split()[2]) for line in chrome.logged if line.startswith("pr-pipe")]
            total = [float(line.split()[1]) for line in chrome.logged if line.startswith("pr-total")]
            runs.append((pipes, total[0] if total else 0.0))
    return runs


def run(args):
    scratch = os.path.join(common.dev.build_directory("build"), "webgpu_compile")
    shutil.rmtree(scratch, ignore_errors=True)
    os.makedirs(scratch)
    shutil.copy(PAGE, os.path.join(scratch, "index.html"))
    entries = entry_points()
    jobs = {}
    others = {}
    for name, case in CASES:
        jobs[name], others[name] = pipelines_of(args, case)
        jobs[name] = [dict(p, later=specialized(p)) for p in jobs[name]]
    # Every pipeline of the cases, once, each compiled alone.
    unique = {}
    for pipes in jobs.values():
        for p in pipes:
            unique.setdefault(json.dumps(p, sort_keys=True), p)
    jobs["each"] = list(unique.values())
    used = sorted({p[k] for p in jobs["each"] for k in ("vertex", "fragment")})
    code = {e: wgsl(e, entries[e], scratch) for e in used}
    with open(os.path.join(scratch, "jobs.json"), "w", encoding="utf-8") as f:
        json.dump({"entries": code, "jobs": jobs}, f)
    names = [name for name, _ in CASES]
    cold = {name: [] for name in names}
    first = {name: [] for name in names}
    warm = {name: [] for name in names}
    each = []
    for r in range(args.rounds):
        order = names[r % len(names):] + names[:r % len(names)]
        for name in order if r % 2 == 0 else order[::-1]:
            nonce = random.randint(1, 2 ** 30)
            (pipes, c), (_, w) = run_page(scratch, name, True, [nonce, nonce])
            cold[name].append(c)
            first[name].append(max([t for p, t in zip(jobs[name], pipes) if not specialized(p)] or [0]))
            warm[name].append(w)
        each.append(run_page(scratch, "each", False, [random.randint(1, 2 ** 30)])[0][0])
    rows = []
    print("%-28s %9s %6s %7s %10s %9s %9s %9s" % ("case", "pipelines", "first", "others", "wgsl KB", "first ms",
                                                   "all ms", "warm ms"))
    for name in names:
        size = sum(len(code[e]) for e in {p[k] for p in jobs[name] for k in ("vertex", "fragment")})
        essential = sum(1 for p in jobs[name] if not specialized(p))
        c = statistics.median(cold[name])
        f = statistics.median(first[name])
        w = statistics.median(warm[name])
        print("%-28s %9d %6d %7d %10.1f %9.0f %9.0f %9.0f" % (name, len(jobs[name]), essential, others[name],
                                                             size / 1024, f, c, w))
        rows.append({"name": name, "pipelines": len(jobs[name]), "first pipelines": essential,
                     "other pipelines": others[name], "wgsl bytes": size,
                     "counts": {"cold": timed(c), "first": timed(f), "warm": timed(w)}})
    print("\neach pipeline alone, cold, median ms over rounds:")
    for i, p in enumerate(jobs["each"]):
        ms = statistics.median(round_[i] for round_ in each)
        label = "%s+%s %s %s" % (p["vertex"], p["fragment"], p["words"], p["format"])
        print("  %8.0f  %s" % (ms, label))
        rows.append({"name": "pipeline " + label, "counts": {"cold": timed(ms)}})
    print("\nWGSL bytes by entry point:")
    for e in used:
        print("  %8d  %s" % (len(code[e]), e))
        rows.append({"name": "wgsl " + e, "wgsl bytes": len(code[e])})
    print("  %8d  all of them" % sum(len(code[e]) for e in used))
    return {"prax": rows}, [SOURCE, PAGE]
