#!/usr/bin/env python3
"""Generates lib/gpu's formats from the list below: their enumeration, PrGpuFormat (pr/gpu_format.h), and the table of
each format's block, family, sRGB and plain forms, the format that a swizzled format stores its texels in, and what it
holds (lib/gpu/src/gpu_formats.h). The list's order is the enumeration's, whose values never change: a format joins the
list at its end."""

import os
import textwrap

from tools.gen.gen_common import ROOT, banner, namespaced, write
from tools.style.source import LINE_LIMIT

OUT = os.path.join(ROOT, "lib", "gpu", "src", "gpu_formats.h")
ENUM_OUT = os.path.join(ROOT, "lib", "gpu", "include", "pr", "gpu_format.h")

# The formats, each with its block's width, height and bytes and its family. `plain` names the format whose Srgb form a
# format is, `stored` the format that a swizzled format samples, under `swizzle`. `note` is the comment beside it in the
# enumeration, and `groups` the comments, a list of paragraphs, that open a group before it.
FORMATS = []
GROUP = []


def group(*paragraphs):
    """Opens a group of the enumeration before the next format, under `paragraphs`."""
    GROUP.extend(paragraphs)


def fmt(name, size, family="Plain", width=1, height=1, plain=None, stored=None, swizzle="None", depth=False, note=None,
        planes=None):
    FORMATS.append(dict(name=name, width=width, height=height, bytes=size, family=family, plain=plain, stored=stored,
                        swizzle=swizzle, depth=depth, srgb=None, note=note, groups=list(GROUP), planes=planes))
    GROUP.clear()


def swizzled(base, size, family="Plain", width=1, height=1):
    """The four swizzled formats of a format of one channel."""
    for swizzle in ("Alpha", "Luminance", "Intensity", "Mask"):
        fmt(base + swizzle, size, family, width, height, stored=base, swizzle=swizzle)


fmt("None", 0, width=0, height=0)

group("8 bits a channel")
fmt("R8", 1)
fmt("R8Snorm", 1)
fmt("R8Uint", 1)
fmt("R8Sint", 1)
fmt("R8Srgb", 1, plain="R8")
swizzled("R8", 1)
fmt("Rg8", 2)
fmt("Rg8Snorm", 2)
fmt("Rg8Uint", 2)
fmt("Rg8Sint", 2)
fmt("Rg8Srgb", 2, plain="Rg8")
fmt("Rg8LuminanceAlpha", 2, stored="Rg8", swizzle="LuminanceAlpha")
fmt("Rgba8", 4)
fmt("Rgba8Snorm", 4)
fmt("Rgba8Uint", 4)
fmt("Rgba8Sint", 4)
fmt("Rgba8Srgb", 4, plain="Rgba8")
fmt("Bgra8", 4)
fmt("Bgra8Srgb", 4, plain="Bgra8")

group("16 bits a channel")
fmt("R16", 2)
fmt("R16Snorm", 2)
fmt("R16Uint", 2)
fmt("R16Sint", 2)
fmt("R16F", 2)
swizzled("R16", 2)
swizzled("R16F", 2)
fmt("Rg16", 4)
fmt("Rg16Snorm", 4)
fmt("Rg16Uint", 4)
fmt("Rg16Sint", 4)
fmt("Rg16F", 4)
fmt("Rg16LuminanceAlpha", 4, stored="Rg16", swizzle="LuminanceAlpha")
fmt("Rg16FLuminanceAlpha", 4, stored="Rg16F", swizzle="LuminanceAlpha")
fmt("Rgba16", 8)
fmt("Rgba16Snorm", 8)
fmt("Rgba16Uint", 8)
fmt("Rgba16Sint", 8)
fmt("Rgba16F", 8)

