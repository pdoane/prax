"""The conformance suites: what each reads, the runner that drives it, and the harnesses that the runner needs.

`./dev.sh suite <name>` fetches what a suite reads, builds, and runs it. A suite's data, its errata and its scoreboard,
is under suites/, in the directory that its runner names.
"""

import os
import sys

from tools import dev


class Suite:
    """A suite. `checkouts` are what it reads (tools/fetch/checkouts.py), and `corpus` the paths under third_party whose
    presence says that it is checked out. `runner` is the module that runs it and the arguments before the run's own,
    and `harnesses` the build's targets that the runner drives. `unsupported` says why the suite cannot run on this
    platform, or is None if it can."""

    def __init__(self, name, checkouts, corpus, runner, harnesses, unsupported=None):
        self.name = name
        self.checkouts = checkouts
        self.corpus = corpus
        self.runner = runner
        self.harnesses = harnesses
        self.unsupported = unsupported

    def ready(self, directory):
        """Returns true if the suite's corpus is checked out and its harnesses are built in `directory`."""
        return (all(os.path.exists(os.path.join(dev.ROOT, "third_party", path)) for path in self.corpus)
                and all(os.path.exists(dev.executable(directory, harness)) for harness in self.harnesses))


def reftest(name, checkouts, corpus, harnesses=("reftest",)):
    """A suite whose references are images (tools/suite/reftest.py)."""
    return Suite(name, checkouts, corpus, ("tools.suite.reftest", name), harnesses)


def wpt(name):
    """A suite of web-platform-tests, run in pr_shell (tools/suite/wpt/wpt.py). The runner renders the SVG documents of
    reftests with the reftest harness."""
    return Suite(name + "-wpt", ("wpt", "webfeatures", "fonts"), ("wpt/.git",), ("tools.suite.wpt.wpt", name),
                 ("pr_shell", "reftest"))


