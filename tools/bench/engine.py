"""Runs the engine benchmarks. Their harnesses measure what only the engine exposes, so no browser runs them. Each run
takes the parsed arguments, with the directory of the harnesses as `args.bin`, and returns its rows by engine and the
files that it read. tools/bench/registry.py says what each benchmark measures, and the harness's source says how."""

import concurrent.futures
import glob
import json
import os
import subprocess
import sys

from tools.bench import common
from tools.bench import gen_limits

def by_engine(args, harness, extra):
    """Runs a harness whose rows each name the engine that measured them, and returns the rows by engine, without that
    member."""
    engines = {}
    for row in common.run_json([common.binary(args.bin, harness)] + extra, harness):
        engines.setdefault(row.pop("engine"), []).append(row)
    return engines


# ----------------------------------------------------------------------------------------------------------------------
# frame

# The stylesheet that the page of cards uses.
BOOTSTRAP = os.path.join(common.ROOT, "third_party", "css", "bootstrap.css")

# The number of cards on the large page. The harness's default is 100. The cost of a change should depend on what the
# change reaches, not on what the page holds, so a row whose cost grows with the page is a defect.
LARGE = 2000


def frame(args):
    if not os.path.exists(BOOTSTRAP):
        sys.exit("no stylesheets under third_party/css; run ./dev.sh fetch css")
    harness = common.binary(args.bin, "frame_bench")
    rows = common.run_json([harness, BOOTSTRAP], "frame_bench")
    for row in common.run_json([harness, "--cards", str(LARGE), BOOTSTRAP], "frame_bench"):
        # Loading is measured on the default page alone.
        if row["name"].startswith("frame "):
            row["name"] += " (%d cards)" % LARGE
            rows.append(row)
    return {"prax": rows}, [BOOTSTRAP]


# ----------------------------------------------------------------------------------------------------------------------
# lists

def lists(args):
    return {"prax": common.run_json([common.binary(args.bin, "list_bench")], "list_bench")}, []


# ----------------------------------------------------------------------------------------------------------------------
# limits

def limits(args):
    """Each row is a document of the limits generator (gen_limits.py), drawn or printed whole. The documents are
    written into the build from their generator, which is the run's input: a change to it is a change to what the rows
    measure."""
    harness = common.binary(args.bin, "limits_bench")
    paths = gen_limits.write(os.path.join(os.path.dirname(harness), "limits"))
    rows = common.run_json([harness, *paths], "limits_bench")
    return {"prax": rows}, [os.path.join(common.ROOT, "tools", "bench", "gen_limits.py")]


# ----------------------------------------------------------------------------------------------------------------------
# print

def print_document(args):
    return {"prax": common.run_json([common.binary(args.bin, "print_bench")], "print_bench")}, []


# ----------------------------------------------------------------------------------------------------------------------
# ui

def ui(args):
    """Measures frames of the generated trees and, where the build has a GPU device, whole frames of the editor
    fixture (tools/bench/editor_bench)."""
    rows = common.run_json([common.binary(args.bin, "ui_bench")], "ui_bench")
    path = os.path.join(args.bin, "editor_bench")
    if os.path.exists(path):
        rows += common.run_json([path], "editor_bench")
    return {"prax": rows}, []


# ----------------------------------------------------------------------------------------------------------------------
# shape

def shape_options(parser):
    parser.add_argument("samples", nargs="*", help="samples by the start of the name; every sample by default")


def shape(args):
    """Each row is a shaper's measure of a sample. The built-in shaper's rows are filed as prax."""
    return by_engine(args, "shape_bench", args.samples), []


# ----------------------------------------------------------------------------------------------------------------------
# text-edit

def text_edit(args):
    return {"prax": common.run_json([common.binary(args.bin, "text_edit_bench")], "text_edit_bench")}, []


def text_view(args):
    return {"prax": common.run_json([common.binary(args.bin, "text_view_bench")], "text_view_bench")}, []