group("32 bits a channel")
fmt("R32Uint", 4)
fmt("R32Sint", 4)
fmt("R32F", 4)
swizzled("R32F", 4)
fmt("Rg32Uint", 8)
fmt("Rg32Sint", 8)
fmt("Rg32F", 8)
fmt("Rg32FLuminanceAlpha", 8, stored="Rg32F", swizzle="LuminanceAlpha")
fmt("Rgba32Uint", 16)
fmt("Rgba32Sint", 16)
fmt("Rgba32F", 16)

group("Packed into 16 or 32 bits")
fmt("B5G6R5", 2)
fmt("Bgr5A1", 2)
fmt("Bgra4", 2)
fmt("Rgb10A2", 4)
fmt("Rgb10A2Uint", 4)
fmt("Bgr10A2", 4)
fmt("Rg11B10F", 4)
fmt("Rgb9E5F", 4, note="RGB of 9 bits each that share an exponent of 5")

group("Depth and stencil")
fmt("D16", 2, depth=True)
fmt("D24S8", 4, depth=True)
fmt("D32F", 4, depth=True)
fmt("D32FS8", 8, depth=True)
fmt("S8", 1, depth=True)

group("Block-compressed formats, which a device samples and does nothing else with. Their texels are stored as rows of "
      "blocks from the first row of texels, and a level whose extent is not a multiple of the block's has whole blocks "
      "that reach past it.",
      "BC, with PrGpuFeatureFlag_TextureCompressionBc: blocks of 4 by 4 texels.")
for name, size, note in (("Bc1", 8, "RGB with one bit of alpha, in 8 bytes"),
                         ("Bc2", 16, "RGB as Bc1, and four bits of alpha a texel"),
                         ("Bc3", 16, "RGB as Bc1, and alpha as Bc4")):
    fmt(name, size, "Bc", 4, 4, note=note)
    fmt(name + "Srgb", size, "Bc", 4, 4, plain=name)
fmt("Bc4", 8, "Bc", 4, 4, note="one channel, in 8 bytes")
fmt("Bc4Snorm", 8, "Bc", 4, 4)
swizzled("Bc4", 8, "Bc", 4, 4)
fmt("Bc5", 16, "Bc", 4, 4, note="two channels, each as Bc4")
fmt("Bc5Snorm", 16, "Bc", 4, 4)
fmt("Bc5LuminanceAlpha", 16, "Bc", 4, 4, stored="Bc5", swizzle="LuminanceAlpha")
fmt("Bc6HUfloat", 16, "Bc", 4, 4, note="RGB of half floats, without a sign")
fmt("Bc6HSfloat", 16, "Bc", 4, 4, note="and with one")
fmt("Bc7", 16, "Bc", 4, 4, note="RGBA")
fmt("Bc7Srgb", 16, "Bc", 4, 4, plain="Bc7")

group("ETC2 and EAC, with PrGpuFeatureFlag_TextureCompressionEtc2: blocks of 4 by 4 texels.")
for name, size, note in (("Etc2Rgb8", 8, "RGB, in 8 bytes. ETC1's blocks are blocks of it"),
                         ("Etc2Rgb8A1", 8, "RGB with one bit of alpha, in 8 bytes"),
                         ("Etc2Rgba8", 16, "RGB as Etc2Rgb8 after alpha as EAC, of 8 bits")):
    fmt(name, size, "Etc2", 4, 4, note=note)
    fmt(name + "Srgb", size, "Etc2", 4, 4, plain=name)
fmt("EacR11", 8, "Etc2", 4, 4, note="one channel of 11 bits, in 8 bytes")
fmt("EacR11Snorm", 8, "Etc2", 4, 4)
swizzled("EacR11", 8, "Etc2", 4, 4)
fmt("EacRg11", 16, "Etc2", 4, 4, note="two channels, each as EacR11")
fmt("EacRg11Snorm", 16, "Etc2", 4, 4)
fmt("EacRg11LuminanceAlpha", 16, "Etc2", 4, 4, stored="EacRg11", swizzle="LuminanceAlpha")

