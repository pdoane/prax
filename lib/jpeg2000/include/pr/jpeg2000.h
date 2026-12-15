// JPEG 2000 (ITU-T T.800 | ISO/IEC 15444-1): images coded with wavelets, as a codestream alone or in a JP2 file (T.800,
// Annex I), or a JPX file (T.801) whose features a JP2 reader can read. A codestream's tiles, tile-parts, precincts,
// progression orders and code-block styles decode, with either wavelet, quantization, region of interest and either
// component transform. A file's boxes give the image's channels: a palette, the mapping of components to channels, and
// the channels' roles, such as opacity, and the color space, by name or by an ICC profile.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/status.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The bytes that tell a codestream or a file: a codestream's first two markers, or a file's signature box.
enum { kPrJpeg2000SignatureBytes = 12 };

// Returns true if `bytes` begin a JPEG 2000 codestream or a JP2 or JPX file.
bool prJpeg2000HasSignature(PrByteView bytes);

// The largest amounts of resources that a decode may use. Each is a hard limit.
typedef struct PrJpeg2000Limits {
    uint64_t pixels;        // of the image, and of each component
    uint64_t workingBytes;  // the total bytes of the structures and samples that a decoder holds at once
    uint64_t work;          // the samples of code-blocks that a read decodes, each bit-plane counted
} PrJpeg2000Limits;

// Returns the default limits, which bound the resources that an image can reasonably use.
PrJpeg2000Limits prJpeg2000LimitsDefault(void);

// The color space of an image's color channels.
enum {
    PrJpeg2000Color_Unknown,    // a codestream alone, or a file that names a space that is not one of these
    PrJpeg2000Color_Srgb,
    PrJpeg2000Color_Gray,
    PrJpeg2000Color_Sycc,       // sRGB's YCbCr, which a read converts to sRGB
    PrJpeg2000Color_Cmyk,
    PrJpeg2000Color_Icc,        // the space of the ICC profile, `profile`
};
typedef uint8_t PrJpeg2000Color;

// What an alpha channel holds.
enum {
    PrJpeg2000Alpha_None,
    PrJpeg2000Alpha_Straight,
    PrJpeg2000Alpha_Premultiplied,
};
typedef uint8_t PrJpeg2000Alpha;

// A component of the codestream: its extent at full resolution, the distance between its samples on the image's grid,
// and its samples' bits and sign.
typedef struct PrJpeg2000Component {
    PrUVec2 extent;
    PrUVec2 subsampling;
    uint8_t precision;      // 1 to 38
    bool isSigned;
} PrJpeg2000Component;

// What a decoder knows of an image once its headers are read.
typedef struct PrJpeg2000Info {
    PrUVec2 extent;                         // the image area at full resolution
    const PrJpeg2000Component* components;
    uint32_t componentCount;

    // The channels that a read writes: of a file, the color channels in the order of the color space, then the alpha
    // channel if there is one; of a codestream alone, which says nothing of its components' roles, each component as a
    // color channel. Each sample holds `channelPrecision` bits, unsigned: a signed component's sample is offset by half
    // its range, and one of more than 16 bits loses its low bits.
    uint32_t channelCount;
    uint32_t colorChannels;
    const uint8_t* channelPrecision;
    PrJpeg2000Alpha alpha;
    PrJpeg2000Color color;
    uint32_t enumeratedSpace;               // the file's EnumCS (T.800, I.5.3.3; T.801, M.11.7.2), or 0
    PrByteView profile;                     // the ICC profile, if `color` is Icc
    PrVec2 pixelsPerMeter;                  // the resolution that the file gives, or zero
    uint32_t reductionCount;                // the reductions that a read may take: the fewest of any tile's levels
    bool isFile;                            // the image is a JP2 or JPX file, not a codestream alone
} PrJpeg2000Info;

// A JPEG 2000 image. One thread uses a decoder at a time.
typedef struct PrJpeg2000Decoder PrJpeg2000Decoder;

// Opens the codestream or file in `bytes`, within `limits`, or the defaults if they are null, and reads its headers.
// The bytes must stay valid until the decoder is destroyed. Returns NotSupported for bytes that are neither, or for a
// codestream of a feature that the decoder lacks, such as the extensions of T.801's codestream, InvalidData for headers
// that break the format, Truncated for bytes that end within them, and Limit for an image past the limits.
PrStatus prJpeg2000DecoderCreate(PrByteView bytes, const PrJpeg2000Limits* PR_NULLABLE limits,
    PrJpeg2000Decoder* PR_NULLABLE* PR_NONNULL out);

// Frees the decoder.
void prJpeg2000DecoderDestroy(PrJpeg2000Decoder* PR_NULLABLE decoder);

// Returns what the decoder knows of the image.
const PrJpeg2000Info* prJpeg2000DecoderInfo(const PrJpeg2000Decoder* decoder);

// Returns the extent of the image at `reduction`, which halves it that many times, as the codestream's resolution
// levels do: each side rounded up from where the image's area begins on the reference grid.
PrUVec2 prJpeg2000DecoderExtent(const PrJpeg2000Decoder* decoder, uint32_t reduction);

// Returns the extent of component `index` at `reduction`.
PrUVec2 prJpeg2000DecoderComponentExtent(const PrJpeg2000Decoder* decoder, uint32_t index, uint32_t reduction);

// Decodes the image at `reduction`, at most the info's reductionCount, and writes its channels, the info's channelCount
// samples to a pixel, each row `stride` samples after the one before, at the extent of prJpeg2000DecoderExtent. A
// component of fewer samples than the image repeats them. Returns InvalidData for a codestream that breaks the format
// after its headers, and Truncated for one that ends early: the image holds what decoded, and the samples of
// code-blocks that did not are the middle of their range. Returns Limit past the limits.
PrStatus prJpeg2000DecoderRead(PrJpeg2000Decoder* decoder, uint32_t reduction, uint16_t* samples, size_t stride);

// Decodes the image at `reduction` as prJpeg2000DecoderRead does, and writes each component's samples as the codestream
// gives them, signed or not, to `planes[i]`, each row `strides[i]` samples after the one before, at the extent of
// prJpeg2000DecoderComponentExtent: before a palette maps them, and before a read converts sYCC.
PrStatus prJpeg2000DecoderReadComponents(PrJpeg2000Decoder* decoder, uint32_t reduction,
    int32_t* PR_NONNULL const* PR_NONNULL planes, const size_t* strides);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