# ----------------------------------------------------------------------------------------------------------------------
# flex

def flex_options(parser):
    parser.add_argument("trees", nargs="*", help="trees by the start of the name; every tree by default")


def flex(args):
    """Each row is lib/layout's measure of a tree, filed as prax."""
    return by_engine(args, "flex_bench", args.trees), []


# ----------------------------------------------------------------------------------------------------------------------
# vterm

def vterm_options(parser):
    parser.add_argument("workloads", nargs="*", help="workloads by the start of the name; every workload by default")


def vterm(args):
    """Runs vterm_bench. Each row is lib/vterm's measure of a workload, filed as prax."""
    return by_engine(args, "vterm_bench", args.workloads), []


# ----------------------------------------------------------------------------------------------------------------------
# page-changes

# The number of elements changed on each page. It is large enough that each kind of change meets several kinds of
# element, and small enough that the slowest page finishes quickly.
ELEMENTS = 6

# The time limit in seconds for one page's changes. The slowest page takes a few seconds, so a page that reaches the
# limit has hung. The run names that page and fails instead of waiting for it.
DEADLINE = 60


def page_changes_options(parser):
    parser.add_argument("--pages", default=common.PAGES, help="a directory of captured pages; third_party/pages")
    parser.add_argument("--elements", type=int, default=ELEMENTS)
    parser.add_argument("--jobs", type=int, default=os.cpu_count())
    parser.add_argument("names", nargs="*", help="pages by a word of the name; every page by default")


def run_page(harness, capture, page, elements):
    """Returns the harness's report for one page, or None if the harness failed."""
    try:
        done = subprocess.run([harness, "--no-verify", "--counts", "--elements", str(elements), capture, page],
                              capture_output=True, text=True, timeout=DEADLINE)
    except subprocess.TimeoutExpired:
        print("%s: stopped after %ds" % (os.path.basename(page), DEADLINE), file=sys.stderr)
        return None
    if done.returncode != 0:
        lines = done.stderr.strip().splitlines()
        print("%s: %s" % (os.path.basename(page), lines[-1] if lines else "exited %d" % done.returncode),
              file=sys.stderr)
        return None
    return json.loads(done.stdout)


def add(total, counts):
    """Adds each measure in `counts` into `total`. Both are maps from a measure's name to its counters."""
    for key, values in counts.items():
        into = total.setdefault(key, {})
        for name, value in values.items():
            into[name] = into.get(name, 0) + value


def page_changes(args):
    """Each row is one kind of change on one page. Its counts are the total cost of the frames after those changes. The
    rows named "all" sum each kind of change over all pages. Pages run concurrently, one process each."""
    directory = args.pages
    harness = common.binary(args.bin, "invalidation")
    if not os.path.exists(os.path.join(directory, "pages.json")):
        sys.exit("no pages under %s; run ./dev.sh fetch pages" % directory)
    names = [os.path.basename(page)[:-len(".html")] for page in common.pages(directory)[:-1]]
    if args.names:
        names = [n for n in names if any(word in n for word in args.names)]

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        reports = list(pool.map(lambda n: run_page(harness, os.path.join(directory, n + ".json"),
                                                os.path.join(directory, n + ".html"), args.elements), names))
    if any(report is None for report in reports):
        common.failed = True

    rows = []
    totals = {}
    frames = {}
    for name, report in zip(names, reports):
        if report is None:
            continue
        for kind in report["kinds"]:
            rows.append({"name": "%s %s" % (name, kind["name"]), "frames": kind["frames"],
                         "time": kind["counts"]["time"]["time"], "counts": kind["counts"]})
            add(totals.setdefault(kind["name"], {}), kind["counts"])
            frames[kind["name"]] = frames.get(kind["name"], 0) + kind["frames"]
    for kind, counts in totals.items():
        rows.append({"name": "all " + kind, "frames": frames[kind], "time": counts["time"]["time"], "counts": counts})
    return {"prax": rows}, common.pages(directory) + common.captures(directory)


