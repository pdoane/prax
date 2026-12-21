"""The suites: what each reads, the runner that drives it, and the harnesses that the runner needs.

`./dev.sh suite <name>` fetches what a suite reads, builds, and runs it. A suite's data, its errata and its scoreboard,
is under suites/<name>.
"""

import os
import sys

from tools import dev
from tools.gen import unicode_version


class Suite:
    """A suite, which `summary` says in a line. `checkouts` are what it reads (tools/fetch/checkouts.py), and `corpus`
    the paths under third_party whose presence says that it is checked out. `runner` is the module that runs it and the
    arguments before the run's own, and `harnesses` the build's targets that the runner drives. `unsupported` says why
    the suite cannot run on this platform, or is None if it can."""

    def __init__(self, name, summary, checkouts, corpus, runner, harnesses, unsupported=None):
        self.name = name
        self.summary = summary
        self.checkouts = checkouts
        self.corpus = corpus
        self.runner = runner
        self.harnesses = harnesses
        self.unsupported = unsupported

    def ready(self, directory):
        """Returns true if the suite's corpus is checked out and its harnesses are built in `directory`."""
        return (all(os.path.exists(os.path.join(dev.ROOT, "third_party", path)) for path in self.corpus)
                and all(os.path.exists(dev.executable(directory, harness)) for harness in self.harnesses))


def reftest(name, summary, checkouts, corpus, harnesses=("reftest",)):
    """A suite whose references are images (tools/suite/reftest.py)."""
    return Suite(name, summary, checkouts, corpus, ("tools.suite.reftest", name), harnesses)


