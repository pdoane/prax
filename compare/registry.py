"""The domains of the comparisons: what each compares Prax with, the programs that it builds, what it reads, and its
runner. A domain's summary is one line of `./dev.sh compare list`; its runner's module says the rest.

A domain's runner compares in two ways. Speed: the domain's programs measure each engine on the same workloads, and the
rows, filed by engine, print side by side (speed.py). Agreement: a program checks Prax against another implementation
case by case (agreement.py), and the run fails on a case that differs unless the domain's errata record it (errata.py).
"""

import sys

from compare import (av1, browser, compress, draw, exr, flex, font, intl, lottie, markdown, pdf, pdfjs, standalone,
                     storage, terminals, vterm)
from tools import dev
from tools.bench import perf


class Domain:
    """A domain. `targets` are the programs that it builds, `fetch` the checkouts that it reads
    (tools/fetch/checkouts.py), and `run(args, measure)` its runner, given the arguments after its name and the measure
    that engines compare on (speed.py), which returns false if the comparison failed. `prax` are the programs of Prax's
    release build that it runs whole, such as an app. A domain that is `named` runs only when it is named, as one that
    opens the windows of other applications does. `check()`, if the domain has one, runs its programs briefly on inputs
    of the tree's own, which need no checkout, and returns false if they failed."""

    def __init__(self, name, summary, targets, fetch, run, prax=(), named=False, check=None):
        self.name = name
        self.summary = summary
        self.targets = targets
        self.fetch = fetch
        self.run = run
        self.prax = list(prax)
        self.named = named
        self.check = check


DOMAINS = [
    Domain("compress", "lib/compress beside zlib, Brotli, Zstandard and libcompression; lib/zstd's agreement",
           ["compress_compare", "zstd_agreement"], ["css", "fonts"], compress.run),
    Domain("flex", "lib/layout's flex boxes beside Yoga and Taffy; Prax's text in Yoga",
           ["flex_compare", "text_yoga_check"], ["fonts"], flex.run),
    Domain("vterm", "lib/vterm beside libvterm; the adapters' text",
           ["vterm_compare", "vterm_libvterm_check"], [], vterm.run),
    Domain("numbers", "lib/core's number conversions beside <charconv>",
           ["number_compare"], [], standalone.runner("number_compare", "numbers")),
    Domain("format", "lib/core's format strings beside <format>",
           ["format_compare"], [], standalone.runner("format_compare", "format")),
    Domain("intl", "lib/intl's services beside the platform's ICU, on macOS; ICU's answers that the intl suites check",
           ["intl_compare"] if dev.darwin() else [], ["cldr"], intl.run),
    Domain("wasm", "lib/wasm's interpreter beside wasm3",
           ["wasm_compare"], [], standalone.runner("wasm_compare", "wasm")),
    Domain("exr", "lib/exr beside OpenEXR; --record writes the exr suite's digests",
           ["exr_compare"], ["openexr_images"], exr.run),
    Domain("av1", "lib/av1 beside dav1d and the AVIF codec beside libavif; --record writes the av1 and avif suites' "
           "digests", ["av1_compare", "avif_compare", "av1_speed"] + (["av1_speed_asm"] if av1.asm() else []),
           ["av1_avif", "libavif_test_data", "aom_test_vectors"], av1.run),
    Domain("lottie", "rlottie's renders, captured as the rlottie suite's references",
           ["rlottie_reference"], ["lottie_corpora"], lottie.run),
    Domain("pdf", "qpdf's readings of PDF files, captured as the pdf-objects suite's references",
           [], ["pdf_corpora"], pdf.run),
    Domain("pdfjs", "pdf.js's images of the pages of its reftests, captured as the pdfjs suite's references",
           [], ["pdf_corpora"], pdfjs.run, named=True),
    Domain("font", "lib/font's readers beside FreeType's, over the test fonts", ["font_compare"], ["fonts"], font.run),
    Domain("draw", "lib/draw's renderers beside Blend2D and CoreGraphics, on the draw benchmarks' drawings and pages",
           ["draw_compare"], ["fonts", "pages"], draw.run, check=draw.check),
    Domain("markdown", "lib/markdown's HTML beside cmark-gfm's",
           ["markdown_spec", "cmark_gfm_reference"], ["cmark_gfm"], markdown.run),
    Domain("storage", "lib/storage's database beside SQLite's, alone and beside a writer in another process",
           [] if sys.platform == "win32" else ["storage_compare"], [], storage.run),
    Domain("browser", "the scripted benchmarks in pr_shell and in the browsers installed",
           [], [], browser.run,
           prax=sorted({target for bench in perf.scripted_named([]) for target in bench.harnesses}
                       | ({"webkit_host"} if dev.darwin() else set())), named=True),
    Domain("terminals", "the Prax terminal app beside the terminal applications installed, on macOS",
           ["terminal_feed"] if dev.darwin() else [], [], terminals.run,
           prax=["terminal"] if dev.darwin() else [], named=True),
]

BY_NAME = {domain.name: domain for domain in DOMAINS}