# ----------------------------------------------------------------------------------------------------------------------
# long-doc

DOCS = os.path.join(common.ROOT, "third_party", "docs")


def long_doc_options(parser):
    parser.add_argument("--restyle-threads", help="the harness's option, to compare configurations")
    parser.add_argument("documents", nargs="*", help="documents under third_party/docs by name; all by default")


def long_doc(args):
    """Each row holds the cost of a measure's median sample, and the latencies of the paced load."""
    harness = common.binary(args.bin, "doc_bench")
    documents = sorted(glob.glob(os.path.join(DOCS, "*.html")))
    if args.documents:
        documents = [d for d in documents if os.path.splitext(os.path.basename(d))[0] in args.documents]
    if not documents:
        sys.exit("no documents under third_party/docs; run ./dev.sh fetch docs")
    options = []
    if args.restyle_threads is not None:
        options += ["--restyle-threads", args.restyle_threads]
    rows = []
    for document in documents:
        name = os.path.splitext(os.path.basename(document))[0]
        for row in common.run_json([harness, document] + options, "doc_bench"):
            row["name"] = name + " " + row["name"]
            rows.append(row)
    return {"prax": rows}, documents


# ----------------------------------------------------------------------------------------------------------------------
# pdf-doc

# The long PDFs that pdf-doc reads. vulkan.pdf is the long specification of long-doc (third_party/docs/vulkan.html),
# printed by the working tree's release pr_shell as `./dev.sh document` prints it, and kept under the release build: it
# is printed again only once it is missing or older than the page, so that both sides of an A/B read the same bytes, and
# a writer that prints it differently is measured once its copy is deleted. pdf.pdf is pdf.js's copy of the PDF 1.7
# specification, a long PDF that another writer made.
PDF_DOCS = {
    "vulkan": os.path.join(DOCS, "vulkan.html"),
    "pdf": os.path.join(common.ROOT, "third_party", "pdf.js-links", "pdf.pdf"),
}


def pdf_doc_options(parser):
    parser.add_argument("--scroll", default="500", metavar="PAGES",
                        help="the pages that the scroll draws, from the first; 500 by default")
    parser.add_argument("documents", nargs="*", help="documents by name (%s); all by default" % ", ".join(PDF_DOCS))


def printed_pdf(page):
    """Returns the PDF of the HTML page `page` that the release pr_shell prints, printing it if it is missing or older
    than the page."""
    out = os.path.join(common.RELEASE, "bench-pdfs", os.path.splitext(os.path.basename(page))[0] + ".pdf")
    if os.path.exists(out) and os.path.getmtime(out) >= os.path.getmtime(page):
        return out
    os.makedirs(os.path.dirname(out), exist_ok=True)
    partial = out + ".partial"
    print("printing %s to %s" % (page, out), file=sys.stderr)
    subprocess.run([common.binary(common.RELEASE, "pr_shell"), "--pdf", partial, "--html", page], check=True,
                   stdout=subprocess.DEVNULL)
    os.replace(partial, out)
    return out


def pdf_doc(args):
    """Each row is a measure of a long PDF: read through lib/pdf, as a reader opens, shows, jumps through, reads and
    searches it (tools/bench/pdf_bench.cpp), and shown in the browser's PDF viewer, whose rows are long-doc's under
    "viewer" (tools/bench/doc_bench.cpp)."""
    harness = common.binary(args.bin, "pdf_bench")
    viewer = common.binary(args.bin, "doc_bench")
    names = args.documents or list(PDF_DOCS)
    unknown = [name for name in names if name not in PDF_DOCS]
    if unknown:
        sys.exit("no PDF document named %s; the documents are %s" % (", ".join(unknown), ", ".join(PDF_DOCS)))
    documents = []
    for name in names:
        source = PDF_DOCS[name]
        if not os.path.exists(source):
            sys.exit("no %s; run ./dev.sh fetch docs pdf_corpora" % source)
        documents.append(printed_pdf(source) if source.endswith(".html") else source)
    rows = []
    for document in documents:
        rows += common.run_json([harness, document, "--scroll", args.scroll], "pdf_bench")
        name = os.path.basename(document)
        for row in common.run_json([viewer, document], "doc_bench"):
            row["name"] = name + " viewer " + row["name"]
            rows.append(row)
    return {"prax": rows}, documents


