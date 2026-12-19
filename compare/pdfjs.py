"""The pdfjs domain: pdf.js's images of the pages of its own reftests, captured as the references of Prax's pdfjs suite
(tools/suite/reftest.py), which compares lib/pdf with them.

pdf.js commits no images of its reftests: its runner draws them in a browser on each machine and compares them there.
This draws them as that runner does, once for each commit of pdf.js that the suite's corpus pins, with pdf.js's library
built from the checkout, in a browser with a fresh profile (tools/browsers/browsers.py), into
third_party/pdfjs-references/<commit> (reftest.PDFJS_REFERENCES), so that the suite runs without pdf.js's build,
Node.js or the browser.

The library is pdf.js's generic build, which its reftests load: `gulp generic` in third_party/pdf.js, after `npm ci`
installs the dependencies that its lock file pins, without their install scripts, which fetch the browsers of pdf.js's
own tests. The build is stamped with its commit, and built again when the pin moves.

compare/pdfjs/capture.html draws each page as pdf.js's reftest driver draws an eq test (test/driver.js), on an opaque
canvas, at the driver's viewport of PixelsPerInch.PDF_TO_CSS_UNITS, 96/72 CSS px to the point, and an output scale of
3/4 pixels to the CSS px: one pixel to the point, as the pdfium suite draws (SCALE), within the driver's largest canvas.
Annotations draw from their appearances on the canvas (AnnotationMode.ENABLE), for display, or for print where the
entry prints. The HTML layers that `annotations` and `forms` add over the canvas are pdf.js's viewer, not the page, and
are not drawn. So that a reference does not depend on the machine, a font that a file does not embed is drawn from
pdf.js's own standard font data, never the system's, and the canvas is drawn without the GPU, on the main thread.

The set's pin, pin.json beside the images, records pdf.js's commit, the browser and its version, and the entries
captured. A set comes from one browser version: with another, the capture starts the set again (--all). A page that
pdf.js cannot draw, or that takes longer than TIMEOUT, has no reference, and is reported and recorded in the pin.
"""

import argparse
import concurrent.futures
import fnmatch
import hashlib
import http.server
import io
import json
import os
import shutil
import sys
import tempfile
import threading
import time
import urllib.parse

from tools import dev
from tools.browsers import browsers
from tools.fetch import checkouts
from tools.suite import reftest

PAGE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "pdfjs", "capture.html")
GENERIC = os.path.join(reftest.PDFJS, "build", "generic")

# Pixels per point: the driver's viewport of PixelsPerInch.PDF_TO_CSS_UNITS, 96/72 CSS px to the point, at an output
# scale of 3/4 pixels to the CSS px, which is one pixel to the point, as the pdfium suite draws. The capture draws at
# the product, so that a page of whole points is a canvas of as many pixels.
SCALE = 1

# The driver's largest side of a canvas, in pixels (MAX_CANVAS_PIXEL_DIMENSION).
LARGEST = 4096

# How long, in seconds, a browser may go without drawing a page before it is stopped, and the page it was on is
# recorded as not drawn.
TIMEOUT = 120

# The browser that draws the references, and the arguments that run it without a window.
BROWSER = "chrome"
HEADLESS = ["--headless"]


