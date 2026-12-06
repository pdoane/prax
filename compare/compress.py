"""The compress domain: lib/compress beside the reference libraries of its formats and Apple's libcompression
(compress/compress_compare.cpp), and lib/zstd beside Zstandard's reference library, both ways
(compress/zstd_agreement.cpp).

The speed comparison writes the reference encoders' streams of its inputs to the stream cache, which the benchmark of
lib/compress alone decodes (./dev.sh bench compress).
"""

import argparse
import os

from compare import agreement, build, speed
from tools.bench import engine


def run(argv, measure):
    parser = argparse.ArgumentParser(prog="./dev.sh compare compress")
    parser.add_argument("--corpus", action="store_true",
                        help="the Silesia corpus, encoded as well as decoded, in place of the default inputs")
    parser.add_argument("cases", nargs="*", help="cases by the start of the name, as bootstrap.css lzfse; every case by "
                        "default")
    args = parser.parse_args(argv)
    os.makedirs(engine.COMPRESS_STREAMS, exist_ok=True)
    if args.corpus:
        from tools.fetch import checkouts
        checkouts.fetch("silesia")
        paths = [os.path.join(engine.SILESIA, name) for name in checkouts.SILESIA_FILES]
        options = ["--encode"]
    else:
        paths = engine.COMPRESS_INPUTS
        options = ["--small", str(engine.COMPRESS_SMALL)]
    inputs = [arg for path in paths for arg in ("--input", path)]
    timed = speed.table([build.program("compress_compare"), *inputs, *options, "--streams", engine.COMPRESS_STREAMS,
                         *args.cases], "compress_compare", measure)
    agreed = agreement.check(build.program("zstd_agreement"), "compress", "zstd")
    return agreed and timed