# ----------------------------------------------------------------------------------------------------------------------
# draw


def draw_options(parser):
    parser.add_argument("--renderer", action="append", default=[], metavar="NAME",
                        help="a renderer configuration to measure; the viewer's default, gpu, by default")
    parser.add_argument("--collection", action="append", default=[], metavar="WORD",
                        help="a collection to measure, by a word of its name; the features by default")
    parser.add_argument("--pixel-ratio", type=float, default=None,
                        help="target pixels per unit of the drawings; 2 by default")
    parser.add_argument("--images", default=None, metavar="DIR",
                        help="a directory to write what each row rendered into, as a PNG named for the row")
    parser.add_argument("--plans", default=None, metavar="DIR",
                        help="a directory to write the plan that each row on a device drew into, as text")
    parser.add_argument("--slots", action="store_true",
                        help="render on a device of the slots tier, as a device without bindless tables does")
    parser.add_argument("drawings", nargs="*", help="drawings by number or by a word of the name; all by default")


def draw(args):
    """Each row is a drawing on one renderer configuration. It holds the cost of recording the picture, the CPU cost
    of rendering it, the time that a device spent executing it, and what the render produced. A drawing that changes
    what it draws keeps its row's name but measures something else, so the sources of the drawings are the run's
    inputs."""
    command = [common.binary(args.bin, "draw_bench")]
    for renderer in args.renderer:
        command += ["--renderer", renderer]
    for collection in args.collection:
        command += ["--collection", collection]
    if args.pixel_ratio is not None:
        command += ["--pixel-ratio", str(args.pixel_ratio)]
    if args.images is not None:
        os.makedirs(args.images, exist_ok=True)
        command += ["--images", os.path.abspath(args.images)]
    if args.plans is not None:
        os.makedirs(args.plans, exist_ok=True)
        command += ["--plans", os.path.abspath(args.plans)]
    if args.slots:
        command += ["--slots"]
    rows = common.run_json(command + args.drawings, "draw_bench")
    drawings = os.path.join(common.ROOT, "examples", "draw_features")
    return {"prax": rows}, sorted(glob.glob(os.path.join(drawings, "*.cpp")) + glob.glob(os.path.join(drawings, "*.h")))


def draw_plan_options(parser):
    parser.add_argument("--images", default=None, metavar="DIR",
                        help="a directory to write each drawing into, rendered by lib/draw's CPU renderer, as a PNG")
    parser.add_argument("--plans", default=None, metavar="DIR",
                        help="a directory to write the plan that the GPU executor ran for each drawing into, as text")
    parser.add_argument("drawings", nargs="*", help="drawings by a word of the row's name; all by default")


def draw_plan(args):
    """Each row is a drawing of draw_features, recorded into a picture, planned anew and planned steady, and rendered in
    steady frames by lib/draw's GPU executor where the build has it. The drawings' sources, the planner's and the GPU
    executor's are the run's inputs."""
    command = [common.binary(args.bin, "draw_plan_bench")]
    if args.images is not None:
        os.makedirs(args.images, exist_ok=True)
        command += ["--images", os.path.abspath(args.images)]
    if args.plans is not None:
        os.makedirs(args.plans, exist_ok=True)
        command += ["--plans", os.path.abspath(args.plans)]
    rows = common.run_json(command + args.drawings, "draw_plan_bench")
    drawings = os.path.join(common.ROOT, "examples", "draw_features")
    planner = os.path.join(common.ROOT, "lib", "draw", "src")
    executor = os.path.join(common.ROOT, "lib", "draw", "backends", "gpu", "src")
    sources = []
    for directory in (drawings, planner, executor):
        sources += glob.glob(os.path.join(directory, "*.cpp")) + glob.glob(os.path.join(directory, "*.h"))
    sources += glob.glob(os.path.join(executor, "*.slang"))
    return {"prax": rows}, sorted(sources)


