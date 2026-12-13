// AV1 (the AV1 Bitstream & Decoding Process Specification): the pictures that a bitstream codes, decoded one temporal
// unit at a time, as a still image such as AVIF's codes them. A temporal unit decodes on its own: its frames predict
// only from the frames before them in it, as the layers of a still image do.
//
// A decoder is used by one thread at a time.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/status.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Configurations

// The configuration of an AV1 bitstream that a container carries beside it (AV1 Codec ISO Media File Format Binding,
// 2.3.3): the AV1CodecConfigurationRecord of an av1C box.
typedef struct PrAv1Config {
    uint8_t profile;                    // seq_profile
    uint8_t level;                      // seq_level_idx of the first operating point
    uint8_t tier;                       // seq_tier of the first operating point
    uint8_t bitDepth;                   // 8, 10 or 12
    bool monochrome;
    PrUVec2 subsampling;                // the shifts of the luma extent that give the chroma extent: 0 or 1
    uint8_t chromaSamplePosition;
    uint8_t initialPresentationDelay;   // in frames, or zero if the record does not give it
    PrByteView obus;                    // the configuration OBUs that follow the record, such as its sequence header
} PrAv1Config;

// Reads `payload`, an av1C box's. Returns false if it is not a version 1 record.
bool prAv1ConfigRead(PrByteView payload, PrAv1Config* out);

// ---------------------------------------------------------------------------------------------------------------------
// Sequences

// The color of the pictures of a sequence, as its sequence header's color config gives it (AV1 6.4.2): the code points
// of Rec. ITU-T H.273.
typedef struct PrAv1Color {
    uint8_t primaries;
    uint8_t transfer;
    uint8_t matrix;
    bool fullRange;
} PrAv1Color;

// What a sequence header (AV1 5.5, 6.4) says of the pictures of its coded video sequence.
typedef struct PrAv1Sequence {
    uint8_t profile;                    // seq_profile
    uint8_t bitDepth;                   // 8, 10 or 12
    bool monochrome;
    PrUVec2 subsampling;                // the shifts of the luma extent that give the chroma extent: 0 or 1
    uint8_t chromaSamplePosition;
    PrAv1Color color;
    uint32_t operatingPointCount;
    PrUVec2 maxExtent;                  // of its largest frame: max_frame_width_minus_1 + 1 by its height

    // The most bytes that a decoder holds to decode one of its frames, whatever it decoded before.
    uint64_t workingBytes;
} PrAv1Sequence;

// Reads the first sequence header of `config`, or else of `obus`, which are the OBUs that prAv1DecoderDecode takes.
// Returns NotFound if neither holds one, InvalidData for OBUs or a sequence header that break the specification, and
// Truncated for an OBU that its bytes end inside.
PrStatus prAv1SequenceRead(PrByteView config, PrByteView obus, PrAv1Sequence* out);

// ---------------------------------------------------------------------------------------------------------------------
// Pictures

// The largest amounts of resources that a decode may use. Each is a hard limit.
typedef struct PrAv1Limits {
    uint64_t pixels;                    // of the frame, at its coded and its upscaled extents
    uint64_t workingBytes;              // the total bytes that the decoder holds
} PrAv1Limits;

// Returns the default limits, which bound the resources that the images of a page can reasonably use.
PrAv1Limits prAv1LimitsDefault(void);

// A plane of a picture: its samples, each of the picture's sample size, in rows of `stride` bytes.
typedef struct PrAv1Plane {
    const uint8_t* PR_NULLABLE bytes;
    size_t stride;                      // in bytes
    PrUVec2 extent;
} PrAv1Plane;

// A decoded picture: the frame after its loop filter, CDEF, upscaling, loop restoration and film grain, in planes Y,
// then U and V unless it is monochrome.
typedef struct PrAv1Picture {
    PrUVec2 extent;                     // of the luma plane: the frame's upscaled width and its height
    PrUVec2 renderExtent;               // the extent that the frame asks to be shown at
    uint8_t bitDepth;
    bool monochrome;
    PrUVec2 subsampling;
    uint8_t chromaSamplePosition;
    PrAv1Color color;
    uint8_t spatialId;                  // the spatial layer of the frame (AV1 6.2.3, spatial_id)

    // The size of a sample: one byte at a bit depth of 8, and a uint16_t, in the host's byte order, at 10 and 12.
    uint8_t sampleBytes;
    PrAv1Plane planes[3];
} PrAv1Picture;

// A decoder of AV1 pictures. It keeps its storage from one picture to the next, and holds no more than the storage of
// the picture that it decodes: a picture that needs less, or other storage, gives back what it does not need.
typedef struct PrAv1Decoder PrAv1Decoder;

// Creates a decoder within `limits`, or the defaults if null.
PrAv1Decoder* prAv1DecoderCreate(const PrAv1Limits* PR_NULLABLE limits);

// Frees the decoder.
void prAv1DecoderDestroy(PrAv1Decoder* PR_NULLABLE decoder);

// Decodes the first frame that `obus` shows, a temporal unit of OBUs in the low overhead bitstream format (AV1 5.2), of
// the operating point `operatingPoint` (AV1 6.4.1). `config` holds the configuration OBUs that the container carries
// beside the bitstream, such as an av1C's, which come before the temporal unit, or is empty. One of the two holds the
// sequence header. The last OBU of either may omit its size, and then extends to the end of its bytes. Writes the
// picture to `*out`, whose planes are valid until the next decode. Returns NotSupported for a frame that predicts from
// a frame of an earlier temporal unit, InvalidData for a bitstream that breaks the specification or an operating point
// that its sequence header does not have, Truncated for one that ends before its frame does, and Limit past the limits.
PrStatus prAv1DecoderDecode(PrAv1Decoder* decoder, PrByteView config, PrByteView obus, uint32_t operatingPoint,
    PrAv1Picture* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
