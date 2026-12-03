#!/usr/bin/env python3
"""Compares lib/image's AVIF codec with libavif over the AVIF files of the AVIF specification's test files (the
`av1_avif` checkout) and libavif's test data (the `libavif_test_data` checkout). The avif_compare harness decodes each
file's primary image with both (tools/suite/avif/avif_compare.cpp).

A case is one file, and its key is its path under its part, as av1-avif/Microsoft/Monochrome.avif. It passes if the two
agree that the file decodes or that it does not, and if lib/image's image is libavif's: its stored extent after the
clean aperture, the depth of its samples, its alpha and whether the alpha is premultiplied, its orientation, and its
pixels, each sample of which may differ from the sample of libavif's conversion to RGB by one step. A passing case's
detail gives the largest difference of a sample. A failing case says how it fails: the status of the decoder that
refuses the file, or the first way in which the images differ.

`--dump DIR`, with --match, writes each decoder's image of each case that the run selects as a PAM file under DIR, in a
directory for each case.

The run fails on a case that fails without an entry in the errata, a recorded case that passes, or an entry that names
no case.
"""

import json
import os
import re
import subprocess
import sys

from tools.suite import corpus

# The number of files that one run of the harness compares.
BATCH = 8

# The parts of the suite: the name of each, and its corpus under third_party.
PARTS = (("av1-avif", os.path.join("av1-avif", "testFiles")),
         ("libavif", os.path.join("libavif", "tests", "data")))

# The answer for a file whose decode ends the harness.
CRASHED = {"status": "Crash", "reference": "", "extent": "", "referenceExtent": "", "depth": 0, "referenceDepth": 0,
           "alpha": "", "referenceAlpha": "", "orientation": 0, "referenceOrientation": 0, "differs": "",
           "compared": 0, "over": 0, "largest": 0}


def cases():
    """Returns each case's key and the path of its file, by part."""
    found = []
    for part, directory in PARTS:
        root = os.path.join(corpus.ROOT, "third_party", directory)
        files = []
        for walk, _, names in os.walk(root):
            if ".git" in walk.split(os.sep):
                continue
            for name in names:
                if name.endswith(".avif"):
                    path = os.path.join(walk, name)
                    files.append((part + "/" + os.path.relpath(path, root).replace(os.sep, "/"), path))
        found.append((part, sorted(files)))
    return found


def answers(binary, paths):
    """Returns the harness's answer for the file at each of `paths`. A file whose decode ends the harness is answered
    with the status Crash."""
    results = []
    for start in range(0, len(paths), BATCH):
        batch = paths[start:start + BATCH]
        done = subprocess.run([binary, *batch], stdout=subprocess.PIPE)
        lines = done.stdout.decode("utf-8", "replace").splitlines()
        if done.returncode == 0 and len(lines) == len(batch):
            results += [json.loads(line) for line in lines]
            continue
        for path in batch:
            done = subprocess.run([binary, path], stdout=subprocess.PIPE)
            lines = done.stdout.decode("utf-8", "replace").splitlines()
            results.append(json.loads(lines[0]) if done.returncode == 0 and len(lines) == 1 else CRASHED)
    return results


def failure(result):
    """Returns how lib/image's answer for a file differs from libavif's, in a line, or None if the case passes."""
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


def dump(binary, directory, key, path):
    """Writes each decoder's image of the case under `directory`, and prints where."""
    target = os.path.join(directory, re.sub(r"[^A-Za-z0-9_.-]+", "_", key))
    done = subprocess.run([binary, "--dump", target, path], stdout=subprocess.PIPE)
    lines = done.stdout.decode("utf-8", "replace").splitlines()
    if done.returncode != 0 or len(lines) != 1:
        print("%s: the harness ended without dumping its images" % key)
        return
    for written in json.loads(lines[0])["dumped"]:
        print("%s: %s" % (key, written))


def main():
    ap = corpus.arguments(corpus.binary("avif_compare"), None)
    ap.add_argument("--dump", metavar="DIR", help="write each selected case's images, from each decoder, under DIR")
    args = ap.parse_args()
    if args.dump and not args.match:
        sys.exit("--dump writes the cases that --match selects")
    suite = corpus.Data("avif")
    parts = cases()
    if not all(files for _, files in parts):
        sys.exit("AVIF corpora missing; run ./dev.sh fetch av1_avif libavif_test_data")
    keys = {key for _, files in parts for key, _ in files}
    chosen = [(part, [(key, path) for key, path in files if suite.runs(key, args.match)]) for part, files in parts]
    if not any(files for _, files in chosen):
        sys.exit("no avif cases selected")
    if args.list:
        return corpus.listing(chosen)
    corpus.require(args.binary, "avif")
    if args.dump:
        for _, files in chosen:
            for key, path in files:
                dump(args.binary, args.dump, key, path)
        return 0

    outcome = corpus.Results(args, suite, keys=keys)
    totals = {"files": 0, "decoded": 0, "refused": 0, "compared": 0, "largest": 0}
    for part, files in chosen:
        for (key, _), result in zip(files, answers(args.binary, [path for _, path in files])):
            why = failure(result)
            both = result["status"] == "" and result["reference"] == ""
            detail = why or ("largest difference %d" % result["largest"] if both else "both refuse")
            outcome.case(key, int(why is None), status="CRASH" if result["status"] == "Crash" else corpus.OK,
                         detail=detail, part=part)
            totals["files"] += 1
            totals["decoded"] += 1 if both else 0
            totals["refused"] += 1 if result["status"] not in ("", "Crash") and result["reference"] != "" else 0
            totals["compared"] += result["compared"]
            if both and not result["differs"]:
                totals["largest"] = max(totals["largest"], result["largest"])

    notes = ["Of the %d files, %d decode with both, and %d are refused by both. %d samples are compared, and the"
             % (totals["files"], totals["decoded"], totals["refused"], totals["compared"]),
             "largest difference of a sample of an image that matches is %d step." % totals["largest"]]
    return outcome.finish(notes=notes)


if __name__ == "__main__":
    sys.exit(main())