# ----------------------------------------------------------------------------------------------------------------------
# draw-pages

# The renderers that the pages render with by default: lib/draw's GPU renderer, which the viewer opens on, and its CPU
# renderer.
PAGE_RENDERERS = ["gpu", "cpu"]


def draw_pages_options(parser):
    parser.add_argument("--pages", default=common.PAGES, help="a directory of captured pages; third_party/pages")
    parser.add_argument("--renderer", action="append", default=[], metavar="NAME",
                        help="a renderer configuration to measure; %s by default" % " and ".join(PAGE_RENDERERS))
    parser.add_argument("--pixel-ratio", type=float, default=None,
                        help="target pixels per CSS pixel; 2 by default")
    parser.add_argument("--images", default=None, metavar="DIR",
                        help="a directory to write what each row rendered into, as a PNG named for the row")
    parser.add_argument("--plans", default=None, metavar="DIR",
                        help="a directory to write the plan that each row on a device drew into, as text")
    parser.add_argument("names", nargs="*", help="pages by a word of the name; every page by default")


def draw_pages(args):
    """Each row is a captured page on one renderer configuration, as the draw benchmark's rows are (draw_bench's Pages
    collection): the cost of playing the page's scene, and of rendering the play. The rows named "all pages" sum each
    measure over the pages, by renderer, and the recordings in a row of their own."""
    directory = args.pages
    if not os.path.exists(os.path.join(directory, "pages.json")):
        sys.exit("no pages under %s; run ./dev.sh fetch pages" % directory)
    pages = common.pages(directory)[:-1]
    command = [common.binary(args.bin, "draw_bench"), "--collection", "pages"]
    for renderer in args.renderer or PAGE_RENDERERS:
        command += ["--renderer", renderer]
    if args.pixel_ratio is not None:
        command += ["--pixel-ratio", str(args.pixel_ratio)]
    if args.images is not None:
        os.makedirs(args.images, exist_ok=True)
        command += ["--images", os.path.abspath(args.images)]
    if args.plans is not None:
        os.makedirs(args.plans, exist_ok=True)
        command += ["--plans", os.path.abspath(args.plans)]
    for page in pages:
        command += ["--page", page]
    rows = common.run_json(command + args.names, "draw_bench")
    totals = {}
    recorded = {}
    for row in rows:
        counts = dict(row["counts"])
        if "record" in counts:
            add(recorded, {"record": counts.pop("record")})
        add(totals.setdefault(row["name"].split(" / ", 1)[1], {}), counts)
    rows += [{"name": "all pages / " + renderer, "counts": counts} for renderer, counts in totals.items()]
    if recorded:
        rows.append({"name": "all pages", "counts": recorded})
    return {"prax": rows}, common.pages(directory) + common.captures(directory)


# ----------------------------------------------------------------------------------------------------------------------
# image-decode

IMAGES = os.path.join(common.ROOT, "third_party", "wpt", "images")

# Images in the directory that the decoders refuse, as browsers do: the ones that WPT breaks on purpose.
REFUSED = {"broken.png", "undecodable.png"}


def image_decode_options(parser):
    parser.add_argument("images", nargs="*", help="images by a word of the name; all images by default")


