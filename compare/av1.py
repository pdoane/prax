"""The av1 domain: lib/av1's decoder beside dav1d (av1/av1_compare.cpp), over the AV1 images of AVIF files and the
frames of AV1 test vectors, as the av1 suite reads them (tools/suite/av1.py).

A case of lib/av1 agrees if both decoders decode it or both refuse it, and lib/av1's picture is dav1d's: its extent,
its bit depth, its subsampling and every sample of every plane. A frame of a test vector agrees if the MD5 of lib/av1's
picture, as libaom's tests compute it, is the vector's, or if dav1d decodes a frame that predicts from other frames and
lib/av1 refuses it as NotSupported, which is what lib/av1 does with such a frame. dav1d's MD5 must be the vector's too,
which checks the harness's MD5.

With --record, lib/av1's status and MD5 of each case that agrees are written to the av1 suite's record
(suites/av1/digests.txt), which Prax's av1 suite checks lib/av1 against without dav1d.
"""

import argparse
import os

from compare import build, errata
from tools import dev
from tools.suite import av1 as av1_suite

# The frame types of frames that predict from other frames (AV1 6.8.2), which lib/av1 refuses as NotSupported.
PREDICTED = ("inter", "switch")

# The answer for a case whose decode ends the harness.
AV1_CRASHED = {"status": "Crash", "reference": False, "frame": "", "extent": "", "differs": "", "compared": 0,
               "differ": 0, "largest": 0, "md5": "", "referenceMd5": ""}


def av1_difference(case, result):
    """Returns how lib/av1's answer for the case differs from dav1d's, in a line, or None if it agrees."""
    status = result["status"]
    if status == "Crash":
        return "the harness ended"
    if case.md5 is not None and result["referenceMd5"] != case.md5:
        return "dav1d's MD5 %s is not the vector's %s" % (result["referenceMd5"] or "(no picture)", case.md5)
    if status == "NotSupported" and result["frame"] in PREDICTED:
        return None
    decoded = status == ""
    if case.md5 is not None:
        if decoded and result["md5"] == case.md5:
            return None
        if not decoded:
            return "lib/av1 refuses the %s frame: %s" % (result["frame"] or "unknown", status)
    elif not decoded and not result["reference"]:
        return None
    elif not decoded:
        return "lib/av1 refuses the %s frame, which dav1d decodes: %s" % (result["frame"] or "unknown", status)
    elif not result["reference"]:
        return "lib/av1 decodes the image, which dav1d refuses"
    if result["differs"]:
        line = result["differs"]
        if result["differ"]:
            line += "; %d of %d samples differ, by at most %d" % (result["differ"], result["compared"],
                                                                 result["largest"])
        return line
    if case.md5 is not None:
        return "the MD5 %s is not the vector's %s, and the picture is dav1d's" % (result["md5"], case.md5)
    return None


def check_av1(record):
    """Compares lib/av1 with dav1d over the av1 suite's cases, and returns whether every case agrees and, with
    `record`, the record of those that do."""
    program = build.program("av1_compare")
    parts, refused = av1_suite.cases(program)
    account = errata.Account("av1", "av1")
    recorded = {}
    for _, found in parts:
        words = [word for case in found for word in (case.path, str(case.case_id))]
        for case, result in zip(found, av1_suite.run_batches([program], words, av1_suite.BATCH, 2, AV1_CRASHED)):
            why = av1_difference(case, result)
            account.add(case.key, why is None, why or "")
            if why is None:
                recorded[case.key] = (result["status"], result["md5"])
    for name, status in refused:
        print("av1: %s: refused by lib/heif: %s" % (name, status))
    agreed = account.report()
    if record:
        av1_suite.write_record(recorded)
        print("av1: recorded %d cases in %s" % (len(recorded), os.path.relpath(av1_suite.RECORD, dev.ROOT)))
    return agreed


def run(argv, measure):
    parser = argparse.ArgumentParser(prog="./dev.sh compare av1")
    parser.add_argument("--record", action="store_true",
                        help="write lib/av1's digests of the cases that agree to the av1 suite's record")
    args = parser.parse_args(argv)
    return check_av1(args.record)
