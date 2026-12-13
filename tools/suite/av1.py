#!/usr/bin/env python3
"""Checks lib/av1's decoder over the AV1 images of AVIF files, and over the frames of AV1 test vectors, against what the
av1 comparison recorded.

The corpora are the AVIF specification's test files (the `av1_avif` checkout), libavif's test data (the
`libavif_test_data` checkout), and libaom's test vectors (the `aom_test_vectors` checkout), IVF files that each have an
.md5 file beside them with a line for each frame. The av1_check harness lists each file's cases and decodes each case
(tools/suite/av1/av1_check.cpp). The record (suites/av1/digests.txt) holds lib/av1's status and the MD5 of its picture
for each case that it decodes as dav1d does, or refuses as NotSupported where dav1d's frame predicts from another, which
./dev.sh compare av1 --record writes (compare/av1.py).

A case of an AVIF file is one of its AV1-coded image items, as lib/heif reads them, and its key is the file's path under
its part and the item's ID, as av1-avif/Microsoft/Monochrome.avif:1. A case of a test vector is one of its frames, and
its key is the vector's name and the frame's index from zero, as aom-test-vectors/av1-1-b8-01-size-16x16.ivf:0. The
suite reads every frame of the vectors that code only intra frames (EVERY_FRAME), and the first frame, a key frame, of
the others. A case passes if lib/av1 gives the status and the MD5 that the record holds for it. A case that the record
does not hold fails. A file that lib/heif refuses has no cases; the notes count them.

`--dump DIR`, with --match, writes the planes of each case that the run selects as PGM files under DIR, in a directory
for each case.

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

# The record: a line for each case, its key, lib/av1's status ("ok" for Ok) and the MD5 of its picture ("-" for none).
RECORD = os.path.join(corpus.ROOT, "suites", "av1", "digests.txt")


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
    """Returns the cases of each part, which `binary`, a harness that lists files' cases as av1_check does, lists, and
    what is to be looked at in the listing: the files that lib/heif refuses, with the status, and those whose listing
    ends the harness."""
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


def read_record():
    """Returns the record: the status and the MD5 of each case, by its key."""
    record = {}
    if os.path.exists(RECORD):
        with open(RECORD, encoding="utf-8") as f:
            for line in f:
                if line.strip() and not line.startswith("#"):
                    key, status, md5 = line.split()
                    record[key] = ("" if status == "ok" else status, "" if md5 == "-" else md5)
    return record


def write_record(record):
    """Writes the record, which holds the status and the MD5 of each case by its key."""
    with open(RECORD, "w", encoding="utf-8", newline="\n") as f:
        f.write("# lib/av1's status and the MD5 of its picture of each case that it decodes as dav1d does, or refuses as\n"
                "# NotSupported where dav1d's frame predicts from another. ./dev.sh compare av1 --record writes it.\n")
        for key in sorted(record):
            status, md5 = record[key]
            f.write("%s %s %s\n" % (key, status or "ok", md5 or "-"))


def dump(binary, directory, case):
    """Writes the planes of the case under `directory`, and prints where."""
    target = os.path.join(directory, re.sub(r"[^A-Za-z0-9_.-]+", "_", case.key))
    done = subprocess.run([binary, "--dump", target, case.path, str(case.case_id)], stdout=subprocess.PIPE)
    lines = done.stdout.decode("utf-8", "replace").splitlines()
    if done.returncode != 0 or len(lines) != 1:
        print("%s: the harness ended without dumping its planes" % case.key)
        return
    for path in json.loads(lines[0])["dumped"]:
        print("%s: %s" % (case.key, path))


def main():
    ap = corpus.arguments(corpus.binary("av1_check"), None)
    ap.add_argument("--dump", metavar="DIR", help="write each selected case's planes under DIR")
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

    record = read_record()
    outcome = corpus.Results(args, suite, keys=keys)
    totals = {"cases": 0, "decoded": 0}
    for part, found in chosen:
        words = [word for case in found for word in (case.path, str(case.case_id))]
        for case, result in zip(found, run_batches([args.binary], words, BATCH, 2, {"status": "Crash", "md5": ""})):
            expected = record.get(case.key)
            same = expected is not None and expected == (result["status"], result["md5"])
            recorded = expected and {"status": expected[0], "md5": expected[1]}
            detail = json.dumps({"result": result, "recorded": recorded})
            outcome.case(case.key, int(same), status="CRASH" if result["status"] == "Crash" else corpus.OK,
                         detail=detail, part=part)
            totals["cases"] += 1
            totals["decoded"] += 1 if result["status"] == "" else 0

    notes = ["Of the %d cases, lib/av1 decodes %d." % (totals["cases"], totals["decoded"]),
             "lib/heif refuses %d AVIF files, which have no cases." % len(refused)]
    if args.verbose:
        for name, status in refused:
            print("%s  refused by lib/heif: %s" % (name, status))
    for name, status in refused:
        if status == "Crash":
            outcome.look("%s: listing its images ends the harness" % name)
    return outcome.finish(notes=notes)


if __name__ == "__main__":
    sys.exit(main())