group("ASTC, in 16 bytes a block, by the texels of a block: three formats of each, in the order Unorm, Srgb and Hdr. "
      "Unorm and Srgb read blocks of the LDR profile, with PrGpuFeatureFlag_TextureCompressionAstc. Hdr reads blocks of "
      "either profile as floats, with PrGpuFeatureFlag_TextureCompressionAstcHdr.")
for width, height in ((4, 4), (5, 4), (5, 5), (6, 5), (6, 6), (8, 5), (8, 6), (8, 8), (10, 5), (10, 6), (10, 8),
                      (10, 10), (12, 10), (12, 12)):
    name = "Astc%dx%d" % (width, height)
    fmt(name, 16, "Astc", width, height)
    fmt(name + "Srgb", 16, "Astc", width, height, plain=name)
    fmt(name + "Hdr", 16, "AstcHdr", width, height)

group("Planar formats of Y'CbCr, named as their channels sample: G is luma, and B and R are Cb and Cr. A 4:2:0 texture "
      "has a plane of luma, and planes of chroma at half its width and height, rounded up: one of Cb and Cr "
      "interleaved (biplanar), or one of Cb and one of Cr (triplanar). Shaders read the texture only through the "
      "textures of its planes (prGpuTexturePlane), each in the format of its plane (prGpuFormatPlane), and uploads "
      "write a plane (PrGpuTextureRegion::plane). A block is two by two texels, whose luma and chroma samples are its "
      "bytes. A texture of a planar format is 2D, of one level and one sample, and only sampled.")
fmt("Gbr8Biplanar420", 6, "Planar", 2, 2, planes=("R8", "Rg8"), note="planes of R8 and Rg8")
fmt("Gbr10Biplanar420", 12, "Planar", 2, 2, planes=("R16", "Rg16"),
    note="planes of R16 and Rg16, each 10-bit value in the high bits of 16")
fmt("Gbr16Biplanar420", 12, "Planar", 2, 2, planes=("R16", "Rg16"), note="planes of R16 and Rg16")
fmt("Gbr8Triplanar420", 6, "Planar", 2, 2, planes=("R8", "R8", "R8"), note="planes of R8, R8 and R8")

# The formats that every device that renders to them also filters linearly (prGpuFormatFilters).
FILTERS = {"R8", "R8Snorm", "R8Srgb", "Rg8", "Rg8Snorm", "Rg8Srgb", "Rgba8", "Rgba8Snorm", "Rgba8Srgb", "Bgra8",
           "Bgra8Srgb", "R16F", "Rg16F", "Rgba16F", "B5G6R5", "Bgr5A1", "Bgra4", "Rgb10A2", "Bgr10A2", "Rg11B10F",
           "Rgb9E5F"}


def check():
    """Fills in each format's Srgb form, and checks the list against itself."""
    names = [f["name"] for f in FORMATS]
    assert len(names) == len(set(names)) and len(names) <= 256
    by_name = {f["name"]: f for f in FORMATS}
    for f in FORMATS:
        if f["plain"]:
            by_name[f["plain"]]["srgb"] = f["name"]
        assert f["stored"] is None or f["stored"] in by_name, f["name"]
        assert (f["planes"] is not None) == (f["family"] == "Planar"), f["name"]
        assert f["planes"] is None or all(plane in by_name for plane in f["planes"]), f["name"]
    assert FILTERS <= set(names)


def record(f):
    other = lambda name: "PrGpuFormat_" + (name or "None")
    flags = [flag for flag, on in (("kGpuFormatDepthStencil", f["depth"]), ("kGpuFormatFilters", f["name"] in FILTERS))
             if on]
    planes = tuple(f["planes"] or ()) + (None,) * (3 - len(f["planes"] or ()))
    return "    {PrGpuFormat_%s, {%d, %d, %d}, PrGpuFormatFamily_%s, %s, %s, %s, PrGpuSwizzle_%s, %s, {%s, %s, %s}}," % (
        f["name"], f["width"], f["height"], f["bytes"], f["family"], other(f["srgb"]), other(f["plain"]),
        other(f["stored"]), f["swizzle"], " | ".join(flags) or "0", *(other(plane) for plane in planes))


