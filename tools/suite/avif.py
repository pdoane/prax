#!/usr/bin/env python3
"""Checks lib/image's AVIF codec over the AVIF files of the AVIF specification's test files (the `av1_avif` checkout)
and libavif's test data (the `libavif_test_data` checkout) against what the avif comparison recorded. The avif_check
harness decodes each file's primary image (tools/suite/avif/avif_check.cpp).

A case is one file, and its key is its path under its part, as av1-avif/Microsoft/Monochrome.avif. The record
(suites/avif/digests.txt) holds lib/image's status and the digest of its image for each file that it decodes as libavif
does, each sample within one step of libavif's conversion to RGB, or refuses as libavif does, or for which the
comparison's errata say that lib/image is right; ./dev.sh compare av1 --record writes it (compare/av1.py). A case
passes if lib/image gives the status and the digest that the record holds for it. A case that the record does not hold
fails.

`--dump DIR`, with --match, writes the image of each case that the run selects as a PAM file under DIR, in a directory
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

# The number of files that one run of the harness decodes.
BATCH = 8

# The parts of the suite: the name of each, and its corpus under third_party.
PARTS = (("av1-avif", os.path.join("av1-avif", "testFiles")),
         ("libavif", os.path.join("libavif", "tests", "data")))

# The record: a line for each file, its key, lib/image's status ("ok" for Ok) and the digest of its image ("-" for
# none).
RECORD = os.path.join(corpus.ROOT, "suites", "avif", "digests.txt")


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


def answers(command, paths, crashed):
    """Returns the answer of the harness `command` for the file at each of `paths`. A file whose decode ends the harness
    is answered with `crashed`."""
    results = []
    for start in range(0, len(paths), BATCH):
        batch = paths[start:start + BATCH]
        done = subprocess.run([*command, *batch], stdout=subprocess.PIPE)
        lines = done.stdout.decode("utf-8", "replace").splitlines()
        if done.returncode == 0 and len(lines) == len(batch):
            results += [json.loads(line) for line in lines]
            continue
        for path in batch:
            done = subprocess.run([*command, path], stdout=subprocess.PIPE)
            lines = done.stdout.decode("utf-8", "replace").splitlines()
            results.append(json.loads(lines[0]) if done.returncode == 0 and len(lines) == 1 else crashed)
    return results


def read_record():
    """Returns the record: the status and the digest of each file, by its key."""
    record = {}
    if os.path.exists(RECORD):
        with open(RECORD, encoding="utf-8") as f:
            for line in f:
                if line.strip() and not line.startswith("#"):
                    key, status, digest = line.split()
                    record[key] = ("" if status == "ok" else status, "" if digest == "-" else digest)
    return record


def write_record(record):
    """Writes the record, which holds the status and the digest of each file by its key."""
    with open(RECORD, "w", encoding="utf-8", newline="\n") as f:
        f.write("# lib/image's status and the digest of its image of each AVIF file that it decodes, or refuses, as\n"
                "# libavif does, or as the avif comparison's errata say. ./dev.sh compare av1 --record writes it.\n")
        for key in sorted(record):
            status, digest = record[key]
            f.write("%s %s %s\n" % (key, status or "ok", digest or "-"))


def dump(binary, directory, key, path):
    """Writes the image of the case under `directory`, and prints where."""
    target = os.path.join(directory, re.sub(r"[^A-Za-z0-9_.-]+", "_", key))
    done = subprocess.run([binary, "--dump", target, path], stdout=subprocess.PIPE)
    lines = done.stdout.decode("utf-8", "replace").splitlines()
    if done.returncode != 0 or len(lines) != 1:
        print("%s: the harness ended without dumping its image" % key)
        return
    for written in json.loads(lines[0])["dumped"]:
        print("%s: %s" % (key, written))


def main():
    ap = corpus.arguments(corpus.binary("avif_check"), None)
    ap.add_argument("--dump", metavar="DIR", help="write each selected case's image under DIR")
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

    record = read_record()
    outcome = corpus.Results(args, suite, keys=keys)
    totals = {"files": 0, "decoded": 0, "refused": 0}
    crashed = {"status": "Crash", "digest": ""}
    for part, files in chosen:
        for (key, _), result in zip(files, answers([args.binary], [path for _, path in files], crashed)):
            expected = record.get(key)
            same = expected is not None and expected == (result["status"], result["digest"])
            detail = json.dumps({"result": result, "recorded": expected and {"status": expected[0],
                                                                             "digest": expected[1]}})
            outcome.case(key, int(same), status="CRASH" if result["status"] == "Crash" else corpus.OK,
                         detail=detail, part=part)
            totals["files"] += 1
            totals["decoded"] += 1 if result["status"] == "" else 0
            totals["refused"] += 1 if result["status"] not in ("", "Crash") else 0

    notes = ["Of the %d files, lib/image decodes %d and refuses %d." % (totals["files"], totals["decoded"],
                                                                         totals["refused"])]
    return outcome.finish(notes=notes)


if __name__ == "__main__":
    sys.exit(main())
