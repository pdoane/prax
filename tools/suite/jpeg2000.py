#!/usr/bin/env python3
"""Decodes the conformance data of ITU-T T.803 | ISO/IEC 15444-4 with lib/jpeg2000, beside the images it decodes to.

The corpus is the `openjpeg_data` checkout, the OpenJPEG project's copy of the data and of its references. The
jpeg2000_check harness decodes each file at a reduction and compares it with its references
(tools/suite/jpeg2000/jpeg2000_check.cpp), and a case passes if each component is within the largest difference of a
sample and the mean squared error that the case allows:

- p0 and p1: class 1 of profiles 0 and 1, the codestreams whose components the c1p0 and c1p1 PGX files hold, each in
  the bounds that T.803 sets, as OpenJPEG's tests list them (tests/conformance/CMakeLists.txt).
- file: the JP2 files, whose images the jp2 TIFF files hold, as red, green and blue at 8 bits, within a difference of 4
  and a mean squared error of 1. An image in an ICC profile's space is converted to sRGB as the references are.
- the codestreams of letters: the images that the PPM and PGM files hold, of their components or repeated to the
  image's extent, exactly.
- subsampling and zoo: JP2 files of subsampled components, of sYCC and of sRGB, beside OpenJPEG's decodes of them,
  within a difference of 4 and a mean squared error of 2, which the rounding of the irreversible transforms allows.

Class 0 is left out: its references decode fewer bit planes or layers than the codestreams hold, in ways that T.803's
tables give and that OpenJPEG's tests do not reproduce either.
"""

import json
import os
import subprocess
import sys

from tools.suite import corpus

ROOT = os.path.join(corpus.ROOT, "third_party", "openjpeg-data")
INPUT = os.path.join(ROOT, "input", "conformance")
BASELINE = os.path.join(ROOT, "baseline", "conformance")

# The number of cases that one run of the harness answers.
BATCH = 8

# The bounds of class 1, by codestream: the reduction, and the largest difference and the mean squared error of each
# component (T.803, as OpenJPEG's tests list them).
CLASS1 = {
    "p0_01": (0, [0], [0]),
    "p0_02": (0, [0], [0]),
    "p0_03": (0, [0], [0]),
    "p0_04": (0, [5, 4, 6], [0.776, 0.626, 1.070]),
    "p0_05": (0, [2, 2, 2, 0], [0.302, 0.307, 0.269, 0]),
    "p0_06": (0, [635, 403, 378, 0], [11287, 6124, 3968, 0]),
    "p0_07": (0, [0, 0, 0], [0, 0, 0]),
    "p0_08": (1, [0, 0, 0], [0, 0, 0]),
    "p0_09": (0, [0], [0]),
    "p0_10": (0, [0, 0, 0], [0, 0, 0]),
    "p0_11": (0, [0], [0]),
    "p0_12": (0, [0], [0]),
    "p0_13": (0, [0, 0, 0, 0], [0, 0, 0, 0]),
    "p0_14": (0, [0, 0, 0], [0, 0, 0]),
    "p0_15": (0, [0], [0]),
    "p0_16": (0, [0], [0]),
    "p1_01": (0, [0], [0]),
    "p1_02": (0, [5, 4, 6], [0.765, 0.616, 1.051]),
    "p1_03": (0, [2, 2, 1, 0], [0.3, 0.210, 0.200, 0]),
    "p1_04": (0, [624], [3080]),
    "p1_05": (0, [40, 40, 40], [8.458, 9.816, 10.154]),
    "p1_06": (0, [2, 2, 2], [0.6, 0.6, 0.6]),
    "p1_07": (0, [0, 0], [0, 0]),
}


class Case:
    """A file of the corpus: its key, its path, the reduction that it decodes at, its references, and the bounds of each
    component's difference from them."""

    def __init__(self, key, path, reduction, references, peaks, errors):
        self.key = key
        self.path = path
        self.reduction = reduction
        self.references = references
        self.peaks = peaks
        self.errors = errors


