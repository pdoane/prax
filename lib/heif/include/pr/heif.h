// The High Efficiency Image File Format (ISO/IEC 23008-12), and the profile of it that MIAF specifies (ISO/IEC
// 23000-22): the images of a file, their properties and the images derived from them, and the image sequence of a
// movie. It is the container of HEIC and AVIF, and expresses them in its own terms. Decoding the coded images is the
// work of their codecs.
//
// A HEIF is immutable once created, and any thread may read it.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/isobmff.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The largest amount of memory that a HEIF may hold, as PrIsobmffLimits bounds a meta and a movie.
typedef struct PrHeifLimits {
    uint64_t workingBytes;
} PrHeifLimits;

// Returns the default limits, which bound the memory that a page's images can reasonably use.
PrHeifLimits prHeifLimitsDefault(void);

// The index of an image of a HEIF that is absent.
PR_CONSTANT uint32_t kPrHeifImageNone = 0xffffffffu;

// The color of an image (ISO/IEC 23008-12, 6.5.5): the code points of Rec. ITU-T H.273, and an ICC profile. An image
// may have both, and either.
typedef struct PrHeifColor {
    bool hasCodePoints;
    uint16_t primaries;
    uint16_t transfer;
    uint16_t matrix;
    bool fullRange;
    PrByteView profile;             // the ICC profile, or empty
} PrHeifColor;

// The light levels of the content of an HDR image (ISO/IEC 23008-12, 6.5.33, as CTA-861.3 gives them), in candelas per
// square meter.
typedef struct PrHeifLightLevel {
    uint16_t maxContent;
    uint16_t maxFrameAverage;
} PrHeifLightLevel;

// The color volume of the display that an HDR image was mastered on (ISO/IEC 23008-12, 6.5.34, as SMPTE ST 2086 gives
// it): the chromaticities of its primaries, red, green and blue, and of its white point, in units of 0.00002, and its
// luminance, in units of 0.0001 candelas per square meter.
typedef struct PrHeifMasteringDisplay {
    PrUVec2 primaries[3];
    PrUVec2 white;
    uint32_t maxLuminance;
    uint32_t minLuminance;
} PrHeifMasteringDisplay;

// The kinds of transform of an image (ISO/IEC 23008-12, 6.5.10 to 6.5.12).
enum {
    PrHeifTransformKind_Crop,       // to its clean aperture
    PrHeifTransformKind_Rotate,     // counterclockwise by quarter turns
    PrHeifTransformKind_Mirror,     // about a vertical axis, which reverses its columns, or a horizontal one
};
typedef uint8_t PrHeifTransformKind;

// A transform of an image, which applies to the image that the transforms before it make.
typedef struct PrHeifTransform {
    PrHeifTransformKind kind;
    uint8_t quarterTurns;           // of a rotation: 1, 2 or 3
    bool horizontalAxis;            // of a mirror: true to reverse the rows, and false to reverse the columns
    PrIVec2 cropOrigin;             // of a crop: the clean aperture, in pixels of the image that it crops
    PrUVec2 cropExtent;
} PrHeifTransform;

// The most transforms of an image, as MIAF limits them: a crop, a rotation and a mirror.
enum { kPrHeifImageMaxTransforms = 3 };

// The kinds of image that an auxiliary image is (ISO/IEC 23008-12, 6.5.8).
enum {
    PrHeifAuxiliary_None,           // a master image
    PrHeifAuxiliary_Alpha,
    PrHeifAuxiliary_Depth,
    PrHeifAuxiliary_Other,
};
typedef uint8_t PrHeifAuxiliary;

// An image of a HEIF: a coded image, or an image derived from others. The views are of the HEIF's bytes.
typedef struct PrHeifImage {
    uint32_t item;                  // its item's ID
    uint32_t type;                  // its item type: a codec's, such as av01 or hvc1, or a derivation, such as grid
    bool hidden;                    // not meant to be shown on its own, as a tile is
    PrUVec2 extent;                 // of its reconstructed image, before its transforms, or zero if the file omits it
    uint32_t channelCount;          // the channels that its pixi property gives, or zero without one
    uint8_t bitDepth;               // the most bits of a channel, or zero without a pixi property
    PrHeifColor color;
    bool hasLightLevel;
    PrHeifLightLevel lightLevel;
    bool hasMasteringDisplay;
    PrHeifMasteringDisplay masteringDisplay;

    // Its transforms, in the order that they apply.
    uint32_t transformCount;
    PrHeifTransform transforms[kPrHeifImageMaxTransforms];

    // Its codec's configuration: the property whose type the codec names, such as av1C or hvcC, and its payload.
    uint32_t configType;
    PrByteView config;

    // The types of the properties that the image must not be shown without and that this layer does not interpret, in
    // the order of its associations. A codec shows the image only if it interprets each, as an AV1 codec does a1op.
    uint32_t essentialCount;
    const uint32_t* PR_NULLABLE essentials;

    // The image that this one is auxiliary to, and the kind of image that it is, or kPrHeifImageNone and None for a
    // master image. The auxiliary images of a master image: its alpha and its depth, or kPrHeifImageNone.
    uint32_t master;
    PrHeifAuxiliary auxiliary;
    uint32_t alpha;
    uint32_t depth;
    bool premultiplied;             // its color is premultiplied by its alpha (prem)

    // The images that are thumbnails of it, smaller pictures of the same content.
    uint32_t thumbnailCount;
    const uint32_t* PR_NULLABLE thumbnails;

    // The images that it is derived from, in order: the tiles of a grid, the layers of an overlay, or the image of an
    // identity derivation. No image is derived from itself, directly or through the images that it is derived from.
    uint32_t inputCount;
    const uint32_t* PR_NULLABLE inputs;
} PrHeifImage;