SUITES = [
    Suite("css-parsing", ("cssparser",), ("cssparser/src",), ("tools.suite.css_parsing",), ("css_parsing",)),
    *(wpt(name) for name in ("css", "dom", "encoding", "html", "infrastructure", "networking")),
    Suite("html-tokens", ("html5lib",), ("html5lib/tokenizer",), ("tools.suite.html_tokens",), ("html_tokens",)),
    Suite("html-tree", ("wpt",), ("wpt/.git",), ("tools.suite.html_tree",), ("html_tree",)),
    Suite("url-parsing", ("wpt",), ("wpt/.git",), ("tools.suite.url_parsing",), ("url_parsing",)),
    # The conformance files of the Unicode Character Database and of UTS #46, against lib/unicode.
    Suite("unicode", ("unicode",), ("unicode/BidiTest.txt",), ("tools.suite.unicode",), ("unicode_conformance",)),
    *(wpt(name) for name in ("url", "mathml", "media-source", "mimesniff", "performance", "svg", "wasm", "webaudio",
                             "xhr")),
    # The names and roles of the documents' semantic trees.
    wpt("accessibility"),
    # The WPT runner's own tests against the checkout and its server, and the rulings of web_features.txt.
    Suite("wpt-runner", ("wpt", "webfeatures"), ("wpt/.git",), ("tools.suite.wpt.runner_tests",),
          ("pr_shell", "reftest")),
    # lib/intl's calendars against ICU's dates, which the intl comparison records (compare/intl.py).
    Suite("intl-calendars", (), ("intl-references/calendars",), ("tools.suite.intl.calendars",), ("intl_calendars",)),
    # CLDR's conformance files of its root collation, against lib/intl's collator.
    Suite("intl-collation", ("cldr",), ("cldr/common/uca/allkeys_CLDR.txt",), ("tools.suite.intl.collation",),
          ("intl_collation",)),
    # lib/intl's collator against ICU's order of the words of every collation of CLDR's, which the intl comparison
    # records (compare/intl.py).
    Suite("intl-tailorings", (), ("intl-references/tailorings",), ("tools.suite.intl.tailorings",),
          ("intl_tailoring",)),
    # The font bundles' coverage of each common language's exemplar characters, as CLDR gives them.
    Suite("font-coverage", ("cldr",), ("cldr/common/main",), ("tools.suite.font_coverage",), ()),
    reftest("resvg", ("resvg_tests", "fonts"), ("resvg/crates/resvg/tests/tests",)),
    reftest("lottie-web", ("lottie_corpora", "lottie_web"), ("lottie-web/version",), ("reftest", "lottie_reference")),
    reftest("skottie", ("lottie_corpora", "canvaskit", "resvg_tests"), ("canvaskit/version",),
            ("reftest", "lottie_reference")),
    reftest("rlottie", ("lottie_corpora",), ("lottie/rlottie",), ("reftest",)),
    reftest("lottie-ios", ("lottie_corpora",), ("lottie/lottie-ios/Tests/__Snapshots__",)),
    Suite("commonmark", ("commonmark",), ("commonmark-spec/spec.txt",),
          ("tools.suite.markdown.markdown_spec", "commonmark"), ("markdown_spec",)),
    Suite("gfm", ("cmark_gfm",), ("cmark-gfm/test/spec.txt",), ("tools.suite.markdown.markdown_spec", "gfm"),
          ("markdown_spec",)),
    Suite("markdown-dom", ("commonmark", "cmark_gfm"), ("commonmark-spec/spec.txt", "cmark-gfm/test/spec.txt"),
          ("tools.suite.markdown.markdown_dom",), ("markdown_dom",)),
    # OpenEXR's test images, decoded by lib/exr against what the exr comparison recorded (compare/exr.py).
    Suite("exr", ("openexr_images",), ("openexr-images/.git",), ("tools.suite.exr",), ("exr_check",)),
    # lib/font's readers beside FreeType, over the build's test fonts.
    Suite("font-freetype", (), (), ("tools.suite.font_freetype",), ("font_compare",)),
    # test262's tests of ECMA-262 and ECMA-402, in lib/js with lib/intl.
    Suite("test262", ("test262",), ("test262-ecma262/test/intl402",), ("tools.suite.test262.test262", "test262"),
          ("js_test262",)),
    # Our damaged inputs: decoders given each byte changed and each prefix (suites/prax-decoders).
    Suite("prax-decoders", (), (), ("tools.suite.prax.decoders",), ("decoder_check",)),
    # Our shapes: lib/path's fills and combinations over random polygons and curves (suites/prax-paths).
    Suite("prax-paths", (), (), ("tools.suite.prax.paths",), ("path_check",)),
    # Jason Summers's BMP Suite, decoded by lib/image beside the PNGs of its pictures.
    Suite("bmpsuite", ("bmpsuite",), ("bmpsuite/archive.digest",), ("tools.suite.bmpsuite",), ("decode_compare",)),
    # Pillow's Targa and DDS test images, decoded by lib/image beside the PNGs of their pictures.
    Suite("pillow", ("pillow_images",), ("pillow/.git",), ("tools.suite.pillow",), ("decode_compare",)),
    # The QOI format's reference images, decoded by lib/image beside their PNGs.
    Suite("qoi", ("qoi_test_images",), ("qoi-test-images/archive.digest",), ("tools.suite.qoi",), ("decode_compare",)),
    # esctest needs termios, and a Windows pseudoconsole would rewrite the sequences that it tests.
    Suite("esctest", ("esctest",), ("esctest2/esctest",), ("tools.suite.esctest",), ("vterm_esctest",),
          "esctest runs on a POSIX pseudoterminal" if sys.platform == "win32" else None),
]

BY_NAME = {suite.name: suite for suite in SUITES}


def named(name):
    """Returns the suite that `name` names, or exits naming every suite."""
    if name not in BY_NAME:
        dev.fail("no suite named %s; one of: %s" % (name, " ".join(BY_NAME)))
    return BY_NAME[name]
