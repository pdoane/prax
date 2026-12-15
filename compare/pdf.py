"""The pdf domain: qpdf's readings of the pdf-objects suite's corpora, captured as the suite's references
(tools/suite/pdf_objects.py). The suite compares lib/pdf's reading of each file with them; this captures those that are
missing, with the installed qpdf, which must be the release that the suite names, so that the suite runs without
qpdf.
"""

import argparse
import os

from tools.suite import pdf_objects


def run(argv, measure):
    parser = argparse.ArgumentParser(prog="./dev.sh compare pdf")
    parser.add_argument("--jobs", type=int, default=os.cpu_count(), help="how many qpdf processes run at once")
    args = parser.parse_args(argv)
    count, missing = pdf_objects.capture_missing(args.jobs)
    print("pdf: %d of qpdf %s's %d references captured" % (count - missing, pdf_objects.QPDF_VERSION, count))
    return not missing
