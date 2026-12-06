#!/usr/bin/env python3
"""Builds the webp test vectors: small files of each feature, which libwebp's cwebp, img2webp and webpmux write, or its
encoder through a small program where cwebp does not set what the file must hold, and the CRC-32 of the Rgba8 pixels
of each frame as libwebp decodes them, through Pillow. Writes lib/webp/tests/webp_vectors.h.

Each vector reaches one case of the format: the lossless transforms and color caches that the methods and qualities
choose, each size of palette that packs pixels, near-lossless preprocessing; lossy segments, token partitions, filter
types and strengths, spatial noise shaping; alpha raw, and compressed under each filter and with its levels reduced;
animations whose frames lie at offsets, are disposed to the background, and blend or not; and an extended file's
metadata. A case that webpinfo can see in the file, such as an alpha filter or a number of partitions, is checked
there, so that a vector that misses its case fails here.

The tools must be libwebp 1.6.0's, as must the library that pkg-config finds and Pillow's: the version whose
decoding lib/webp matches.

Usage: python3 lib/webp/tests/gen_webp_vectors.py
"""

import io
import os
import re
import subprocess
import sys
import tempfile
import zlib

from PIL import Image, features

VERSION = "1.6.0"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "webp_vectors.h")

# A program that encodes raw Rgba8 pixels with libwebp's encoder and the option that cwebp does not expose: the number
# of token partitions, as a power of two.
ENCODER = r"""
#include <stdio.h>
#include <stdlib.h>
#include <webp/encode.h>

int main(int argc, char** argv) {
    int width = atoi(argv[2]), height = atoi(argv[3]);
    FILE* in = fopen(argv[1], "rb");
    unsigned char* rgba = malloc((size_t)width * height * 4);
    if (fread(rgba, 4, (size_t)width * height, in) != (size_t)width * height)
        return 1;
    fclose(in);
    WebPConfig config;
    if (!WebPConfigInit(&config))
        return 1;
    config.quality = (float)atof(argv[4]);
    config.partitions = atoi(argv[5]);
    config.segments = 4;
    // The token buffer, which the encoder otherwise keeps, writes a single partition.
    config.low_memory = 1;
    WebPPicture picture;
    if (!WebPPictureInit(&picture))
        return 1;
    picture.width = width;
    picture.height = height;
    WebPMemoryWriter writer;
    WebPMemoryWriterInit(&writer);
    picture.writer = WebPMemoryWrite;
    picture.custom_ptr = &writer;
    if (!WebPPictureImportRGBA(&picture, rgba, width * 4) || !WebPEncode(&config, &picture))
        return 1;
    FILE* out = fopen(argv[6], "wb");
    fwrite(writer.mem, 1, writer.size, out);
    fclose(out);
    WebPPictureFree(&picture);
    WebPMemoryWriterClear(&writer);
    free(rgba);
    return 0;
}
"""


