#!/usr/bin/env python3
"""Compares lib/av1's decoder with dav1d over the AV1 images of AVIF files, and over AV1 test vectors whose frames'
MD5s libaom's tests give.

The corpora are the AVIF specification's test files (the `av1_avif` checkout), libavif's test data (the
`libavif_test_data` checkout), and libaom's test vectors (the `aom_test_vectors` checkout), IVF files that each have
an .md5 file beside them with a line for each frame. The av1_compare harness lists each file's cases and decodes each
case with both decoders (tools/suite/av1/av1_compare.cpp).

A case of an AVIF file is one of its AV1-coded image items, as lib/heif reads them, and its key is the file's path under
its part and the item's ID, as av1-avif/Microsoft/Monochrome.avif:1. It passes if the two decoders agree that it decodes
or that it does not, and if lib/av1's picture is dav1d's: its extent, its bit depth, its subsampling and every sample of
every plane. A file that lib/heif refuses has no cases; the notes count them.

A case of a test vector is one of its frames, and its key is the vector's name and the frame's index from zero, as
aom-test-vectors/av1-1-b8-01-size-16x16.ivf:0. The suite reads every frame of the vectors that code only intra frames
(EVERY_FRAME), and the first frame, a key frame, of the others. It passes if the MD5 of lib/av1's picture, as libaom's
tests compute it, is the vector's, or if dav1d decodes a frame that predicts from other frames and lib/av1 refuses it
as NotSupported, which is what lib/av1 does with such a frame. dav1d's MD5 must be the vector's too, which checks the
harness's MD5, and a frame for which it is not is to be looked at.

A failing case says how: the status of the decoder that refuses it, or the first plane and position at which the two
pictures differ, how many samples differ and by how much at most. `--dump DIR`, with --match, writes the planes of
each case that the run selects, from each decoder, as PGM files under DIR, in a directory for each case.

The run fails on a case that fails without an entry in the errata, a recorded case that passes, or an entry that names
no case.
"""

import json
import os
import re
import subprocess
import sys

from tools.suite import corpus

# The number of cases that one run of the harness decodes, and of files that one run lists.
BATCH = 16

# The parts of the suite: the name of each, its corpus under third_party, and the extension of its files.
PARTS = (("av1-avif", os.path.join("av1-avif", "testFiles"), ".avif"),
         ("libavif", os.path.join("libavif", "tests", "data"), ".avif"),
         ("aom-test-vectors", "aom-test-vectors", ".ivf"))

# The test vectors whose every frame the suite reads, since every frame is a key frame or an intra frame.
EVERY_FRAME = ("av1-1-b8-02-allintra.ivf", "av1-1-b8-16-intra_only-intrabc-extreme-dv.ivf")

# The frame types of frames that predict from other frames (AV1 6.8.2), which lib/av1 refuses as NotSupported.
PREDICTED = ("inter", "switch")


class Case:
    """A case: its key, the path of its file, its ID in the file, and for a frame of a test vector, the MD5 that the
    vector gives it."""

    def __init__(self, key, path, case_id, md5=None):
        self.key = key
        self.path = path
        self.case_id = case_id
        self.md5 = md5


def run_batches(command, arguments, size, per, fallback):
    """Runs the harness `command` over `arguments`, `per` words to an item and `size` items to a run, and returns its
    answer to each item, parsed. An item whose run ends the harness is answered alone, and `fallback` answers an item
    that ends it alone."""
    answers = []
    for start in range(0, len(arguments), size * per):
        batch = arguments[start:start + size * per]
        count = len(batch) // per
        done = subprocess.run([*command, *batch], stdout=subprocess.PIPE)
        lines = done.stdout.decode("utf-8", "replace").splitlines()
        if done.returncode == 0 and len(lines) == count:
            answers += [json.loads(line) for line in lines]
            continue
        for item in range(count):
            words = batch[item * per:(item + 1) * per]
            done = subprocess.run([*command, *words], stdout=subprocess.PIPE)
            lines = done.stdout.decode("utf-8", "replace").splitlines()
            answers.append(json.loads(lines[0]) if done.returncode == 0 and len(lines) == 1 else fallback)
    return answers


def read_md5s(path):
    """Returns the MD5 of each frame of the vector at `path`, from the .md5 file beside it."""
    with open(path + ".md5", encoding="utf-8") as f:
        return [line.split()[0] for line in f if line.strip()]