def image_decode(args):
    """Each row is an image. It holds the image's size and pixel count, the cost of decoding it into RGBA8 and, for a
    PNG, the cost of inflating its pixel data alone."""
    files = sorted(f for f in glob.glob(os.path.join(IMAGES, "*.png")) + glob.glob(os.path.join(IMAGES, "*.jpg"))
                   if os.path.basename(f) not in REFUSED)
    if args.images:
        files = [f for f in files if any(word in os.path.basename(f) for word in args.images)]
    return {"prax": common.run_json([common.binary(args.bin, "image_bench")] + files, "image_bench")}, files


# ----------------------------------------------------------------------------------------------------------------------
# exr

# The images of OpenEXR's test images that the exr benchmark decodes, written again in scan lines in each compression
# by OpenEXR's encoder, which ./dev.sh compare exr keeps in the stream cache, and the compressions, by the names that
# the harnesses read.
EXR_IMAGES = os.path.join(common.ROOT, "third_party", "openexr-images")
EXR_SOURCES = ("ScanLines/Desk.exr", "ScanLines/StillLife.exr", "ScanLines/Tree.exr", "ScanLines/Cannon.exr")
EXR_COMPRESSIONS = ("none", "rle", "zips", "zip", "piz", "pxr24", "b44", "b44a", "dwaa", "dwab")
EXR_STREAMS = os.path.join(common.ROOT, "perf", "exr-streams")


def exr_files(cases=()):
    """Returns the paths of the benchmark's files, those of `cases` if any are named: each source in each compression,
    in the stream cache, whether it is there or not."""
    paths = []
    for source in EXR_SOURCES:
        stem = os.path.splitext(os.path.basename(source))[0]
        for compression in EXR_COMPRESSIONS:
            path = os.path.join(EXR_STREAMS, "%s.%s.scanlines.exr" % (stem, compression))
            if not cases or any(word in os.path.basename(path) for word in cases):
                paths.append(path)
    return paths


def exr_options(parser):
    parser.add_argument("cases", nargs="*", help="cases by a word of the name, as piz or Desk; every case by default")


def exr(args):
    """Runs exr_check over each image in each compression that the stream cache holds. Each row is lib/exr's cost of
    decoding one file, filed as prax."""
    paths = [path for path in exr_files(args.cases) if os.path.exists(path)]
    missing = len(exr_files(args.cases)) - len(paths)
    if missing:
        print("%d files are not in the stream cache; ./dev.sh compare exr writes them" % missing, file=sys.stderr)
    return by_engine(args, "exr_check", ["--bench"] + paths), paths


# ----------------------------------------------------------------------------------------------------------------------
# av1

# The cases of the av1 benchmark, under third_party: AVIF files of the AVIF specification's test files, from Microsoft
# and Link-U, of each bit depth and subsampling, small and 4K, a grid, and frames with and without CDEF, loop
# restoration and film grain; and the first frame of the 8-bit test vector of film grain.
AV1_CASES = (
    "av1-avif/testFiles/Microsoft/Summer_Nature_4k.avif",
    "av1-avif/testFiles/Microsoft/bbb_4k.avif",
    "av1-avif/testFiles/Microsoft/Mexico.avif",
    "av1-avif/testFiles/Microsoft/Mexico_YUV444.avif",
    "av1-avif/testFiles/Microsoft/Chimera_10bit_cropped_to_1920x1008.avif",
    "av1-avif/testFiles/Microsoft/kids_720p.avif",
    "av1-avif/testFiles/Microsoft/Summer_in_Tomsk_720p_5x4_grid.avif",
    "av1-avif/testFiles/Link-U/hato.profile0.8bpc.yuv420.no-cdef.avif",
    "av1-avif/testFiles/Link-U/hato.profile2.10bpc.yuv422.no-cdef.no-restoration.avif",
    "av1-avif/testFiles/Link-U/hato.profile2.12bpc.yuv422.monochrome.avif",
    "av1-avif/testFiles/Link-U/fox.profile1.10bpc.yuv444.avif",
    "av1-avif/testFiles/Link-U/fox.profile2.12bpc.yuv420.avif",
    "av1-avif/testFiles/Link-U/kimono.avif",
    "aom-test-vectors/av1-1-b8-23-film_grain-50.ivf",
)