// The layout of a grid image (ISO/IEC 23008-12, 6.6.2.3): its inputs are tiles of one extent, in rows, which it joins
// and crops to its extent.
typedef struct PrHeifGrid {
    uint32_t rows;
    uint32_t columns;
    PrUVec2 extent;
} PrHeifGrid;

// The layout of an overlay image (ISO/IEC 23008-12, 6.6.2.2): its canvas, which its inputs are drawn on in order, each
// at its offset.
typedef struct PrHeifOverlay {
    uint16_t fill[4];               // the canvas's color, red, green, blue and alpha, from 0 to 65535
    PrUVec2 extent;
    uint32_t inputCount;
    const PrIVec2* PR_NULLABLE offsets;     // by input
} PrHeifOverlay;

// The kinds of metadata that describe an image.
enum {
    PrHeifMetadata_Exif,            // a TIFF structure
    PrHeifMetadata_Xmp,             // RDF in XML
};
typedef uint8_t PrHeifMetadata;

// The images of a HEIF file and the movie of its image sequence.
typedef struct PrHeif PrHeif;

// A HEIF's signature is its file type box, whose brands are HEIF's: an image file's (mif1) or an image sequence's
// (msf1), or a brand that implies one, such as heic or avif. The box holds any number of brands, so the bytes that the
// signature takes are known only from the box's header.

// Returns the bytes from the start of a file that prHeifHasSignature reads, of which `bytes` are the first: the file
// type box whole once `bytes` hold its header, and otherwise the fewest bytes of a file type box. No more than `bytes`
// hold if they begin with another box, which is not a HEIF's signature. UINT64_MAX for a file type box that runs to the
// file's end, which only the whole file holds.
uint64_t prHeifSignatureBytes(PrByteView bytes);

// Returns true if `bytes`, the first of a file, begin with a whole file type box whose brands are HEIF's, and writes
// its file type to `*fileType` if it is not null.
bool prHeifHasSignature(PrByteView bytes, PrIsobmffFileType* PR_NULLABLE fileType);

// Reads the HEIF in `file`, the bytes of a file from its start, within `limits`, or the defaults if null. The HEIF
// retains the blob, which its images' data are slices of. Returns NotSupported for a file that is not HEIF, InvalidData
// for boxes that break the format, such as images derived from themselves, Truncated if `file` ends before the boxes
// that describe the images, and Limit past the limits. `*out` is the HEIF if the status is Ok, and null otherwise.
PrStatus prHeifCreate(const PrBlob* file, const PrHeifLimits* PR_NULLABLE limits, PrHeif* PR_NULLABLE* PR_NONNULL out);

// Frees the HEIF.
void prHeifDestroy(PrHeif* PR_NULLABLE heif);

// The bytes that the HEIF holds, its meta's and its movie's included, apart from the blob that it retains, which its
// limits bound.
uint64_t prHeifWorkingBytes(const PrHeif* heif);

// The HEIF's file type box.
const PrIsobmffFileType* prHeifFileType(const PrHeif* heif);

// The items of its meta box, which its images are, or null for a file of an image sequence alone.
const PrIsobmffMeta* PR_NULLABLE prHeifMeta(const PrHeif* heif);

// The images of the file, in the order of their items.
uint32_t prHeifImageCount(const PrHeif* heif);
const PrHeifImage* prHeifImage(const PrHeif* heif, uint32_t index);

// Returns the index of the primary image, the one that the file shows, or kPrHeifImageNone if it has none.
uint32_t prHeifPrimaryImage(const PrHeif* heif);

// Returns a blob of the coded data of image `index`, for its codec, as the file's bytes slice it or the copy of an
// image of several extents. Fails as prIsobmffMetaItemBlob does. `*out` is the blob if the status is Ok, and null
// otherwise.
PrStatus prHeifImageData(const PrHeif* heif, uint32_t index, const PrBlob* PR_NULLABLE* PR_NONNULL out);

// Reads the layout of grid image `index`. Returns InvalidData for a layout that breaks the format or whose tiles are
// not its inputs, and NotSupported for an image that is not a grid.
PrStatus prHeifGrid(const PrHeif* heif, uint32_t index, PrHeifGrid* out);

// Reads the layout of overlay image `index`. The offsets are valid while the HEIF is. Returns InvalidData for a layout
// that breaks the format, and NotSupported for an image that is not an overlay.
PrStatus prHeifOverlay(const PrHeif* heif, uint32_t index, PrHeifOverlay* out);

// Returns a blob of the metadata of `kind` that describes image `index`, or NotFound if none does. Fails as
// prHeifImageData does. `*out` is the blob if the status is Ok, and null otherwise.
PrStatus prHeifImageMetadata(const PrHeif* heif, uint32_t index, PrHeifMetadata kind,
    const PrBlob* PR_NULLABLE* PR_NONNULL out);

// The movie of the file's image sequence, or null if it has none. Its samples' offsets are in the file.
const PrIsobmffMovie* PR_NULLABLE prHeifMovie(const PrHeif* heif);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
