#!/usr/bin/env python3
"""Checks lib/exr's decoder over the OpenEXR project's test images, against what the exr comparison recorded.

The corpus is the `openexr_images` checkout, whose files are images of each layout, channel type and compression of the
file format, and damaged files of its fuzzing. The exr_check harness decodes each file (tools/suite/exr/exr_check.cpp):
every channel of every level of every part, in the form that it is stored in, and its digest. The record
(suites/exr/digests.txt) holds the status and the digest of each file that lib/exr decoded, or refused, as OpenEXR's
core library does, which ./dev.sh compare exr --record writes (compare/exr.py).

A case is one file, and its key is its path under the corpus, as openexr-images/ScanLines/Desk.exr. It passes if lib/exr
gives the status and the digest that the record holds for it. A file that the record does not hold fails.

The run fails on a case that fails without an entry in the errata, a recorded case that passes, or an entry that names
no case.
"""

import json
import os
import subprocess
import sys

from tools.suite import corpus

# The part of the suite, and its corpus under third_party.
PART = "openexr-images"
IMAGES = os.path.join(corpus.ROOT, "third_party", PART)

# The compressions, by the names that the harnesses read.
COMPRESSIONS = ("none", "rle", "zips", "zip", "piz", "pxr24", "b44", "b44a", "dwaa", "dwab")

# The record: a line for each file, its key, lib/exr's status ("ok" for Ok) and the digest of its decode.
RECORD = os.path.join(corpus.ROOT, "suites", "exr", "digests.txt")


def is_image(directory, name):
    """Returns true if a file of the checkout is an OpenEXR file: by its extension, or as any file of the damaged files
    of OpenEXR's fuzzing."""
    return name.endswith(".exr") or os.path.basename(directory) == "Damaged"


def images():
    """Returns the key and path of each file of the corpus, in the order of their keys."""
    files = []
    for walk, _, names in os.walk(IMAGES):
        if ".git" in walk.split(os.sep):
            continue
        for name in names:
            if is_image(walk, name):
                path = os.path.join(walk, name)
                files.append((PART + "/" + os.path.relpath(path, IMAGES).replace(os.sep, "/"), path))
    return sorted(files)


def read_record():
    """Returns the record: the status and the digest of each file, by its key."""
    record = {}
    if os.path.exists(RECORD):
        with open(RECORD, encoding="utf-8") as f:
            for line in f:
                if line.strip() and not line.startswith("#"):
                    key, status, digest = line.split()
                    record[key] = ("" if status == "ok" else status, digest)
    return record


def write_record(record):
    """Writes the record, which holds the status and the digest of each file by its key."""
    with open(RECORD, "w", encoding="utf-8") as f:
        f.write("# lib/exr's status and the digest of its decode of each file of the OpenEXR project's test images that it\n"
                "# decodes, or refuses, as OpenEXR's core library does. ./dev.sh compare exr --record writes it.\n")
        for key in sorted(record):
            status, digest = record[key]
            f.write("%s %s %s\n" % (key, status or "ok", digest))


def answer(binary, path):
    """Returns the harness's answer for the file at `path`. A file that ends the harness is answered with the status
    Crash."""
    done = subprocess.run([binary, path], stdout=subprocess.PIPE)
    lines = done.stdout.decode("utf-8", "replace").splitlines()
    if done.returncode == 0 and len(lines) == 1:
        return json.loads(lines[0])
    return {"status": "Crash", "digest": ""}


def main():
    ap = corpus.arguments(corpus.binary("exr_check"), None)
    args = ap.parse_args()
    suite = corpus.Data("exr")
    files = images()
    if not files:
        sys.exit("OpenEXR corpora missing; run ./dev.sh fetch openexr_images")
    chosen = [(key, path) for key, path in files if suite.runs(key, args.match)]
    if not chosen:
        sys.exit("no exr cases selected")
    if args.list:
        return corpus.listing([(PART, chosen)])
    corpus.require(args.binary, "exr")
    record = read_record()
    outcome = corpus.Results(args, suite, keys={key for key, _ in files})
    refused = 0
    for key, path in chosen:
        result = answer(args.binary, path)
        expected = record.get(key)
        same = expected is not None and expected == (result["status"], result["digest"])
        detail = json.dumps({"result": result, "recorded": expected and {"status": expected[0], "digest": expected[1]}})
        outcome.case(key, int(same), status="CRASH" if result["status"] == "Crash" else corpus.OK, detail=detail,
                     part=PART)
        refused += 1 if expected is not None and expected[0] != "" else 0
    notes = ["Of the %d files, %d are refused, as OpenEXR refuses them or as deep data alone, which lib/exr does not read."
             % (len(chosen), refused)]
    return outcome.finish(notes=notes)


if __name__ == "__main__":
    sys.exit(main())