def cases():
    """Returns the cases of the corpus by part, or none if the corpus is missing."""
    if not os.path.isdir(INPUT) or not os.path.isdir(BASELINE):
        return []
    baseline = sorted(os.listdir(BASELINE))
    profiles = []
    for stem, (reduction, peaks, errors) in sorted(CLASS1.items()):
        prefix = "c1" + stem + "_"
        references = [os.path.join(BASELINE, name) for name in baseline if name.startswith(prefix)]
        profiles.append(Case(stem + ".j2k", os.path.join(INPUT, stem + ".j2k"), reduction, references, peaks, errors))
    files = [Case("file%d.jp2" % n, os.path.join(INPUT, "file%d.jp2" % n), 0,
                  [os.path.join(BASELINE, "jp2_%d.tif" % n)], [4] * 3, [1.0] * 3) for n in range(1, 10)]
    images = []
    for name in sorted(os.listdir(INPUT)):
        stem, extension = os.path.splitext(name)
        if extension != ".j2c" and not stem.startswith(("subsampling", "zoo")):
            continue
        references = [os.path.join(BASELINE, other) for other in baseline
                      if os.path.splitext(other)[0] == stem or other.startswith(stem + "_")]
        bounded = stem.startswith(("subsampling", "zoo"))
        images.append(Case(name, os.path.join(INPUT, name), 0, references, [4] * 3 if bounded else None,
                           [2.0] * 3 if bounded else None))
    return [("class1", profiles), ("jp2", files), ("images", images)]


def answers(binary, chosen):
    """Returns the harness's answer for each case. A case that ends the harness is answered with the status Crash."""
    specs = ["%s@%d=%s" % (case.path, case.reduction, ",".join(case.references)) for case in chosen]
    results = []
    for start in range(0, len(specs), BATCH):
        batch = specs[start:start + BATCH]
        done = subprocess.run([binary, *batch], stdout=subprocess.PIPE)
        lines = done.stdout.decode("utf-8", "replace").splitlines()
        if done.returncode == 0 and len(lines) == len(batch):
            results += [json.loads(line) for line in lines]
            continue
        for spec in batch:
            done = subprocess.run([binary, spec], stdout=subprocess.PIPE)
            lines = done.stdout.decode("utf-8", "replace").splitlines()
            ok = done.returncode == 0 and len(lines) == 1
            results.append(json.loads(lines[0]) if ok else {"status": "Crash", "peak": [], "mse": [], "error": ""})
    return results


def passes(case, result):
    """Returns true if each component of a case's decode is within its bounds: exact, if the case gives none."""
    if result["status"] != "" or result["error"] != "" or not result["peak"]:
        return False
    peaks = case.peaks or [0] * len(result["peak"])
    errors = case.errors or [0] * len(result["mse"])
    if len(result["peak"]) != len(peaks):
        return False
    return all(peak <= bound for peak, bound in zip(result["peak"], peaks)) and \
        all(error <= bound for error, bound in zip(result["mse"], errors))


def main():
    ap = corpus.arguments(corpus.binary("jpeg2000_check"), None)
    args = ap.parse_args()
    suite = corpus.Data("jpeg2000")
    parts = cases()
    chosen = [(part, [case for case in found if suite.runs(case.key, args.match)]) for part, found in parts]
    if not any(found for _, found in chosen):
        sys.exit("jpeg2000 corpus missing; run ./dev.sh fetch openjpeg_data")
    if args.list:
        return corpus.listing(chosen)
    corpus.require(args.binary, "jpeg2000")
    results = corpus.Results(args, suite, keys={case.key for _, found in parts for case in found})
    for part, found in chosen:
        for case, result in zip(found, answers(args.binary, found)):
            crashed = result["status"] == "Crash"
            results.case(case.key, int(passes(case, result)), status="CRASH" if crashed else corpus.OK,
                         detail=json.dumps(result), part=part)
    return results.finish()


if __name__ == "__main__":
    sys.exit(main())