def read(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read().strip()
    except FileNotFoundError:
        return None


def build():
    """Builds pdf.js's generic build from the checkout, unless it holds the build of the pinned commit. The
    dependencies are installed again when the lock file changes."""
    stamp = os.path.join(GENERIC, "commit")
    if read(stamp) == checkouts.PDFJS_COMMIT:
        return
    with checkouts.locked("pdf_corpora"):
        npm, npx = ("npm.cmd", "npx.cmd") if dev.WINDOWS else ("npm", "npx")
        if shutil.which(npm) is None:
            dev.fail("building pdf.js needs Node.js and npm on the path")
        with open(os.path.join(reftest.PDFJS, "package-lock.json"), "rb") as f:
            lock = hashlib.sha256(f.read()).hexdigest()
        installed = os.path.join(reftest.PDFJS, "node_modules", ".prax-lock")
        if read(installed) != lock:
            print("installing pdf.js's dependencies", flush=True)
            dev.run([npm, "ci", "--ignore-scripts", "--no-audit", "--no-fund"], cwd=reftest.PDFJS)
            with open(installed, "w") as f:
                f.write(lock + "\n")
        print("building pdf.js at %s" % checkouts.PDFJS_COMMIT, flush=True)
        dev.run([npx, "--no", "gulp", "generic"], cwd=reftest.PDFJS)
        with open(stamp, "w") as f:
            f.write(checkouts.PDFJS_COMMIT + "\n")


def url_of(path):
    """Returns the URL of `path` on the server, which serves the checkout."""
    return browsers.url_of(path, dev.ROOT)


# ----------------------------------------------------------------------------------------------------------------------
# The capture


def keep(data, path):
    """Writes the PNG that pdf.js drew, `data`, as the reference at `path`: as lossless WebP, which holds the same
    pixels in about half the bytes of PNG, compressed with its greatest effort."""
    from PIL import Image

    image = Image.open(io.BytesIO(data)).convert("RGB")
    temporary = path + ".partial"
    image.save(temporary, "WEBP", lossless=True, quality=100, method=6)
    os.replace(temporary, path)


class Shard:
    """The entries that one browser draws, in order, and where it is among them. `entries` are those that it has yet
    to finish, and its page posts what it draws."""

    def __init__(self, index, entries, record):
        self.index = index
        self.entries = list(entries)
        self.record = record
        self.at = None              # the entry and page that the browser is on, -1 while it opens the file
        self.active = time.monotonic()
        self.done = threading.Event()

    def config(self):
        def entry(e):
            return {"id": e.id, "url": url_of(e.path), "password": e.password, "print": e.printed, "first": e.first,
                    "last": e.last, "skip": [list(s) for s in e.skip]}
        generic = url_of(GENERIC)
        return {"library": generic + "/build/pdf.mjs", "worker": generic + "/build/pdf.worker.mjs",
                "cmaps": generic + "/web/cmaps/", "iccs": generic + "/web/iccs/",
                "standardFonts": generic + "/web/standard_fonts/", "wasm": generic + "/web/wasm/",
                "scale": SCALE, "largest": LARGEST, "entries": [entry(e) for e in self.entries]}

    def start(self, id, page):
        self.at = (id, page)
        self.active = time.monotonic()

    def finished(self, id):
        while self.entries and self.entries[0].id != id:
            self.entries.pop(0)
        if self.entries:
            self.record.finished(self.entries.pop(0).id)
        self.at = None
        self.active = time.monotonic()

    def stalled(self):
        """Records the page that the browser stalled on as not drawn, and leaves the entries from the next page on."""
        if self.at is None:
            # The browser stalled before it opened a file: its first entry is not drawn.
            if self.entries:
                self.record.failed(self.entries[0].id, -1, "the browser drew nothing")
                self.record.finished(self.entries.pop(0).id)
            return
        id, page = self.at
        while self.entries and self.entries[0].id != id:
            self.entries.pop(0)
        if page < 0:
            self.record.failed(id, page, "timed out")
            self.record.finished(self.entries.pop(0).id)
        else:
            self.record.failed(id, page, "timed out")
            entry = self.entries[0]
            self.entries[0] = reftest.PdfjsEntry(entry.id, entry.path, entry.password, entry.printed, page + 1,
                                                 entry.last, entry.skip)
        self.at = None


class Record:
    """What a capture has drawn: the pin's entries and the pages that were not drawn, which the pin records."""

    def __init__(self, pin):
        self.pin = pin
        self.entries = set(pin["entries"])
        self.lock = threading.Lock()

    def finished(self, id):
        with self.lock:
            self.entries.add(id)
            print("  %s" % id, flush=True)

    def failed(self, id, page, reason):
        with self.lock:
            key = id if page < 0 else "%s:%d" % (id, page)
            self.pin["failed"][key] = reason
            print("  %s: %s" % (key, reason), flush=True)

    def write(self):
        with self.lock:
            self.pin["entries"] = sorted(self.entries)
            with open(reftest.PDFJS_PIN, "w", encoding="utf-8", newline="\n") as f:
                json.dump(self.pin, f, indent=1, sort_keys=True)
                f.write("\n")


class Handler(http.server.SimpleHTTPRequestHandler):
    """Serves the checkout, a shard's work at /config?<shard>, and receives what the shard's page posts."""

    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=dev.ROOT, **kwargs)

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def do_GET(self):
        path, _, query = self.path.partition("?")
        if path != "/config":
            return super().do_GET()
        body = json.dumps(self.server.shards[int(query)].config()).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        path, _, query = self.path.partition("?")
        params = {name: values[0] for name, values in urllib.parse.parse_qs(query, keep_blank_values=True).items()}
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        shard = self.server.shards[int(params["shard"])]
        id, page = params.get("id"), int(params.get("page", -1))
        if self.server.verbose:
            print("  %s %s %s %d" % (time.strftime("%H:%M:%S"), params["shard"], path, page), id or "", flush=True)
        if path == "/start":
            shard.start(id, page)
        elif path == "/page":
            keep(body, reftest.pdfjs_reference(id, page))
            shard.active = time.monotonic()
        elif path == "/failed":
            shard.record.failed(id, page, body.decode("utf-8", "replace"))
        elif path == "/finished":
            shard.finished(id)
        elif path == "/done":
            shard.done.set()
        self.send_response(204)
        self.end_headers()

    def log_message(self, *args):
        pass


