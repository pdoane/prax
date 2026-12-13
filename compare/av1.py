"""The av1 domain: lib/av1's decoder beside dav1d (av1/av1_compare.cpp), over the AV1 images of AVIF files and the
frames of AV1 test vectors, as the av1 suite reads them (tools/suite/av1.py); and lib/image's AVIF codec beside libavif
(av1/avif_compare.cpp), over the avif suite's AVIF files (tools/suite/avif.py).

A case of lib/av1 agrees if both decoders decode it or both refuse it, and lib/av1's picture is dav1d's: its extent,
its bit depth, its subsampling and every sample of every plane. A frame of a test vector agrees if the MD5 of lib/av1's
picture, as libaom's tests compute it, is the vector's, or if dav1d decodes a frame that predicts from other frames and
lib/av1 refuses it as NotSupported, which is what lib/av1 does with such a frame. dav1d's MD5 must be the vector's too,
which checks the harness's MD5.

A file of lib/image agrees if both decode it or both refuse it, and lib/image's image is libavif's: its stored extent
after the clean aperture, the depth of its samples, its alpha and whether the alpha is premultiplied, its orientation,
and its pixels, each sample of which may differ from the sample of libavif's conversion to RGB by one step. The files
that the avif suite defers (suites/avif/deferred.txt) are left out.

With --record, lib/av1's status and MD5 of each case that agrees are written to the av1 suite's record
(suites/av1/digests.txt), and lib/image's status and digest of each file that agrees, or that the errata record, to the
avif suite's (suites/avif/digests.txt): Prax's suites check Prax against them without dav1d and libavif.

The speed comparison measures lib/av1 and lib/image beside dav1d and libavif in C, over the av1 benchmark's cases
(tools/bench/av1_cases.h), and beside dav1d's assembly where the build assembles it (av1_speed_asm).
"""

import argparse
import os
import platform
import shutil

from compare import build, errata, speed
from tools import dev
from tools.suite import av1 as av1_suite
from tools.suite import avif as avif_suite
from tools.suite import corpus
from tools.bench import engine

def asm():
    """Returns true if the build assembles dav1d's assembly (av1/CMakeLists.txt), which the speed comparison measures
    beside its C: on a 64-bit Arm processor that is not running Windows, and on x86-64 where NASM assembles it: on
    Windows, which fetches NASM, and elsewhere where NASM is installed."""
    machine = platform.machine().lower()
    return ((machine in ("arm64", "aarch64") and os.name != "nt")
            or (machine in ("x86_64", "amd64") and (os.name == "nt" or shutil.which("nasm") is not None)))


# The frame types of frames that predict from other frames (AV1 6.8.2), which lib/av1 refuses as NotSupported.
PREDICTED = ("inter", "switch")

# The answers for a case whose decode ends a harness.
AV1_CRASHED = {"status": "Crash", "reference": False, "frame": "", "extent": "", "differs": "", "compared": 0,
               "differ": 0, "largest": 0, "md5": "", "referenceMd5": ""}
AVIF_CRASHED = {"status": "Crash", "reference": "", "extent": "", "referenceExtent": "", "depth": 0,
                "referenceDepth": 0, "alpha": "", "referenceAlpha": "", "orientation": 0, "referenceOrientation": 0,
                "differs": "", "compared": 0, "over": 0, "largest": 0, "previews": 0, "digest": ""}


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


def avif_difference(result):
    """Returns how lib/image's answer for a file differs from libavif's, in a line, or None if it agrees."""
    status = result["status"]
    if status == "Crash":
        return "the harness ended"
    decoded = status == ""
    reference = result["reference"] == ""
    if not decoded and not reference:
        return None
    if not decoded:
        return "lib/image refuses the file, which libavif decodes: %s" % status
    if not reference:
        return "lib/image decodes the file, which libavif refuses: %s" % result["reference"]
    return result["differs"] or None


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


def check_avif(record):
    """Compares lib/image's AVIF codec with libavif over the avif suite's files but those that it defers, and returns
    whether every file agrees or differs as the errata record, writing, with `record`, the record of those files."""
    program = build.program("avif_compare")
    deferred = corpus.Data("avif")
    files = [(key, path) for _, found in avif_suite.cases() for key, path in found if deferred.left_out(key) is None]
    account = errata.Account("av1", "avif")
    recorded = {}
    for (key, _), result in zip(files, avif_suite.answers([program], [path for _, path in files], AVIF_CRASHED)):
        why = avif_difference(result)
        account.add(key, why is None, why or "")
        if result["status"] != "Crash" and (why is None or key in account.errata):
            recorded[key] = (result["status"], result["digest"])
    agreed = account.report()
    if record:
        avif_suite.write_record(recorded)
        print("avif: recorded %d files in %s" % (len(recorded), os.path.relpath(avif_suite.RECORD, dev.ROOT)))
    return agreed


def run(argv, measure):
    parser = argparse.ArgumentParser(prog="./dev.sh compare av1")
    parser.add_argument("--record", action="store_true",
                        help="write lib/av1's and lib/image's digests of the cases that agree to the suites' records")
    args = parser.parse_args(argv)
    agreed = check_av1(args.record)
    agreed = check_avif(args.record) and agreed
    paths = engine.av1_files([])
    timed = speed.table([build.program("av1_speed"), *paths], "av1_speed", measure)
    if asm():
        timed = speed.table([build.program("av1_speed_asm"), *paths], "av1_speed_asm", measure) and timed
    return agreed and timed