SUITES = [
    Suite("css-parsing", "lib/css's tokenizer and parser against rust-cssparser's tests", ("cssparser",),
          ("cssparser/src",), ("tools.suite.css_parsing",), ("css_parsing",)),
    Suite("html-tokens", "lib/html's tokenizer against html5lib's tests", ("html5lib",), ("html5lib/tokenizer",),
          ("tools.suite.html_tokens",), ("html_tokens",)),
    Suite("html-tree", "lib/html's tree construction against WPT's html5lib trees", ("wpt",), ("wpt/.git",),
          ("tools.suite.html_tree",), ("html_tree",)),
    Suite("url-parsing", "lib/url's parser against WPT's URL data", ("wpt",), ("wpt/.git",),
          ("tools.suite.url_parsing",), ("url_parsing",)),
    Suite("re2", "lib/regex's RE2 syntax against the searches that RE2's tester recorded, as Go's regexp testdata keeps "
          "them", ("go_regexp",), ("go/src/regexp/testdata/re2-search.txt",), ("tools.suite.re2",), ("regex_re2",)),
    Suite("hyphen", "lib/text's hyphenation against libhyphen's tests of its dictionaries", ("libhyphen",),
          ("libhyphen/tests/Makefile.am",), ("tools.suite.hyphen",), ("text_hyphen_suite",)),
    Suite("harfbuzz", "lib/text's own shaper against HarfBuzz's shaping tests", ("harfbuzz",),
          ("harfbuzz/test/shape/data",), ("tools.suite.harfbuzz",), ("text_shape_suite",)),
    Suite("unicode", "lib/unicode against the Unicode Character Database's and UTS #46's conformance files",
          ("unicode",), (unicode_version.DIRECTORY + "/BidiTest.txt",), ("tools.suite.unicode",), ("unicode_conformance",)),
    # A run names the areas that it takes, every one unless it names some, as `./dev.sh suite wpt css`.
    Suite("wpt", "web-platform-tests in pr_shell, by area: CSS, the DOM, HTML, SVG, MathML, networking and the rest",
          ("wpt", "webfeatures", "fonts"), ("wpt/.git",), ("tools.suite.wpt.wpt",), ("pr_shell", "reftest")),
    Suite("intl-calendars", "lib/intl's calendars against ICU's dates, which compare intl records", (),
          ("intl-references/calendars",), ("tools.suite.intl.calendars",), ("intl_calendars",)),
    Suite("intl-collation", "lib/intl's collator against CLDR's root collation conformance files", ("cldr",),
          ("cldr/common/uca/allkeys_CLDR.txt",), ("tools.suite.intl.collation",), ("intl_collation",)),
    Suite("intl-tailorings", "lib/intl's collator against ICU's order of each CLDR collation, which compare intl "
          "records", (), ("intl-references/tailorings",), ("tools.suite.intl.tailorings",), ("intl_tailoring",)),
    Suite("font-coverage", "the font bundles' coverage of each common language's exemplar characters", ("cldr",),
          ("cldr/common/main",), ("tools.suite.font_coverage",), ()),
    reftest("resvg", "SVG renders against resvg's references", ("resvg_tests", "fonts"),
            ("resvg/crates/resvg/tests/tests",)),
    reftest("lottie-web", "Lottie renders against lottie-web's", ("lottie_corpora", "lottie_web"),
            ("lottie-web/version",), ("reftest", "lottie_reference")),
    reftest("skottie", "Lottie renders against Skottie's", ("lottie_corpora", "canvaskit", "resvg_tests"),
            ("canvaskit/version",), ("reftest", "lottie_reference")),
    reftest("rlottie", "Lottie renders against rlottie's, which compare lottie captures", ("lottie_corpora",),
            ("lottie/rlottie",)),
    reftest("lottie-ios", "Lottie renders against lottie-ios's snapshots", ("lottie_corpora",),
            ("lottie/lottie-ios/Tests/__Snapshots__",)),
    reftest("pdfium", "lib/pdf's pages against PDFium's pixel tests", ("pdfium",), ("pdfium/testing/resources/pixel",)),
    reftest("pdfjs", "lib/pdf's pages against pdf.js's images of its reftests, which compare pdfjs captures",
            ("pdf_corpora",), ("pdfjs-references", "pdf.js/test/test_manifest.json")),
    Suite("pages-invalidation", "changes to the real pages that ./dev.sh pages roll captures, each checked against a "
          "full recomputation", ("fonts",), ("pages/pages.json",), ("tools.pages.invalidation",), ("invalidation",)),
    Suite("pages-frames", "the frames of the real pages that ./dev.sh pages roll captures, on each renderer: the second "
          "against the first, and those scrolled against fresh plans", ("fonts",), ("pages/pages.json",),
          ("tools.pages.frames",), ("pr_shell",)),
    Suite("commonmark", "lib/markdown against the CommonMark spec's examples", ("commonmark",),
          ("commonmark-spec/spec.txt",), ("tools.suite.markdown.markdown_spec", "commonmark"), ("markdown_spec",)),
    Suite("gfm", "lib/markdown against GitHub Flavored Markdown's examples", ("cmark_gfm",),
          ("cmark-gfm/test/spec.txt",), ("tools.suite.markdown.markdown_spec", "gfm"), ("markdown_spec",)),
    Suite("markdown-dom", "lib/markdown's DOM against both specs' examples", ("commonmark", "cmark_gfm"),
          ("commonmark-spec/spec.txt", "cmark-gfm/test/spec.txt"), ("tools.suite.markdown.markdown_dom",),
          ("markdown_dom",)),
    Suite("av1", "lib/av1 over AVIF files' AV1 images and AV1 test vectors, against digests that compare av1 records",
          ("av1_avif", "libavif_test_data", "aom_test_vectors"), ("av1-avif/.git", "libavif/.git",
          "aom-test-vectors/commit"), ("tools.suite.av1",), ("av1_check",)),
    Suite("avif", "lib/image's AVIF codec over the AVIF files of the AVIF specification and of libavif, against "
          "digests that compare av1 records", ("av1_avif", "libavif_test_data"), ("av1-avif/.git", "libavif/.git"),
          ("tools.suite.avif",), ("avif_check",)),
    Suite("exr", "lib/exr over OpenEXR's test images, against digests that compare exr records",
          ("openexr_images",), ("openexr-images/.git",), ("tools.suite.exr",), ("exr_check",)),
    Suite("test262", "lib/js with lib/intl against test262's tests of ECMA-262 and ECMA-402", ("test262",),
          ("test262-ecma262/test/intl402",), ("tools.suite.test262.test262", "test262"), ("js_test262",)),
    Suite("pdf-objects", "lib/pdf's objects beside qpdf's readings of them, which compare pdf records",
          ("pdf_corpora",), ("pdf-references", "qpdf/qpdf/qtest/qpdf"), ("tools.suite.pdf_objects",),
          ("pdf_objects",)),
    Suite("pdf-conformance", "the PDF writer's archival, tagged PDFs against veraPDF's PDF/UA-2 and PDF/A-4 profiles",
          ("verapdf", "prince_samples", "wpt"), ("verapdf-installer/archive.digest",),
          ("tools.suite.pdf_conformance",), ("pr_shell",)),
    Suite("bmpsuite", "lib/image's BMP decoder against Jason Summers's BMP Suite", ("bmpsuite",),
          ("bmpsuite/archive.digest",), ("tools.suite.bmpsuite",), ("decode_compare",)),
    Suite("pillow", "lib/image's Targa and DDS decoders against Pillow's test images", ("pillow_images",),
          ("pillow/.git",), ("tools.suite.pillow",), ("decode_compare",)),
    Suite("qoi", "lib/image's QOI decoder against the format's reference images", ("qoi_test_images",),
          ("qoi-test-images/archive.digest",), ("tools.suite.qoi",), ("decode_compare",)),
    Suite("jbig2", "lib/image's JBIG2 decoder against SerenityOS's test files of each feature of T.88",
          ("serenity_jbig2",), ("serenity-jbig2/Tests/LibGfx/test-inputs/jbig2",), ("tools.suite.jbig2",),
          ("decode_compare",)),
    Suite("jpeg2000", "lib/jpeg2000 against the conformance data of T.803 and its reference images",
          ("openjpeg_data",), ("openjpeg-data/input/conformance",), ("tools.suite.jpeg2000",), ("jpeg2000_check",)),
    # esctest needs termios, and a Windows pseudoconsole would rewrite the sequences that it tests.
    Suite("esctest", "lib/vterm against esctest's escape sequences", ("esctest",), ("esctest2/esctest",),
          ("tools.suite.esctest",), ("vterm_esctest",),
          "esctest runs on a POSIX pseudoterminal" if sys.platform == "win32" else None),
]

BY_NAME = {suite.name: suite for suite in SUITES}


def named(name):
    """Returns the suite that `name` names, or exits naming every suite."""
    if name not in BY_NAME:
        dev.fail("no suite named %s; one of: %s" % (name, " ".join(BY_NAME)))
    return BY_NAME[name]