class Server(http.server.ThreadingHTTPServer):
    def __init__(self, shards, verbose):
        self.shards = shards
        self.verbose = verbose      # whether each post of a shard's page is printed
        super().__init__(("127.0.0.1", 0), Handler)
        threading.Thread(target=self.serve_forever, daemon=True).start()


def draw(server, shard):
    """Draws a shard's entries in the browser, which is launched again past each page that it stalls on."""
    browser = browsers.BROWSERS[BROWSER]
    url = "http://127.0.0.1:%d%s?%d" % (server.server_address[1], url_of(PAGE), shard.index)
    while shard.entries:
        profile = tempfile.mkdtemp(prefix="pdfjs-")
        process = None
        try:
            shard.done.clear()
            shard.active = time.monotonic()
            process = browser.launch(url, profile, None, HEADLESS)
            while not shard.done.wait(1):
                if time.monotonic() - shard.active > TIMEOUT:
                    shard.stalled()
                    break
            else:
                break
        finally:
            if process is not None:
                browsers.stop(process)
            shutil.rmtree(profile, ignore_errors=True)


def run(argv, measure):
    parser = argparse.ArgumentParser(prog="./dev.sh compare pdfjs")
    parser.add_argument("--jobs", type=int, default=min(os.cpu_count() or 4, 8), help="how many browsers draw at once")
    parser.add_argument("--all", action="store_true", help="capture every reference again, as a new set")
    parser.add_argument("--match", metavar="GLOB", action="append",
                        help="capture only the entries whose id matches this glob; given more than once, those that "
                             "any matches")
    parser.add_argument("--verbose", action="store_true", help="print where each browser is as it draws")
    args = parser.parse_args(argv)
    browser = browsers.BROWSERS[BROWSER]
    if not browser.installed(None):
        dev.fail("%s is not installed" % BROWSER)
    version = "%s %s" % (BROWSER, browser.version())
    build()

    pin = None
    if os.path.exists(reftest.PDFJS_PIN) and not args.all:
        with open(reftest.PDFJS_PIN, encoding="utf-8") as f:
            pin = json.load(f)
        if pin["browser"] != version:
            dev.fail("the references were drawn by %s, not %s; --all captures them again" % (pin["browser"], version))
    if pin is None:
        shutil.rmtree(reftest.PDFJS_REFERENCES, ignore_errors=True)
        pin = {"pdf.js": checkouts.PDFJS_COMMIT, "browser": version, "entries": [], "failed": {}}
    os.makedirs(reftest.PDFJS_REFERENCES, exist_ok=True)

    entries = [e for e in reftest.pdfjs_entries() if e.id not in pin["entries"]
               and (not args.match or any(fnmatch.fnmatch(e.id, pattern) for pattern in args.match))]
    record = Record(pin)
    print("pdfjs: drawing %d entries with %s" % (len(entries), version), flush=True)
    count = max(1, min(args.jobs, len(entries)))
    shards = [Shard(i, entries[i::count], record) for i in range(count)]
    server = Server(shards, args.verbose)
    try:
        with concurrent.futures.ThreadPoolExecutor(count) as pool:
            for _ in pool.map(lambda shard: draw(server, shard), shards):
                pass
    finally:
        server.shutdown()
        server.server_close()
        record.write()
    references = [name for name in os.listdir(reftest.PDFJS_REFERENCES) if name.endswith(reftest.PDFJS_EXTENSION)]
    size = sum(os.path.getsize(os.path.join(reftest.PDFJS_REFERENCES, name)) for name in references)
    print("pdfjs: %d references of %d entries, %.1f MB; %d not drawn" % (
        len(references), len(pin["entries"]), size / 1e6, len(pin["failed"])))
    return True