def cases(binary):
    """Returns the cases of each part, and what is to be looked at in the listing: the files that lib/heif refuses,
    with the status, and those whose listing ends the harness."""
    files = []
    for part, directory, extension in PARTS:
        root = os.path.join(corpus.ROOT, "third_party", directory)
        for walk, _, names in os.walk(root):
            if ".git" in walk.split(os.sep):
                continue
            for name in names:
                if name.endswith(extension):
                    path = os.path.join(walk, name)
                    files.append((part, part + "/" + os.path.relpath(path, root).replace(os.sep, "/"), path))
    files.sort()
    listed = run_batches([binary, "--list"], [path for _, _, path in files], BATCH, 1, {"error": "Crash"})
    found = {part: [] for part, _, _ in PARTS}
    refused = []
    for (part, name, path), answer in zip(files, listed):
        if "error" in answer:
            refused.append((name, answer["error"]))
            continue
        ids = answer["ids"]
        if path.endswith(".ivf"):
            md5s = read_md5s(path)
            chosen = ids if os.path.basename(path) in EVERY_FRAME else ids[:1]
            found[part] += [Case("%s:%d" % (name, frame), path, frame, md5s[frame] if frame < len(md5s) else "")
                            for frame in chosen]
        else:
            found[part] += [Case("%s:%d" % (name, item), path, item) for item in ids]
    return [(part, found[part]) for part, _, _ in PARTS], refused


def failure(case, result):
    """Returns how lib/av1's answer for the case differs from what passes, in a line, or None if the case passes."""
    status = result["status"]
    if status == "Crash":
        return "the harness ended"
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
    if case.md5 is not None and not result["reference"]:
        return "the MD5 %s is not the vector's %s, and dav1d refuses the frame" % (result["md5"], case.md5)
    if case.md5 is not None:
        return "the MD5 %s is not the vector's %s, and the picture is dav1d's" % (result["md5"], case.md5)
    return None


def dump(binary, directory, case):
    """Writes the planes of the case from each decoder under `directory`, and prints where."""
    target = os.path.join(directory, re.sub(r"[^A-Za-z0-9_.-]+", "_", case.key))
    done = subprocess.run([binary, "--dump", target, case.path, str(case.case_id)], stdout=subprocess.PIPE)
    lines = done.stdout.decode("utf-8", "replace").splitlines()
    if done.returncode != 0 or len(lines) != 1:
        print("%s: the harness ended without dumping its planes" % case.key)
        return
    for path in json.loads(lines[0])["dumped"]:
        print("%s: %s" % (case.key, path))


def main():
    ap = corpus.arguments(corpus.binary("av1_compare"), None)
    ap.add_argument("--dump", metavar="DIR", help="write each selected case's planes, from each decoder, under DIR")
    args = ap.parse_args()
    if args.dump and not args.match:
        sys.exit("--dump writes the cases that --match selects")
    corpus.require(args.binary, "av1")
    suite = corpus.Data("av1")
    parts, refused = cases(args.binary)
    if not parts[0][1] or not parts[2][1]:
        sys.exit("AV1 corpora missing; run ./dev.sh fetch av1_avif libavif_test_data aom_test_vectors")
    keys = {case.key for _, found in parts for case in found}
    chosen = [(part, [case for case in found if suite.runs(case.key, args.match)]) for part, found in parts]
    if not any(found for _, found in chosen):
        sys.exit("no av1 cases selected")
    if args.list:
        return corpus.listing(chosen)
    if args.dump:
        for _, found in chosen:
            for case in found:
                dump(args.binary, args.dump, case)
        return 0

    outcome = corpus.Results(args, suite, keys=keys)
    totals = {"cases": 0, "equal": 0, "compared": 0, "unsupported": 0, "refused": 0, "differ": 0}
    crashed = {"status": "Crash", "reference": False, "frame": "", "extent": "", "differs": "", "compared": 0,
               "differ": 0, "largest": 0, "md5": "", "referenceMd5": ""}
    for part, found in chosen:
        words = [word for case in found for word in (case.path, str(case.case_id))]
        for case, result in zip(found, run_batches([args.binary], words, BATCH, 2, crashed)):
            why = failure(case, result)
            outcome.case(case.key, int(why is None), status="CRASH" if result["status"] == "Crash" else corpus.OK,
                         detail=why or "", part=part)
            if case.md5 is not None and result["status"] != "Crash" and result["referenceMd5"] != case.md5:
                outcome.look("%s: dav1d's MD5 %s is not the vector's %s" % (case.key, result["referenceMd5"] or
                                                                             "(no picture)", case.md5))
            totals["cases"] += 1
            totals["compared"] += result["compared"]
            totals["equal"] += 1 if result["status"] == "" and result["reference"] and not result["differs"] else 0
            totals["unsupported"] += 1 if result["status"] == "NotSupported" and result["reference"] else 0
            totals["refused"] += 1 if result["status"] != "" and not result["reference"] else 0
            totals["differ"] += 1 if result["differs"] else 0

    notes = ["Of the %d cases, %d decode to dav1d's pictures, %d differ from them, %d that dav1d decodes are refused"
             % (totals["cases"], totals["equal"], totals["differ"], totals["unsupported"]),
             "by lib/av1 as NotSupported, and %d are refused by both decoders. %d samples are compared. lib/heif"
             % (totals["refused"], totals["compared"]),
             "refuses %d AVIF files, which have no cases." % len(refused)]
    if args.verbose:
        for name, status in refused:
            print("%s  refused by lib/heif: %s" % (name, status))
    for name, status in refused:
        if status == "Crash":
            outcome.look("%s: listing its images ends the harness" % name)
    return outcome.finish(notes=notes)


if __name__ == "__main__":
    sys.exit(main())
