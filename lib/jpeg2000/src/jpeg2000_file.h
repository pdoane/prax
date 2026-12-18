// JPEG 2000's file formats: the boxes of a JP2 file (T.800, Annex I), and of a JPX file (T.801, Annex M) as a JP2
// reader reads it, which give the codestream, the color space, the palette, the mapping of components to channels and
// the channels' roles, and the resolution.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/jpeg2000.h"
#include "pr/raw_array.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The bytes of a JP2 file's signature box.
constexpr uint8_t kJpeg2000FileSignature[12] = {0, 0, 0, 12, 'j', 'P', ' ', ' ', 0x0D, 0x0A, 0x87, 0x0A};

// The roles of a channel (T.800, Table I.15).
enum {
    Jpeg2000ChannelRole_Color,
    Jpeg2000ChannelRole_Opacity,
    Jpeg2000ChannelRole_Premultiplied,
    Jpeg2000ChannelRole_Unspecified = 0xFFFF,
};
typedef uint16_t Jpeg2000ChannelRole;

// A channel of the file's component mapping (cmap, T.800, I.5.3.5): the component that it is, or that indexes the
// palette's column `column`.
struct Jpeg2000ChannelMapping {
    uint16_t component;
    int16_t column;             // -1 for the component itself
};

// A channel's definition (cdef, T.800, I.5.3.6): its role, and the color that it is of, or 0 for the whole image.
struct Jpeg2000ChannelDefinition {
    uint16_t channel;
    Jpeg2000ChannelRole role;
    uint16_t association;
};

// A palette (pclr, T.800, I.5.3.4): `entries` rows of a value for each of its columns.
struct Jpeg2000Palette {
    uint32_t entries;
    uint32_t columns;
    uint8_t precision[256];
    bool isSigned[256];
    RawArray<int32_t> values;   // by entry, then column
};

// What a file's boxes say of its image.
struct Jpeg2000File {
    PrByteView codestream;
    PrUVec2 extent;             // the image header's extent, which the codestream's image area must match
    uint32_t componentCount;    // the image header's number of components, or zero without a header
    PrJpeg2000Color color;
    uint32_t enumeratedSpace;
    PrByteView profile;
    Jpeg2000Palette palette;
    RawArray<Jpeg2000ChannelMapping> mapping;        // empty if the file has none
    RawArray<Jpeg2000ChannelDefinition> definitions; // empty if the file has none
    PrVec2 pixelsPerMeter;
};

// Reads the file in `bytes`, which begin with the signature box. Returns InvalidData for boxes that break the format,
// and NotSupported for a file whose codestream is not in a contiguous codestream box.
PrStatus jpeg2000FileRead(PrByteView bytes, Jpeg2000File* out);

// Frees what the file holds.
void jpeg2000FileReset(Jpeg2000File& file);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
