#!/usr/bin/env python3
"""Renders the suites whose references are images, and counts the renders that match them.

A suite here is a corpus of documents, each beside the image that it should render as:

- resvg: the resvg test suite (third_party/resvg/crates/resvg/tests), each test against the PNG beside it. The
  exception is the tests whose title marks undefined behavior, "(UB)", whose PNG says so instead of drawing what the
  test should.
- lottie-web, skottie and rlottie: the animations of a Lottie player's own tests (third_party/lottie), each against the
  player that the corpus was written for: lottie-web's SVG renderer and Skottie, each in a page of tools/suite/lottie in
  the system's browser (lottie_reference), and rlottie, which the lottie comparison runs (./dev.sh compare lottie). Each
  animation is compared at four whole frames, at each quarter of its length. rlottie's corpus leaves out the repros of
  its fuzzing bugs, malformed files that hang or crash it, which draw nothing to compare. The references are captured
  once per player version into third_party/lottie-references/<suite>/<version>. A player that reads no dotLottie archive
  plays the archive's first animation from its files extracted there.
- lottie-ios: lottie-ios's samples, each against the snapshots that lottie-ios's own tests took of its main thread
  engine, at the frames that the snapshots show.
- pdfium: PDFium's pixel tests (third_party/pdfium/testing/resources/pixel), each page of each file against the image
  that PDFium's AGG renderer draws of it. A test written as a template (`.in`) is expanded into a PDF file first, as
  PDFium's fixup_pdf_template.py expands it. A page is rendered at one pixel per point, as pdfium_test renders it.
  PDFium draws a page with transparency over transparent pixels, and others over white, so its images are composited
  over white, which the engine draws every page over. The tests of xfa_specific need an XFA build, which PDFium's own
  runner leaves them out without.
- pdfjs: pdf.js's reftests (third_party/pdf.js/test/test_manifest.json), each page of each entry against the image
  that pdf.js draws of it, at one pixel per point over white. pdf.js commits no images, so the pdfjs comparison draws
  them with pdf.js's library in a browser (./dev.sh compare pdfjs), once for each pdf.js that the checkout pins, into
  third_party/pdfjs-references/<commit>, with the pin of the browser that drew them. The suite runs pdf.js's eq and
  fbf tests, the two kinds whose image is the page as drawn: a text or highlight test draws pdf.js's text layer over
  the page, a load test compares no image, and an extract test draws pages that pdf.js's API copied into a new file.
  It leaves out an entry whose image depends on what lib/pdf is not given, such as form values set through pdf.js's
  API (PDFJS_LEFT_OUT). Where several entries draw the same page of the same file, the first is its case, and an entry
  draws at most its first five pages, which bounds the capture (pdfjs_entries). A print entry's image is drawn for
  print, as lib/pdf draws it for print too, and another's as the page shows.

The reftest harness renders each document with the cpu backend. It compares the render with its reference as ThorVG's
SVG compliance suite does, under that suite's limits for the corpus (tools/harness/compare.h), so the figures mean the
same as ThorVG's. tools/suite/wpt/wpt.py drives the same harness for WPT's reftests, under WPT's rules. The comparison
finds the cases that need a person to look at them, in the viewer. It does not decide them.

Each suite renders as suites/<suite>/render.txt says (tools/suite/suite_render.h): the fonts that the suite's text is
set in, in addition to an SVG document's own fonts, and the background that a Lottie animation is drawn over.

A case's key is its path within its corpus, and for a Lottie animation the index of its frame after a `:`, and for a
PDF file the index of its page. The suite's
data (corpus.Data) records the cases in which the engine differs from the reference by choice, and those that a plain
run leaves out. A key without the part from its `:` onward records every frame of the file. A recorded case counts as
passing, and an entry whose cases all pass anyway is stale. A plain run of the default build writes the suite's
scoreboard, which is committed with the change that alters it.
"""

import concurrent.futures
import json
import os
import re
import subprocess
import sys
import zipfile
from urllib.parse import quote

from tools.fetch import checkouts
from tools.suite import corpus

THIRD_PARTY = os.path.join(corpus.ROOT, "third_party")
HARNESS = corpus.binary("reftest")

# Matches what makes a document more than a still image to render: it runs scripts, animates, handles events or plays
# media, or its reftest waits or prints.
DYNAMIC = re.compile(r"<(?:\w+:)?(script|handler|listener|animate\w*|set|audio|video|animation|"
                     r"discard)\b|reftest-wait|reftest-print", re.I)


# Matches a resvg test whose title marks its behavior as undefined.
UNDEFINED = re.compile(r"<title>[^<]*\(UB\)")


