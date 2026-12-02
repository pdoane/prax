#!/usr/bin/env python3
"""Decodes the streams that Draco's reference encoder writes with lib/draco and the reference decoder.

A case is a group of streams and the shape that they encode, `<group>/<shape>`, as the draco_encoded harness lists them
(tools/suite/draco/draco_encoded.cpp): the encoder's speeds, sets of attributes, prediction schemes and quantizations of
each shape, a large mesh, metadata, point clouds, and streams of a shape cut short and changed. A part of the suite is a
group. A case passes if the two decoders agree on every stream to the bit, and lib/draco survives every damaged one.

The run fails on a case that fails without an entry in the errata, a recorded case that passes, or an entry that names
no case.
"""

import subprocess
import sys

from tools.suite import corpus


def main():
    args = corpus.arguments(corpus.binary("draco_encoded"), "").parse_args()
    corpus.require(args.binary, "prax-draco")
    data = corpus.Data("prax-draco")
    listed = subprocess.run([args.binary, "--list"], stdout=subprocess.PIPE, check=True).stdout.decode().split()
    parts = [(group, [corpus.Check("%s/%d" % (group, shape), (group, str(shape))) for shape in range(int(count))])
             for group, count in zip(listed[0::2], listed[1::2])]
    if args.list:
        return corpus.listing(parts)
    return corpus.check_cases(args, data, parts)


if __name__ == "__main__":
    sys.exit(main())