def picture(width, height, alpha, seed):
    """A small picture of gradients and edges, with alpha that ranges from transparent to opaque if `alpha`."""
    image = Image.new("RGBA", (width, height))
    state = seed * 2654435761 % (1 << 32) or 1
    for y in range(height):
        for x in range(width):
            state = (state * 1103515245 + 12345) % (1 << 31)
            noise = state % 17 - 8
            r = max(0, min(255, x * 255 // max(1, width - 1) + noise))
            g = max(0, min(255, y * 255 // max(1, height - 1) - noise))
            b = 220 if (x + y) % 5 == 0 else (x * y * 9) % 256
            a = 255 if not alpha else (0 if (x + 2 * y) % 7 == 0 else min(255, (x + y) * 40))
            image.putpixel((x, y), (r, g, b, a))
    return image


def palette(width, height, colors):
    """A picture of `colors` distinct colors, which a lossless encoder packs as a palette."""
    entries = [(255, 0, 0, 255), (0, 128, 255, 255), (20, 200, 40, 128), (250, 250, 250, 255), (0, 0, 0, 0)]
    while len(entries) < colors:
        n = len(entries)
        entries.append((n * 37 % 256, n * 91 % 256, n * 53 % 256, 255))
    image = Image.new("RGBA", (width, height))
    for y in range(height):
        for x in range(width):
            image.putpixel((x, y), entries[(x // 2 + y * width) % colors])
    return image


def shaped_alpha(width, height, shape):
    """A picture whose alpha runs along x, along y, or as the sum of a curve along each, which libwebp filters
    horizontally, vertically or by gradient."""
    image = Image.new("RGBA", (width, height))
    for y in range(height):
        for x in range(width):
            a = {"horizontal": x * 16, "vertical": y * 16, "gradient": (x * x * x + y * y * y) // 64}[shape]
            image.putpixel((x, y), (x * 15, y * 15, 100, min(255, a)))
    return image


def run(*command):
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def info(path):
    """What webpinfo reads of the file's bitstream."""
    return subprocess.run(["webpinfo", "-bitstream_info", path], check=True, capture_output=True, text=True).stdout


def expect(path, pattern):
    """Fails unless webpinfo's report of the file matches `pattern`."""
    if not re.search(pattern, info(path)):
        sys.exit("%s: webpinfo does not report %r" % (os.path.basename(path), pattern))


def read(path):
    with open(path, "rb") as f:
        return f.read()


def still(directory, name, image, options, holds=()):
    source = os.path.join(directory, name + ".png")
    out = os.path.join(directory, name + ".webp")
    image.save(source)
    run("cwebp", "-quiet", *options, source, "-o", out)
    for pattern in holds:
        expect(out, pattern)
    return read(out)


def encoded(directory, name, image, quality, partitions, holds=()):
    """A lossy file that libwebp's encoder writes with 2^`partitions` token partitions."""
    program = os.path.join(directory, "encode")
    if not os.path.exists(program):
        source = os.path.join(directory, "encode.c")
        with open(source, "w") as f:
            f.write(ENCODER)
        flags = subprocess.run(["pkg-config", "--cflags", "--libs", "libwebp"], check=True, capture_output=True,
                               text=True).stdout.split()
        run("cc", source, "-o", program, *flags)
    raw = os.path.join(directory, name + ".rgba")
    with open(raw, "wb") as f:
        f.write(image.tobytes())
    out = os.path.join(directory, name + ".webp")
    run(program, raw, str(image.width), str(image.height), str(quality), str(partitions), out)
    for pattern in holds:
        expect(out, pattern)
    return read(out)


def animation(directory, name, frames, options):
    command = ["img2webp", "-loop", "2", *options]
    for i, (image, duration, frame_options) in enumerate(frames):
        source = os.path.join(directory, "%s_%d.png" % (name, i))
        image.save(source)
        command += ["-d", str(duration), *frame_options, source]
    out = os.path.join(directory, name + ".webp")
    run(*command, "-o", out)
    return read(out)


def placed(directory, name, frames, background):
    """An animation that webpmux assembles from still frames: each at an offset, with a duration, a disposal (1 to the
    background) and a blending (+b or -b)."""
    command = ["webpmux"]
    for i, (image, options, x, y, duration, dispose, blend) in enumerate(frames):
        source = os.path.join(directory, "%s_%d.png" % (name, i))
        frame = os.path.join(directory, "%s_%d.webp" % (name, i))
        image.save(source)
        run("cwebp", "-quiet", *options, source, "-o", frame)
        command += ["-frame", frame, "+%d+%d+%d+%d%s" % (duration, x, y, dispose, blend)]
    out = os.path.join(directory, name + ".webp")
    run(*command, "-loop", "1", "-bgcolor", background, "-o", out)
    return read(out)


def with_chunks(directory, name, data, chunks):
    path = os.path.join(directory, name + "_plain.webp")
    with open(path, "wb") as f:
        f.write(data)
    for kind, payload in chunks:
        payload_path = os.path.join(directory, name + "_" + kind)
        with open(payload_path, "wb") as f:
            f.write(payload)
        out = os.path.join(directory, name + "_" + kind + ".webp")
        run("webpmux", "-set", kind, payload_path, path, "-o", out)
        path = out
    return read(path)


def decode(data):
    """The size, whether the image has alpha, and each frame's Rgba8 pixels and duration, as libwebp decodes them."""
    image = Image.open(io.BytesIO(data))
    alpha = image.mode == "RGBA"
    frames = []
    count = getattr(image, "n_frames", 1)
    for index in range(count):
        image.seek(index)
        frames.append((image.convert("RGBA").tobytes(), image.info.get("duration", 0) if count > 1 else 0))
    return image.size, alpha, frames


def vectors(directory):
    gradient = picture(9, 7, False, 1)
    alpha = picture(6, 5, True, 2)
    # Lossless: the transforms and color caches that the fastest and the slowest method choose, each size of palette
    # that packs pixels (1, 2, 4 and 8 bits), and near-lossless preprocessing.
    yield "lossless gradient", still(directory, "lossless", picture(5, 4, True, 3), ["-lossless", "-z", "9", "-exact"])
    yield "lossless palette", still(directory, "palette", palette(7, 5, 3), ["-lossless", "-exact"])
    yield "lossless many colors", still(directory, "colors", picture(12, 3, False, 4), ["-lossless", "-m", "0"])
    yield "lossless fastest", still(directory, "fastest", picture(10, 6, True, 9), ["-lossless", "-m", "0", "-q", "0"])
    yield "lossless slowest", still(directory, "slowest", picture(10, 6, True, 10),
                                    ["-lossless", "-m", "6", "-q", "100", "-exact"])
    for colors in (2, 4, 16, 200):
        yield "lossless %d colors" % colors, still(directory, "colors%d" % colors, palette(16, 13, colors),
                                                   ["-lossless", "-exact"])
    yield "lossless near lossless", still(directory, "near", picture(10, 6, False, 11), ["-lossless", "-near_lossless",
                                                                                          "40"])
    # Lossy: filters, segments, spatial noise shaping, and token partitions over pictures of several macroblocks.
    yield "lossy normal filter", still(directory, "lossy", gradient, ["-q", "50", "-f", "80", "-strong"])
    yield "lossy simple filter", still(directory, "simple", gradient,
                                      ["-q", "30", "-f", "60", "-nostrong", "-sharpness", "4", "-segments", "1"],
                                      [r"Simple filter:\s+1"])
    yield "lossy no filter", still(directory, "nofilter", picture(20, 18, False, 12),
                                   ["-q", "60", "-f", "0", "-sns", "0", "-segments", "1"], [r"Use segment:\s+0"])
    yield "lossy segments", still(directory, "segments", picture(40, 36, False, 13),
                                  ["-q", "40", "-segments", "4", "-sns", "100", "-m", "6"], [r"Use segment:\s+1"])
    yield "lossy two partitions", encoded(directory, "partitions2", picture(24, 40, False, 14), 50, 1,
                                          [r"Total partitions:\s+2"])
    yield "lossy eight partitions", encoded(directory, "partitions8", picture(24, 40, False, 15), 70, 3,
                                            [r"Total partitions:\s+8"])
    # Alpha: raw, and compressed under each filter, which libwebp applies to compressed alpha alone, and with its levels
    # reduced.
    yield "lossy alpha compressed", still(directory, "alpha", alpha, ["-q", "70", "-alpha_filter", "best"])
    yield "lossy alpha raw", still(directory, "raw", alpha, ["-q", "70", "-alpha_method", "0", "-alpha_filter",
                                                             "none"], [r"Compression:\s+0"])
    for shape in ("horizontal", "vertical", "gradient"):
        # A gradient wins over the other filters only over more texels.
        size = 32 if shape == "gradient" else 16
        yield "lossy alpha %s filter" % shape, still(directory, "alpha" + shape, shaped_alpha(size, size, shape),
                                                     ["-q", "60", "-alpha_filter", "best"],
                                                     [r"Filter:\s+%s" % shape.capitalize()])
    yield "lossy alpha levels", still(directory, "levels", alpha, ["-q", "70", "-alpha_q", "40"],
                                      [r"Pre-processing:\s+1"])
    # Animations: lossy, lossless and mixed frames that the encoder makes key frames of; and frames at offsets that are
    # disposed to the background, and blend or not.
    frames = [(picture(4, 4, True, 5), 80, ["-lossless"]), (picture(4, 4, False, 6), 120, ["-lossy", "-q", "60"]),
              (picture(4, 4, True, 7), 40, ["-lossless"])]
    yield "animation", animation(directory, "animation", frames, ["-mixed", "-kmin", "1", "-kmax", "2"])
    yield "animation placed", placed(directory, "placed", [
        (picture(8, 6, True, 16), ["-lossless", "-exact"], 0, 0, 50, 0, "-b"),
        (picture(4, 4, True, 17), ["-lossless", "-exact"], 2, 2, 60, 1, "+b"),
        (picture(4, 2, True, 18), ["-q", "70"], 4, 4, 70, 0, "-b"),
    ], "255,32,64,128")
    plain = still(directory, "extended", picture(3, 2, False, 8), ["-lossless"])
    exif = bytes([0x49, 0x49, 42, 0, 8, 0, 0, 0, 1, 0, 0x12, 0x01, 3, 0, 1, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0])
    yield "extended metadata", with_chunks(directory, "extended", plain,
                                           [("icc", b"not an ICC profile"), ("exif", exif), ("xmp", b"<x/>")])


def array(name, data, kind="uint8_t"):
    if kind == "uint32_t":
        return "inline constexpr uint32_t %s[] = {%s};\n" % (name, ", ".join(str(d) for d in data))
    rows = []
    for at in range(0, len(data), 15):
        rows.append("    " + ", ".join("0x%02X" % b for b in data[at:at + 15]) + ",")
    return "inline constexpr uint8_t %s[] = {\n%s\n};\n" % (name, "\n".join(rows))


def identifier(name):
    return "k" + "".join(word.capitalize() for word in name.split())


HEADER = """// The WebP test vectors: small files of each feature, which gen_webp_vectors.py had libwebp's tools write, with the
// CRC-32 of the Rgba8 pixels that libwebp decodes each frame to. Generated by lib/webp/tests/gen_webp_vectors.py. Do
// not edit.

#pragma once

#include "pr/base.h"
#include "pr/span.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

"""


def main():
    if features.version("webp") != VERSION:
        sys.exit("Pillow's libwebp is %s, not %s" % (features.version("webp"), VERSION))
    library = subprocess.run(["pkg-config", "--modversion", "libwebp"], capture_output=True, text=True).stdout.strip()
    if library != VERSION:
        sys.exit("pkg-config's libwebp is %s, not %s" % (library, VERSION))
    out = [HEADER]
    table = []
    with tempfile.TemporaryDirectory() as directory:
        for name, data in vectors(directory):
            (width, height), alpha, frames = decode(data)
            base = identifier(name)
            out.append("// The file \"%s\", the durations of its frames, and the CRC-32 of each frame's pixels.\n" % name)
            out.append(array(base + "Bytes", data))
            out.append(array(base + "Durations", [d for _, d in frames], "uint32_t"))
            out.append("inline constexpr uint32_t %sFrames[] = {%s};\n\n" %
                       (base, ", ".join("0x%08X" % zlib.crc32(pixels) for pixels, _ in frames)))
            table.append('        {"%s", %sBytes, %d, %d, %s, %sDurations, %sFrames},' %
                         (name, base, width, height, "true" if alpha else "false", base, base))
    out.append("""// One reference file and what libwebp decodes it to: its size, each frame's duration, and the CRC-32 of each frame's
// Rgba8 pixels (prCrc32Update from zero).
struct Vector {
    const char* name;
    Span<const uint8_t> bytes;
    uint32_t width;
    uint32_t height;
    bool alpha;
    Span<const uint32_t> durations;
    Span<const uint32_t> frames;
};

// Every vector.
inline Span<const Vector> vectors() {
    static const Vector all[] = {
%s
    };
    return Span(all).asConst();
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
""" % "\n".join(table))
    with open(OUT, "w") as f:
        f.write("".join(out))


if __name__ == "__main__":
    main()