class Case:
    """A document against its reference. `size` is `<width>x<height>`, or `-` for the reference PNG's size. `time` is
    when an animation is rendered: a frame, counted from the in point, for a Lottie animation, or the page of a PDF
    file, which `password` opens if it is not None, and which is drawn for print if `printed`."""

    def __init__(self, key, source, reference, size="-", time=None, password=None, printed=False):
        self.key = key
        self.source = source
        self.reference = reference
        self.size = size
        self.time = time
        self.password = password
        self.printed = printed


def read(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read()


def resvg_cases():
    root = os.path.join(THIRD_PARTY, "resvg", "crates", "resvg", "tests", "tests")
    if not os.path.isdir(root):
        sys.exit("resvg corpus missing; run ./dev.sh fetch resvg_tests")
    cases = []
    for directory, subdirectories, files in os.walk(root):
        subdirectories.sort()
        for name in sorted(files):
            if not name.endswith(".svg"):
                continue
            source = os.path.join(directory, name)
            reference = source[:-4] + ".png"
            if os.path.exists(reference) and not UNDEFINED.search(read(source)):
                cases.append(Case(os.path.relpath(source, root), source, reference))
    return cases


# ----------------------------------------------------------------------------------------------------------------------
# Lottie

LOTTIE = os.path.join(THIRD_PARTY, "lottie")
LOTTIE_REFERENCES = os.path.join(THIRD_PARTY, "lottie-references")

# Where in an animation the frames that a player's suite compares lie, as fractions of its length.
LOTTIE_FRACTIONS = (0, 0.25, 0.5, 0.75)

# The largest side that a player's suite renders an animation at, which both the engine and the player fit it into.
LOTTIE_LARGEST = 512


class Animation:
    """A Lottie animation of a corpus: its file, its path within the corpus, and what the suites read of it."""

    def __init__(self, source, relative, data):
        self.source = source
        self.relative = relative
        self.width = float(data["w"])
        self.height = float(data["h"])
        self.in_point = float(data.get("ip", 0))
        self.length = float(data["op"]) - self.in_point


def lottie_data(source):
    """Returns the animation that a Lottie file plays, as JSON: the file itself, or a dotLottie archive's first
    animation."""
    if not source.endswith(".lottie"):
        with open(source, encoding="utf-8") as f:
            return json.load(f)
    with zipfile.ZipFile(source) as archive:
        return json.loads(archive.read(lottie_entry(archive)))


def lottie_entry(archive):
    """Returns a dotLottie archive's first animation, as its manifest lists the animations, or else as its folders hold
    them."""
    names = archive.namelist()
    ids = []
    if "manifest.json" in names:
        ids = [a.get("id") for a in json.loads(archive.read("manifest.json")).get("animations", [])]
    for id in ids:
        for folder in ("animations/", "a/"):
            if "%s%s.json" % (folder, id) in names:
                return "%s%s.json" % (folder, id)
    for name in names:
        for folder in ("animations/", "a/"):
            if name.startswith(folder) and name.endswith(".json") and "/" not in name[len(folder):]:
                return name
    raise KeyError("no animation")


def lottie_extract(source, directory):
    """Extracts a dotLottie archive's first animation and its files to where a player reads them: the animation at the
    root, and its asset folders from the archive's root."""
    with zipfile.ZipFile(source) as archive:
        data = json.loads(archive.read(lottie_entry(archive)))
        for asset in data.get("assets", []):
            if "u" in asset:
                asset["u"] = asset["u"].lstrip("/")
        for name in archive.namelist():
            if not name.endswith("/") and not name.startswith("__MACOSX") and "/" in name:
                target = os.path.join(directory, name)
                os.makedirs(os.path.dirname(target), exist_ok=True)
                with open(target, "wb") as f:
                    f.write(archive.read(name))
    path = os.path.join(directory, "animation.json")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(data, f)
    return path


def lottie_animations(corpus_directory):
    """Returns the animations of a corpus, a directory of third_party/lottie, in path order. A file that is not an
    animation the engine could size is left out."""
    root = os.path.join(LOTTIE, corpus_directory)
    if not os.path.isdir(root):
        sys.exit("Lottie corpus missing; run ./dev.sh fetch lottie_corpora")
    animations = []
    for folder, subdirectories, files in os.walk(root):
        subdirectories.sort()
        for file in sorted(files):
            if not file.endswith((".json", ".lottie")):
                continue
            source = os.path.join(folder, file)
            try:
                data = lottie_data(source)
                animation = Animation(source, os.path.relpath(source, root), data)
                float(data.get("fr", 30))
            except (ValueError, KeyError, TypeError, AttributeError, UnicodeDecodeError, zipfile.BadZipFile):
                continue
            if animation.width <= 0 or animation.height <= 0 or "layers" not in data:
                continue
            animations.append(animation)
    return animations


def fitted_size(animation):
    """Returns the size that a player's suite renders the animation at: its own, fitted into the largest size."""
    scale = min(1.0, LOTTIE_LARGEST / max(animation.width, animation.height))
    return "%dx%d" % (max(1, round(animation.width * scale)), max(1, round(animation.height * scale)))


class Player:
    """A Lottie player that draws a suite's references: its corpus, a directory of third_party/lottie, and its version,
    which keys the references captured from it. `capture(cases, jobs)` captures the reference of each case. A player
    that reads only JSON plays a dotLottie archive's first animation from its files extracted beside the references."""

    def __init__(self, corpus_directory, version, capture, reads_archives=False, excluded=()):
        self.corpus = corpus_directory
        self.version = version
        self.capture = capture
        self.reads_archives = reads_archives
        self.excluded = excluded        # the corpus's directories that hold no animation to compare


def player_cases(suite, player):
    """Returns the cases of a player's suite: each animation at the whole frame at each quarter of its length, fitted
    into the largest size, against the player's render of that frame."""
    version = player.version()
    references = os.path.join(LOTTIE_REFERENCES, suite, version)
    cases = []
    for animation in lottie_animations(player.corpus):
        if animation.relative.split(os.sep)[0] in player.excluded:
            continue
        played = animation.source
        if animation.source.endswith(".lottie") and not player.reads_archives:
            played = os.path.join(references, "extracted", animation.relative, "animation.json")
        for index, fraction in enumerate(LOTTIE_FRACTIONS):
            frame = round(fraction * max(animation.length, 0))
            case = Case("%s:%d" % (animation.relative, index), animation.source,
                        os.path.join(references, "%s@%d.png" % (animation.relative, index)), fitted_size(animation),
                        "%d" % frame)
            case.played = played
            case.animation = animation
            cases.append(case)
    return cases


def capture_missing(suite, cases, jobs, binary, frame_of):
    """Captures the reference of each case that has none yet with the harness `binary`, whose case is the lines that
    `frame_of(case)` returns. The frames of one animation go to one harness."""
    missing = [c for c in cases if not os.path.exists(c.reference)]
    if not missing:
        return
    corpus.require(binary, suite)
    print("capturing %d references with %s" % (len(missing), os.path.basename(binary)), file=sys.stderr)
    for case in missing:
        os.makedirs(os.path.dirname(case.reference), exist_ok=True)
        if case.played != case.source and not os.path.exists(case.played):
            lottie_extract(case.source, os.path.dirname(case.played))

    def capture(batch):
        framed = b"".join(corpus.frame("\n".join(frame_of(c)).encode()) for c in batch)
        return corpus.answers([binary], framed, len(batch))

    size = max(1, (len(missing) + jobs - 1) // jobs)
    size += -size % len(LOTTIE_FRACTIONS)
    batches = [missing[i:i + size] for i in range(0, len(missing), size)]
    with concurrent.futures.ThreadPoolExecutor(len(batches)) as pool:
        for batch, answers in zip(batches, pool.map(capture, batches)):
            for case, answer in zip(batch, answers):
                if answer["status"]:
                    print("no reference for %s: %s" % (case.key, answer["status"]), file=sys.stderr)


def page_url(page, played):
    """Returns the URL of a player page of tools/suite/lottie that plays the animation at `played`."""
    path = os.path.join(corpus.ROOT, "tools", "suite", "lottie", page)
    return "file://" + quote(path) + "?src=" + quote("file://" + quote(played), safe="")


def browser_capture(suite, page):
    """Returns the capture of a player that a page of tools/suite/lottie plays in the system's browser. At most four
    browsers run at once."""
    def capture(cases, jobs):
        capture_missing(suite, cases, max(1, min(jobs, 4)), corpus.binary("lottie_reference"),
                        lambda c: (page_url(page, c.played), c.size, c.time, c.reference))
    return capture


def rlottie_frame(case):
    """The lines of rlottie's harness that capture the reference of `case` (compare/lottie)."""
    return (case.played, case.size, case.time, case.reference)


def rlottie_capture(cases, jobs):
    """rlottie's references are captured by the lottie comparison, which builds rlottie (./dev.sh compare lottie)."""
    missing = [c for c in cases if not os.path.exists(c.reference)]
    if missing:
        sys.exit("%d of rlottie's references are missing; ./dev.sh compare lottie captures them" % len(missing))


def version_file(path):
    """Returns the version that a fetched player records in third_party/<path>."""
    def version():
        file = os.path.join(THIRD_PARTY, path)
        if not os.path.exists(file):
            sys.exit("%s missing; run ./dev.sh fetch" % os.path.relpath(file, corpus.ROOT))
        return read(file).strip()
    return version


def checkout_commit(path):
    """Returns the commit of the checkout third_party/<path>."""
    def version():
        return subprocess.run(["git", "-C", os.path.join(THIRD_PARTY, path), "rev-parse", "HEAD"], check=True,
                              stdout=subprocess.PIPE, text=True).stdout.strip()
    return version


# The players of the suites that capture their references: each corpus and the player that it was written for.
PLAYERS = {
    "lottie-web": Player("lottie-web", version_file("lottie-web/version"), browser_capture("lottie-web", "player.html")),
    "skottie": Player("skia/resources/skottie", version_file("canvaskit/version"),
                      browser_capture("skottie", "skottie.html")),
    "rlottie": Player("rlottie/example/resource", checkout_commit("lottie/rlottie"), rlottie_capture,
                      excluded=("test",)),
}

# lottie-ios's samples, and the snapshots of them that its tests took with the engine whose snapshots it compares.
LOTTIE_IOS_SAMPLES = "lottie-ios/Tests/Samples"
LOTTIE_IOS_SNAPSHOTS = os.path.join(LOTTIE, "lottie-ios", "Tests", "__Snapshots__", "SnapshotTests")
LOTTIE_IOS_ENGINE = "testMainThreadRenderingEngine"


def lottie_ios_snapshots(engine):
    """Returns the snapshots that lottie-ios's tests took with `engine`, by the sample they show, as the name the tests
    give it (its path within the samples, without its extension and with dashes for slashes), each as a list of
    (frame, kind, file), where kind is "progress" for a frame given as a share of the length, in percent, or "frame"."""
    if not os.path.isdir(LOTTIE_IOS_SNAPSHOTS):
        sys.exit("lottie-ios's snapshots missing; run ./dev.sh fetch lottie_corpora")
    snapshots = {}
    for file in sorted(os.listdir(LOTTIE_IOS_SNAPSHOTS)):
        if not file.startswith(engine + ".") or not file.endswith(".png"):
            continue
        name, _, at = file[len(engine) + 1:-4].rpartition("-")
        kind = "progress"
        if name.endswith("-Frame"):
            name, kind = name[:-len("-Frame")], "frame"
        try:
            snapshots.setdefault(name, []).append((int(at), kind, os.path.join(LOTTIE_IOS_SNAPSHOTS, file)))
        except ValueError:
            continue
    return snapshots


# How far before the out point the engine draws a snapshot at a progress of 100%, in frames.
LOTTIE_IOS_END = 1e-3


def lottie_ios_cases():
    """Returns the cases of the lottie-ios suite: each sample at each frame that a snapshot shows, at the snapshot's
    size. A progress is a frame along the animation's length, which lottie-ios draws between whole frames. A progress
    of 100% is the out point, where lottie-ios still draws the layers that end there, as the end of the animation. A
    layer is drawn before its out point, so the engine draws the instant before it, as Skottie clamps a frame there."""
    snapshots = lottie_ios_snapshots(LOTTIE_IOS_ENGINE)
    cases = []
    for animation in lottie_animations(LOTTIE_IOS_SAMPLES):
        name = os.path.splitext(animation.relative)[0].replace(os.sep, "-")
        frames = []
        for at, kind, file in snapshots.get(name, []):
            frame = at - animation.in_point if kind == "frame" else at / 100 * animation.length
            if kind == "progress" and at == 100:
                frame = max(animation.length - LOTTIE_IOS_END, 0)
            frames.append((frame, file))
        for index, (frame, file) in enumerate(sorted(frames)):
            case = Case("%s:%d" % (animation.relative, index), animation.source, file, "-", "%.6f" % frame)
            case.animation = animation
            cases.append(case)
    return cases


# ----------------------------------------------------------------------------------------------------------------------
# PDFium

PDFIUM_PIXEL = os.path.join(THIRD_PARTY, "pdfium", "testing", "resources", "pixel")


def pdfium_expanded(build):
    """Returns where the templates of the pixel tests are expanded into PDF files for `build`, the directory of a build,
    which the viewer of that build reads them from (tools/viewer/suite_pdfium.cpp)."""
    return os.path.join(build, "suites", "pdfium")


# The directories of the pixel tests that need an XFA build.
PDFIUM_XFA = "xfa_specific"

# The extensions of the files whose line endings an include makes LF.
PDFIUM_LF = (".in", ".fragment", ".js", ".xml")

PDFIUM_HEADER = re.compile(rb"\{\{header (\d+\.\d+)\}\}")
PDFIUM_OBJECT = re.compile(rb"\{\{object\s+(\d+)\s+(\d+)\}\}")
PDFIUM_STARTXREFOBJ = re.compile(rb"\{\{startxrefobj\s+(\d+)\s+(\d+)\}\}")
PDFIUM_INCLUDE = re.compile(rb"\s*\{\{include\s+(.+)\}\}")


def pdfium_lines(data):
    """Splits bytes into lines that keep their LF, as iterating over a binary file does."""
    lines = data.split(b"\n")
    last = lines.pop()
    return [line + b"\n" for line in lines] + ([last] if last else [])


def pdfium_include(path, visiting, out):
    """Appends the lines of the template at `path` to `out`, with each of its includes, relative to it, in its place.
    An include of a file that is being included is left out. The lines of a template and the other text files that
    PDFium writes with LF end with LF, and each file ends on a line of its own."""
    path = os.path.normpath(path)
    if path in visiting:
        return
    visiting.add(path)
    lf = os.path.splitext(path)[1] in PDFIUM_LF
    ended = False
    with open(path, "rb") as f:
        lines = pdfium_lines(f.read())
    for line in lines:
        match = PDFIUM_INCLUDE.match(line)
        if match:
            pdfium_include(os.path.join(os.path.dirname(path), match.group(1).decode("utf-8")), visiting, out)
            continue
        if lf:
            if line.endswith(b"\r\n"):
                line = line[:-2] + b"\n"
                ended = True
            else:
                ended = line.endswith(b"\n")
        out.append(line)
    if not ended:
        out.append(b"\n")
    visiting.discard(path)


def pdfium_expand(template):
    """Returns the PDF file that a template expands to (PDFium's testing/tools/fixup_pdf_template.py): its header, the
    length of each stream that `{{streamlen}}` names, its objects' offsets in a cross-reference table, its trailer and
    where the table starts."""
    lines = []
    pdfium_include(template, set(), lines)
    # The length of a stream is the bytes of its lines from the line after `stream` to the line before `endstream`,
    # without the last line's LF.
    lengths = []
    state = "start"
    for line in lines:
        if b"{{streamlen}}" in line:
            state = "stream"
            lengths.append(0)
        elif state == "stream" and line.rstrip() == b"stream":
            state = "data"
        elif state == "data":
            if line.rstrip() == b"endstream":
                state = "start"
                lengths[-1] -= 1
            else:
                lengths[-1] += len(line)
    objects = {}
    offset = 0
    xref = 0
    out = []
    for line in lines:
        line = PDFIUM_HEADER.sub(lambda m: b"%PDF-" + m.group(1) + b"\n%\xa0\xf2\xa4\xf4", line)
        line = line.replace(b"{{header}}", b"%PDF-1.7\n%\xa0\xf2\xa4\xf4")
        if b"{{streamlen}}" in line:
            line = line.replace(b"{{streamlen}}", b"/Length %d" % lengths.pop(0))
        size = max(objects, default=0) + 1
        if b"{{xref}}" in line:
            xref = offset
            line = b"xref\n0 %d\n" % size + b"".join(
                b"%010d %05d n \n" % objects[i] if i in objects else b"0000000000 65535 f \n" for i in range(size))
        line = line.replace(b"{{trailer}}", b"trailer <<\n  /Root 1 0 R\n  /Size %d\n>>" % size)
        line = line.replace(b"{{trailersize}}", b"/Size %d" % size)
        line = line.replace(b"{{startxref}}", b"startxref\n%d" % xref)
        match = PDFIUM_OBJECT.match(line)
        if match:
            objects[int(match.group(1))] = (offset, int(match.group(2)))
            line = PDFIUM_OBJECT.sub(rb"\g<1> \g<2> obj", line)
        match = PDFIUM_STARTXREFOBJ.match(line)
        if match:
            line = PDFIUM_STARTXREFOBJ.sub(b"startxref\n%d" % objects[int(match.group(1))][0], line)
        offset += len(line)
        out.append(line)
    return b"".join(out)


def pdfium_reference(stem, page):
    """Returns the image of a page that PDFium's AGG renderer draws, on no platform in particular, or None."""
    for suffix in ("_expected_agg", "_expected"):
        path = "%s%s.pdf.%d.png" % (stem, suffix, page)
        if os.path.exists(path):
            return path
    return None


def pdfium_tests(build):
    """Returns the pixel tests that PDFium rendered a page of, outside the tests of XFA forms, each as its path within
    the tests, its PDF file and the path of the test without its extension, which its renders are named from. A test
    written as a template is the PDF file that it expands into for `build` (pdfium_expanded), which is written unless it
    holds what the template expands to."""
    tests = []
    for directory, subdirectories, files in os.walk(PDFIUM_PIXEL):
        subdirectories[:] = sorted(d for d in subdirectories if d != PDFIUM_XFA)
        for name in sorted(files):
            if not name.endswith((".in", ".pdf")):
                continue
            source = os.path.join(directory, name)
            relative = os.path.relpath(source, PDFIUM_PIXEL)
            stem = os.path.splitext(source)[0]
            if pdfium_reference(stem, 0) is None:
                continue
            if name.endswith(".in"):
                expanded = os.path.join(pdfium_expanded(build), os.path.splitext(relative)[0] + ".pdf")
                os.makedirs(os.path.dirname(expanded), exist_ok=True)
                data = pdfium_expand(source)
                if not os.path.exists(expanded) or open(expanded, "rb").read() != data:
                    with open(expanded, "wb") as f:
                        f.write(data)
                source = expanded
            tests.append((relative, source, stem))
    return tests


def pdfium_cases():
    """Returns the cases of the pdfium suite: each page of each test that has an image of it."""
    if not os.path.isdir(PDFIUM_PIXEL):
        sys.exit("PDFium's pixel tests missing; run ./dev.sh fetch pdfium")
    cases = []
    for relative, source, stem in pdfium_tests(corpus.BUILD):
        page = 0
        while True:
            reference = pdfium_reference(stem, page)
            if reference is None:
                break
            cases.append(Case("%s:%d" % (relative, page), source, reference, "-", "%d" % page))
            page += 1
    return cases


# ----------------------------------------------------------------------------------------------------------------------
# pdf.js

PDFJS = os.path.join(THIRD_PARTY, "pdf.js")
PDFJS_LINKS = os.path.join(THIRD_PARTY, "pdf.js-links")
PDFJS_MANIFEST = os.path.join(PDFJS, "test", "test_manifest.json")

# The references, which the pdfjs comparison captures once for each commit of pdf.js that the checkout pins
# (compare/pdfjs.py): an image of each page, `<id>.<page>.webp` with the page counted from 0, in lossless WebP, and the
# capture's pin, which records the browser that drew them and the entries that it drew.
PDFJS_REFERENCES = os.path.join(THIRD_PARTY, "pdfjs-references", checkouts.PDFJS_COMMIT)
PDFJS_EXTENSION = ".webp"
PDFJS_PIN = os.path.join(PDFJS_REFERENCES, "pin.json")

# The most pages of an entry that the suite draws, its first, which bounds the capture: pdf.js's entries that name
# their pages name at most five, but for a few, while an entry of a whole file may run to hundreds.
PDFJS_PAGES = 5

# The kinds of reftest whose image is the page as drawn: an eq test, and an fbf test, which draws each page forward,
# back and forward again and compares each drawing with the same image.
PDFJS_DRAWN = ("eq", "fbf")

# The options of an entry whose image depends on more than the file, which the harness cannot give lib/pdf: XFA forms,
# which pdf.js draws as HTML and PDF 2.0 deprecates (ISO 32000-2, 12.7.9); the values of form fields and the editor's
# annotations that the manifest sets through pdf.js's API (annotationStorage), and a file that pdf.js saves with them
# and draws again (save); layers shown or hidden through its API (optionalContent); the viewer's high-contrast colors
# (pageColors); and the viewer's rotation of the page (rotation).
PDFJS_LEFT_OUT = ("enableXfa", "annotationStorage", "save", "optionalContent", "pageColors", "rotation")


class PdfjsEntry:
    """An entry of pdf.js's manifest that the suite draws: its id, its file, its password, whether it draws as printed,
    and its pages, counted from 0: from `first` to `last`, as far as the file goes, without those of `skip`, ranges of
    the same form that an earlier entry draws the same."""

    def __init__(self, id, path, password, printed, first, last, skip):
        self.id = id
        self.path = path
        self.password = password
        self.printed = printed
        self.first = first
        self.last = last
        self.skip = skip


def pdfjs_file(entry):
    """Returns the PDF file of a manifest entry: in pdf.js's tests, or for a file that they name by URL, where the
    checkout fetches it (tools/fetch/checkouts.py), if it is pinned."""
    if entry.get("link"):
        return os.path.join(PDFJS_LINKS, os.path.basename(entry["file"]))
    return os.path.join(PDFJS, "test", entry["file"])


def pdfjs_covered(first, last, ranges):
    """Returns true if `ranges`, each (first, last), hold every page from `first` to `last`."""
    return all(any(f <= page <= l for f, l in ranges) for page in range(first, last + 1))


def pdfjs_entries():
    """Returns the entries of pdf.js's manifest that the suite draws, in the manifest's order: its reftests that draw
    pages (PDFJS_DRAWN) of a file that is here, whose image depends on nothing but the file and the intent
    (PDFJS_LEFT_OUT). An entry's other options change how pdf.js gets to the image and not the image, so two entries of
    the same bytes, as their MD5 says, and intent draw each page the same, and a page is drawn by the first entry that
    draws it. An entry draws at most its first PDFJS_PAGES pages, and an entry whose pages earlier entries draw is left
    out."""
    if not os.path.exists(PDFJS_MANIFEST):
        sys.exit("pdf.js's tests missing; run ./dev.sh fetch pdf_corpora")
    with open(PDFJS_MANIFEST, encoding="utf-8") as f:
        manifest = json.load(f)
    drawn = {}
    entries = []
    for entry in manifest:
        if entry["type"] not in PDFJS_DRAWN or any(option in entry for option in PDFJS_LEFT_OUT):
            continue
        path = pdfjs_file(entry)
        if not os.path.exists(path):
            continue
        printed = bool(entry.get("print"))
        first = entry.get("firstPage", 1) - 1
        last = min(entry.get("lastPage", first + PDFJS_PAGES), first + PDFJS_PAGES) - 1
        earlier = drawn.setdefault((entry["md5"], printed), [])
        if pdfjs_covered(first, last, earlier):
            continue
        entries.append(PdfjsEntry(entry["id"], path, entry.get("password"), printed, first, last, list(earlier)))
        earlier.append((first, last))
    return entries


def pdfjs_pin():
    """Returns the pin of the references of the pinned pdf.js (compare/pdfjs.py), or exits if they are not captured."""
    if not os.path.exists(PDFJS_PIN):
        sys.exit("pdf.js %s's references missing; ./dev.sh compare pdfjs captures them" % checkouts.PDFJS_COMMIT)
    with open(PDFJS_PIN, encoding="utf-8") as f:
        return json.load(f)


def pdfjs_reference(id, page):
    """Returns the reference of a page of an entry, counted from 0."""
    return os.path.join(PDFJS_REFERENCES, "%s.%d%s" % (id, page, PDFJS_EXTENSION))


def pdfjs_cases():
    """Returns the cases of the pdfjs suite: each page of each entry that pdf.js drew."""
    pin = pdfjs_pin()
    pages = {}
    for name in os.listdir(PDFJS_REFERENCES):
        if name.endswith(PDFJS_EXTENSION):
            id, page, _ = name.rsplit(".", 2)
            pages.setdefault(id, []).append(int(page))
    entries = pdfjs_entries()
    uncaptured = [entry.id for entry in entries if entry.id not in pin["entries"]]
    if uncaptured:
        print("%d of pdf.js's entries have no references; ./dev.sh compare pdfjs captures them" % len(uncaptured),
              file=sys.stderr)
    return [Case("%s:%d" % (entry.id, page), entry.path, pdfjs_reference(entry.id, page), "-", "%d" % page,
                 entry.password, entry.printed)
            for entry in entries for page in sorted(pages.get(entry.id, ()))]


def top_module(suite):
    """Returns the part of a Lottie suite that a key reports under: the corpus's directory that holds the animation,
    or the suite's name for an animation at the corpus's root."""
    return lambda key: key.split("/")[0] if "/" in key else suite


class Suite:
    """A suite: its cases, the part of the suite that a case reports under, ThorVG's limits for the corpus, and the
    capture of any references that the run must make first."""

    def __init__(self, cases, module_of, limits, capture=None):
        self.cases = cases
        self.module_of = module_of
        self.limits = limits
        self.capture = capture


# Each suite. The limits are ThorVG's (thorvg.svg-compliance config/suites.json): the mean absolute error of the
# blurred images, the share of pixels that differ, and the share of pixels that either image draws on.
LIMITS = (5.0, 0.02, 0.15)
SUITES = {
    "resvg": Suite(resvg_cases, lambda key: "/".join(key.split("/")[:2]), LIMITS),
    "lottie-ios": Suite(lottie_ios_cases, top_module("lottie-ios"), LIMITS),
    "pdfium": Suite(pdfium_cases, top_module("pixel"), LIMITS),
    "pdfjs": Suite(pdfjs_cases, lambda key: "pdf.js", LIMITS),
}
for name, player in PLAYERS.items():
    SUITES[name] = Suite(lambda name=name, player=player: player_cases(name, player), top_module(name), LIMITS,
                         player.capture)


def write_stem(directory, key):
    """Returns where the renders of the case `key` are written under `directory`: the path of its file without the
    extension, and the index of a case of a file after an `@`. A render adds `.png`, its reference `-ref.png` and their
    difference `-diff.png`."""
    name, _, index = key.partition(":")
    return os.path.join(directory, os.path.splitext(name)[0] + ("@" + index if index else ""))


def run(binary, cases, write, jobs, settings=None, text=()):
    """Returns the harness's answer to each case. The cases are split among `jobs` harnesses that render as the
    suite's `settings` say, with the text backends that the options `text` name (corpus.text_backends), or the
    harness's defaults. A case that a harness crashes on fails as a crash, and the cases after it run on. If `write`
    names a directory, each render, reference render and difference is written there."""
    command = [binary] + (["--render", settings] if settings else []) + list(text)
    def frame(case):
        render = reference = diff = "-"
        if write:
            stem = write_stem(write, case.key)
            os.makedirs(os.path.dirname(stem), exist_ok=True)
            render, reference, diff = stem + ".png", stem + "-ref.png", stem + "-diff.png"
        lines = (case.source, case.reference, case.size, render, reference, diff)
        if case.time is not None or case.password is not None or case.printed:
            lines += (case.time or "0",)
        if case.password is not None or case.printed:
            lines += (case.password or "",)
        if case.printed:
            lines += ("print",)
        return corpus.frame("\n".join(lines).encode())

    def answer(batch):
        return corpus.answers_past_crashes(command, [frame(c) for c in batch])

    if not cases:
        return []
    size = max(1, (len(cases) + jobs - 1) // jobs)
    batches = [cases[i:i + size] for i in range(0, len(cases), size)]
    with concurrent.futures.ThreadPoolExecutor(len(batches)) as pool:
        return [a for answers in pool.map(answer, batches) for a in answers]


def within(answer, limits):
    """Returns true if a render is within the limits of its reference."""
    mae, changed, content = limits
    return (answer["status"] == "" and "mae" in answer and answer["mae"] <= mae
            and answer["changed"] <= changed and answer["content"] <= content)


def main():
    ap = corpus.arguments(HARNESS, None)
    ap.add_argument("suite", choices=list(SUITES), help="which suite to run")
    ap.add_argument("--write", metavar="DIR", help="write each render, its reference and their difference here")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4,
                    help="how many harnesses run at once")
    args = ap.parse_args()
    suite = SUITES[args.suite]
    data = corpus.Data(args.suite)
    every = suite.cases()
    cases = [c for c in every if data.runs(c.key, args.match)]
    if not cases:
        sys.exit("no cases matched %s" % corpus.described(args.match))
    left = sum(1 for c in every if corpus.selected(c.key, args.match)) - len(cases)
    if args.list:
        print("%d cases" % len(cases))
        return 0
    corpus.require(args.binary, args.suite)
    if suite.capture is not None:
        suite.capture(cases, args.jobs)

    # The suite's failures are counted, as a scoreboard counts them, and its errata record where the reference is wrong.
    # An entry names a case or a file, and is stale once every case that it covers passes.
    results = corpus.Results(args, data, keys={c.key for c in every}, requires_errata=False)
    results.left = left
    entries = {}
    for case, answer in zip(cases, run(args.binary, cases, args.write, max(1, args.jobs),
                                   data.optional("render.txt"), corpus.text_backends(args))):
        ok = within(answer, suite.limits)
        # A fuzzy override judges the case by its ranges in place of the suite's limits, as WPT's metas judge a reftest.
        override = data.fuzzy.get(case.key, data.fuzzy.get(corpus.file_of(case.key)))
        if override is not None:
            if ok:
                results.look("%s passes within the suite's limits; drop its fuzzy override" % case.key)
            # A shift judges by the measure that lets the drawing move by a pixel (countShiftedDifferences).
            shifted = corpus.fuzzy_shift(override[0]) != 0
            largest = "shiftedMaxDifference" if shifted else "maxDifference"
            pixels = "shiftedDifferingPixels" if shifted else "differingPixels"
            ok = (answer["status"] == "" and largest in answer and corpus.within_fuzzy(
                corpus.fuzzy_content_ranges(override[0]), answer[largest], answer[pixels]))
        entry = case.key if case.key in data.errata else corpus.file_of(case.key)
        recorded = entry in data.errata
        if recorded:
            entries[entry] = entries.get(entry, False) or not ok
        detail = ("changed %.4f, content %.4f, mae %.3f, maxDifference %d, differingPixels %d, shifted %d/%d" % (
            answer.get("changed", 1), answer.get("content", 1), answer.get("mae", 255),
            answer.get("maxDifference", 255), answer.get("differingPixels", -1),
            answer.get("shiftedMaxDifference", 255), answer.get("shiftedDifferingPixels", -1)))
        results.case(case.key, int(ok), status=answer["status"].upper() if answer["status"] else corpus.OK,
                     detail=detail, part=suite.module_of(case.key), excused=int(recorded and not ok))
    for entry, fails in sorted(entries.items()):
        if not fails:
            results.look("%s passes; drop its entry" % entry)
    rows = [(name, counted, count) for name, (counted, count, _) in sorted(results.parts.items())]
    return results.finish(rows=rows)

if __name__ == "__main__":
    sys.exit(main())
