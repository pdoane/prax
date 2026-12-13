#!/usr/bin/env python3
"""Builds the av1 test vectors: small bitstreams of each feature that the headers carry, which libaom's aomenc
writes from pictures that this script draws. Prints the C++ table that tools/harness/av1_vectors.h holds.

The vectors test what the decoder reads from a bitstream's headers, so any aomenc that writes the same features serves.
"""

import math
import os
import subprocess
import sys
import tempfile


def y4m(path, width, height, frames, depth):
    """Writes a 4:2:0 picture of waves in luma and gradients in chroma, which changes from frame to frame."""
    with open(path, "wb") as f:
        tag = "C420jpeg" if depth == 8 else "C420p10 XYSCSS=420P10"
        f.write(("YUV4MPEG2 W%d H%d F30:1 Ip A1:1 %s\n" % (width, height, tag)).encode())
        for frame in range(frames):
            f.write(b"FRAME\n")

            def put(value):
                value = max(0, min(255, value))
                f.write(bytes([value]) if depth == 8 else (value * 4).to_bytes(2, "little"))

            for y in range(height):
                for x in range(width):
                    put(int(128 + 100 * math.sin(x / 5.0 + frame) * math.cos(y / 7.0)))
            for plane in range(2):
                for y in range((height + 1) // 2):
                    for x in range((width + 1) // 2):
                        put(128 + (x if plane == 0 else y))


# Each vector: its name, its picture's width, height, frame count and bit depth, and aomenc's options.
VECTORS = (
    ("still", 64, 48, 1, 8, ["--end-usage=q", "--cq-level=30"]),
    ("tiled grain", 160, 136, 1, 10, ["-b", "10", "--input-bit-depth=10", "--full-still-picture-hdr",
                                      "--tile-columns=1", "--tile-rows=1", "--num-tile-groups=2",
                                      "--film-grain-test=1", "--end-usage=q", "--cq-level=20"]),
    ("two frames", 32, 32, 2, 8, ["--end-usage=q", "--cq-level=30"]),
    ("superres", 96, 80, 1, 8, ["--superres-mode=1", "--superres-kf-denominator=16", "--superres-denominator=16",
                                "--enable-restoration=1", "--cpu-used=4", "--end-usage=q", "--cq-level=40"]),
)


def encode(directory, name, width, height, frames, depth, options):
    source = os.path.join(directory, "source.y4m")
    out = os.path.join(directory, "out.obu")
    y4m(source, width, height, frames, depth)
    subprocess.run(["aomenc", source, "--limit=%d" % frames, "--obu", "--cpu-used=9", *options, "-o", out],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    with open(out, "rb") as f:
        return f.read()


def array(name, data):
    lines = ["inline constexpr uint8_t %s[] = {\n" % name]
    for at in range(0, len(data), 15):
        lines.append("    %s,\n" % ", ".join("0x%02X" % b for b in data[at:at + 15]))
    lines.append("};\n")
    return "".join(lines)


def main():
    out = []
    with tempfile.TemporaryDirectory() as directory:
        for name, width, height, frames, depth, options in VECTORS:
            data = encode(directory, name, width, height, frames, depth, options)
            identifier = "k" + "".join(word.capitalize() for word in name.split()) + "Obus"
            out.append("\n// The bitstream \"%s\": %d frame%s of %dx%d at %d bits.\n" % (
                name, frames, "" if frames == 1 else "s", width, height, depth))
            out.append(array(identifier, data))
    sys.stdout.write("".join(out))


if __name__ == "__main__":
    main()