def av1_files(cases=()):
    """Returns the paths of the benchmark's files, those of `cases` if any are named, and exits if one is missing."""
    paths = [os.path.join(common.ROOT, "third_party", case) for case in AV1_CASES]
    if not all(os.path.exists(path) for path in paths):
        sys.exit("the av1 benchmark's files are missing; run ./dev.sh fetch av1_avif aom_test_vectors")
    return [path for path in paths if not cases or any(word in os.path.basename(path) for word in cases)]


def av1_options(parser):
    parser.add_argument("cases", nargs="*", help="cases by a word of the file's name, as 4k or fox; every case by "
                        "default")


def av1(args):
    """Runs av1_bench over each case. Each row is lib/av1's cost of decoding a case's frames, or lib/image's of decoding
    an AVIF file whole to RGB, filed as prax."""
    paths = av1_files(args.cases)
    return by_engine(args, "av1_bench", paths), paths


# ----------------------------------------------------------------------------------------------------------------------
# js

# The scripts that js_bench runs in each engine, one case each.
JS_SCRIPTS = os.path.join(common.ROOT, "tools", "bench", "js")


def js_scripts():
    """Returns the paths of the scripts, in the order of their names."""
    return sorted(glob.glob(os.path.join(JS_SCRIPTS, "*.js")))


def js_options(parser):
    parser.add_argument("cases", nargs="*", help="cases by the start of the name, as calls; every case by default")


def js(args):
    """Runs js_bench and groups its rows by engine. Each row is lib/js's cost of one call of a script's run(), filed
    as prax."""
    scripts = [path for path in js_scripts()
               if not args.cases or any(os.path.basename(path).startswith(case) for case in args.cases)]
    return by_engine(args, "js_bench", scripts), scripts


# ----------------------------------------------------------------------------------------------------------------------
# compress

# The inputs that every format compresses: a stylesheet for text, and a font for binary data.
COMPRESS_INPUTS = [BOOTSTRAP, os.path.join(common.ROOT, "third_party", "fonts", "Arimo.ttf")]

# The size of the small input, the start of the first input: under the 4 KB below which Apple's LZFSE encoder writes
# LZVN, and the size of a stream that a font's table or an emoji's image holds.
COMPRESS_SMALL = 2048


def compress_options(parser):
    parser.add_argument("cases", nargs="*", help="cases by the start of the name, as bootstrap.css lzfse; every case by "
                        "default")


# The streams that the reference encoders write of the inputs, which ./dev.sh compare compress keeps for the
# benchmark's decode cases: the format's reference encoders write streams that lib/compress does not, and a stream
# written once decodes the same in every run.
COMPRESS_STREAMS = os.path.join(common.ROOT, "perf", "compress-streams")


def compress(args):
    """Runs compress_bench over the inputs and the reference encoders' streams of them (COMPRESS_STREAMS). Each row is
    lib/compress's cost of decoding one stream, filed as prax."""
    inputs = [arg for path in COMPRESS_INPUTS for arg in ("--input", path)]
    return by_engine(args, "compress_bench", inputs + ["--small", str(COMPRESS_SMALL), "--streams", COMPRESS_STREAMS]
                     + args.cases), []


# The Silesia corpus, which the corpus benchmark encodes and decodes.
SILESIA = os.path.join(common.ROOT, "third_party", "silesia")


def compress_corpus(args):
    """Runs compress_bench over the Silesia corpus, encoding as well as decoding, as compress does. The rows named
    "all <case>" are the totals over the corpus."""
    from tools.fetch import checkouts
    paths = [os.path.join(SILESIA, name) for name in checkouts.SILESIA_FILES]
    inputs = [arg for path in paths for arg in ("--input", path)]
    return by_engine(args, "compress_bench", inputs + ["--encode", "--streams", COMPRESS_STREAMS] + args.cases), paths
