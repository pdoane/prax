"""The exr domain: lib/exr's decoder beside OpenEXR's core library (exr/exr_compare.cpp), over the OpenEXR project's
test images, those images written again by OpenEXR's encoder in each compression and layout, and images that the
harness makes, of channels of each pixel type, subsampled chroma and layers, which OpenEXR's encoder writes in scan
lines, tiles, mip chains and rip maps, in each compression.

A file agrees if both decoders decode it or both refuse it, and every sample that both decode is OpenEXR's, bit for
bit. A file whose only parts are deep data, which lib/exr does not read, agrees if lib/exr refuses it as NotSupported.
The samples of a data window outside its display window, which lib/exr's first level does not hold, are not compared.

With --record, the digests of lib/exr's decodes of the test images that agree are written to the exr suite's record
(suites/exr/digests.txt), which Prax's exr suite checks lib/exr against without OpenEXR (tools/suite/exr.py).
"""

import argparse
import concurrent.futures
import json
import os
import subprocess

from compare import build, errata, speed
from tools import dev
from tools.bench import engine
from tools.suite import exr as suite

# The images of the checkout that the recompressed part writes again, the compressions, by the names that the harness
# reads, and the layouts.
SOURCES = ("ScanLines/Desk.exr", "ScanLines/Tree.exr", "TestImages/WideColorGamut.exr", "LuminanceChroma/Garden.exr",
           "MultiView/Balls.exr")
LAYOUTS = ("scanlines", "tiles")

# The images that the written part makes, by their channels and extent, and the layouts that each is written in, in
# every compression: extents that leave partial blocks and tiles, subsampled chroma, layers, and levels of whole tiles,
# since OpenEXR's encoder writes the partial tiles of a level past the first at the extent that they have in the first.
WRITTEN = (("rgba", 83, 71, ("scanlines",)), ("chroma", 84, 70, ("scanlines",)), ("rgba", 150, 97, ("tiles",)),
           ("rgba", 256, 128, ("mip", "rip")), ("layers", 77, 45, ("scanlines", "tiles")))

# Where the files that OpenEXR's encoder writes are kept.
STREAMS = os.path.join(build.ROOT, "exr_streams")


def written(program):
    """Returns the key and path of each file of the recompressed and written parts, which OpenEXR's encoder writes
    once."""
    os.makedirs(STREAMS, exist_ok=True)
    files = []
    for source in SOURCES:
        stem = os.path.splitext(os.path.basename(source))[0]
        for compression in suite.COMPRESSIONS:
            for layout in LAYOUTS:
                name = "%s.%s.%s.exr" % (stem, compression, layout)
                path = os.path.join(STREAMS, name)
                if not os.path.exists(path):
                    subprocess.run([program, "--encode", compression, layout, os.path.join(suite.IMAGES, source), path])
                if os.path.exists(path):
                    files.append(("recompressed/" + name, path))
    for channels, width, height, layouts in WRITTEN:
        for compression in suite.COMPRESSIONS:
            for layout in layouts:
                name = "%s.%dx%d.%s.%s.exr" % (channels, width, height, compression, layout)
                path = os.path.join(STREAMS, name)
                if not os.path.exists(path):
                    subprocess.run([program, "--make", channels, str(width), str(height), compression, layout, path])
                if os.path.exists(path):
                    files.append(("written/" + name, path))
    return files


def bench_files(program):
    """Returns the files that the exr benchmarks decode, which OpenEXR's encoder writes once into the stream cache that
    Prax's exr benchmark reads (tools/bench/engine.py)."""
    os.makedirs(engine.EXR_STREAMS, exist_ok=True)
    for source in engine.EXR_SOURCES:
        stem = os.path.splitext(os.path.basename(source))[0]
        for compression in engine.EXR_COMPRESSIONS:
            path = os.path.join(engine.EXR_STREAMS, "%s.%s.scanlines.exr" % (stem, compression))
            if not os.path.exists(path):
                subprocess.run([program, "--encode", compression, "scanlines", os.path.join(engine.EXR_IMAGES, source),
                                path], check=True)
    return engine.exr_files()


def answer(program, path):
    """Returns the harness's answer for the file at `path`. A file that ends the harness is answered with the status
    Crash."""
    done = subprocess.run([program, path], stdout=subprocess.PIPE)
    lines = done.stdout.decode("utf-8", "replace").splitlines()
    if done.returncode == 0 and len(lines) == 1:
        return json.loads(lines[0])
    return {"status": "Crash", "reference": False, "parts": 0, "compared": 0, "differ": 0, "outside": 0,
            "shapes": False, "deep": 0, "compressions": [], "digest": ""}


def agrees(result):
    """Returns true if lib/exr decodes the file as OpenEXR does, or refuses it as OpenEXR does."""
    decoded = result["status"] == ""
    readable = result["parts"] - result["deep"]
    if result["status"] == "NotSupported" and result["reference"] and readable == 0:
        return True
    if decoded != result["reference"]:
        return False
    return not decoded or (result["differ"] == 0 and result["shapes"])


def run(argv, measure):
    parser = argparse.ArgumentParser(prog="./dev.sh compare exr")
    parser.add_argument("--record", action="store_true",
                        help="write the digests of the test images that agree to the exr suite's record")
    args = parser.parse_args(argv)
    from tools.fetch import checkouts
    checkouts.fetch("openexr_images")
    program = build.program("exr_compare")
    images = suite.images()
    files = images + written(program)
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as pool:
        results = list(pool.map(lambda file: answer(program, file[1]), files))
    account = errata.Account("exr", "exr")
    for (key, _), result in zip(files, results):
        account.add(key, agrees(result), json.dumps(result))
    agreed = account.report()
    if args.record:
        recorded = {key: (result["status"], result["digest"]) for (key, _), result in zip(files, results)
                    if key.startswith(suite.PART + "/") and agrees(result)}
        suite.write_record(recorded)
        print("exr: recorded %d digests in %s" % (len(recorded), os.path.relpath(suite.RECORD, dev.ROOT)))
    timed = speed.table([program, "--bench", *bench_files(program)], "exr_compare", measure)
    return agreed and timed