# The enumeration's documentation.
ENUM_DOC = """\
// The formats of texels. A format's components are named from the lowest address or the lowest bits, as Metal and
// Direct3D name them. An unsuffixed format holds unsigned normalized values, Snorm signed normalized ones, Uint and
// Sint integers, and F floats. A Srgb format converts from sRGB's encoding to linear values where a shader reads it,
// and back where a pass writes or blends it. Every other color format holds what a shader writes unchanged, so blending
// acts on the values as written.
//
// A swizzled format, named for its PrGpuSwizzle after the format that it stores its texels in, is that format sampled
// with its channels placed otherwise. It is only sampled, and only on a device with PrGpuFeatureFlag_TextureSwizzle.
//
// The values are fixed, since records of textures store them (PrGpuTextureRecord): a format is added at the end of the
// enumeration, never between two. A device that has no format of the set refuses it (prGpuDeviceSupportsFormat).
"""


def enumerator(f):
    """Returns the lines of `f` in the enumeration: the comments of the groups that it opens, then its own."""
    lines = []
    for paragraph in f["groups"]:
        lines += ["\n"] + ["    // %s\n" % line for line in textwrap.wrap(paragraph, LINE_LIMIT - len("    // "))]
    entry = "PrGpuFormat_%s," % f["name"]
    if f["note"]:
        entry = "%-27s // %s" % (entry, f["note"])
    return lines + ["    %s\n" % entry]


def enum_header():
    entries = "".join(line for f in FORMATS for line in enumerator(f))
    return [banner(__file__), "\n// The formats of lib/gpu (pr/gpu.h).\n\n#pragma once\n\n#include \"pr/base.h\"\n\n",
            "PR_ASSUME_NONNULL_BEGIN\n\n", ENUM_DOC, "enum {\n", entries,
            "\n    PrGpuFormat_Count,\n};\ntypedef uint8_t PrGpuFormat;\n\nPR_ASSUME_NONNULL_END\n"]


def main():
    check()
    write(ENUM_OUT, enum_header())
    body = ["""
// What a format is, apart from what a device does with it.
constexpr uint8_t kGpuFormatDepthStencil = 1u << 0;    // holds depth, stencil or both
constexpr uint8_t kGpuFormatFilters = 1u << 1;         // every device that renders to it filters it linearly

// A format's properties.
struct GpuFormatInfo {
    PrGpuFormat format;         // the record's own format, which is its index
    PrGpuFormatBlock block;
    PrGpuFormatFamily family;
    PrGpuFormat srgb;           // its Srgb form, or none if it has none
    PrGpuFormat plain;          // the plain form of a Srgb format, or none for any other
    PrGpuFormat stored;         // the format whose texels a swizzled format samples, or none for any other
    PrGpuSwizzle swizzle;
    uint8_t flags;
    PrGpuFormat planes[3];      // a planar format's planes: luma, then chroma at half its width and height
};

// Each format's properties, by PrGpuFormat.
constexpr GpuFormatInfo kGpuFormats[PrGpuFormat_Count] = {
""" + "\n".join(record(f) for f in FORMATS) + """
};

// Returns true if every record of kGpuFormats is at the index of its format.
constexpr bool gpuFormatsInOrder() {
    for (uint32_t i = 0; i < PrGpuFormat_Count; ++i) {
        if (kGpuFormats[i].format != i)
            return false;
    }
    return true;
}
static_assert(gpuFormatsInOrder(), "kGpuFormats lists the formats in the order of PrGpuFormat");
"""]
    header = namespaced([banner(__file__), "\n// The properties of lib/gpu's formats, by PrGpuFormat.\n",
                         '\n#pragma once\n\n#include "pr/base.h"\n#include "pr/gpu.h"\n'], body)
    write(OUT, header)


if __name__ == "__main__":
    main()
