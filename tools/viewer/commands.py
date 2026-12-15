"""`./dev.sh viewer`: the draw viewer, from the default build, or Debug or Release when asked."""

import os

from tools import dev
from tools.browsers import browsers
from tools.build import build as builds
from tools.fetch import checkouts
from tools.suite import reftest

USAGE = {
    "viewer": """\
./dev.sh viewer [debug|release] [--document <which>] [args...]
    the draw viewer, comparing lib/draw's renderers over collections of documents. --document opens at the document
    that a number or a word of the name picks. The viewer's usage lists the rest""",
}


def viewer(argv):
    dev.usage(argv, USAGE["viewer"])
    checkouts.fetch("fonts")
    mode = argv.pop(0) if argv[:1] in (["debug"], ["release"]) else None
    directory = builds.build(mode).directory
    program = dev.executable(directory, "viewer")
    # PDFium's pixel tests that are templates show as the PDF files that the pdfium suite expands them into.
    if os.path.isdir(reftest.PDFIUM_PIXEL):
        reftest.pdfium_tests(directory)
    # pdf.js's reftests are listed as the pdfjs suite selects them, with pdf.js's images of their pages, once the pdfjs
    # comparison has captured them (tools/viewer/suite_pdfjs.cpp).
    listing = os.path.join(directory, "suites", "pdfjs", "entries.txt")
    if not os.path.exists(reftest.PDFJS_PIN) and os.path.exists(listing):
        os.remove(listing)
    elif os.path.exists(reftest.PDFJS_PIN):
        os.makedirs(os.path.dirname(listing), exist_ok=True)
        with open(listing, "w", encoding="utf-8", newline="\n") as f:
            for entry in reftest.pdfjs_entries():
                images = [reftest.pdfjs_reference(entry.id, page) for page in range(entry.last + 1)]
                while images and not os.path.exists(images[-1]):
                    images.pop()
                if images:
                    f.write("\t".join([entry.id, entry.path, entry.password or "", "print" if entry.printed else ""] +
                                       [i if os.path.exists(i) else "" for i in images]) + "\n")
    # The other pages of third_party, such as MathFonts' tests, which name their resources from the root, are served
    # from a server of the directory that runs as long as the viewer does.
    third_party = os.path.join(dev.ROOT, "third_party")
    server = browsers.Server(third_party) if os.path.isdir(third_party) else None
    command = [program, *argv]
    if server is not None:
        command += ["--third-party-server", str(server.server_address[1])]
    try:
        # WPT's reftests are served from WPT's own server, which runs as long as the viewer does.
        if os.path.isdir(os.path.join(third_party, "wpt", ".git")):
            dev.python("tools.suite.wpt.wpt_serve", "--around", "third_party/wpt", *command)
        else:
            dev.run(command)
    finally:
        if server is not None:
            server.shutdown()
