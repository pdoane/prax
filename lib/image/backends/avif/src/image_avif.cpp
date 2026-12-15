// The AVIF codec: lib/heif's AV1 images, decoded by lib/av1 and converted to R'G'B', as the image interface describes
// them.
//
// An image that the codec decodes is a coded image or a grid of them (AV1 Image File Format, 4). A coded image decodes
// its operating point's first shown frame, and a grid joins its tiles' planes before it converts them, so that chroma
// upsampling reads across the tiles' edges as it reads within a tile. The codec converts YCbCr itself, since the image
// interface has no model of it. It stores the window that the image's clean aperture leaves, and reports the rotation
// and the mirror as the image's orientation.
//
// A reader reads how each coded image that it may decode decodes, and its data, once, when it opens, and holds them
// until it closes. The data of an image of one run of the file's bytes is a slice of them, and that of an image of
// several runs a copy, which the reader counts among its working bytes.

#include "pr/image_avif.h"

#include "pr/alloc.h"
#include "pr/av1.h"
#include "pr/heif.h"
#include "pr/image_backend.h"
#include "pr/isobmff.h"
#include "pr/min_max.h"
#include "pr/raw_array.h"

#include "image/backends/avif/src/image_avif_convert.h"
#include "image/backends/shared/src/image_shared.h"
#include "image/backends/shared/src/metadata.h"

namespace pr_impl {

namespace {

constexpr uint32_t kTypeAv01 = PR_ISOBMFF_TYPE("av01");
constexpr uint32_t kTypeGrid = PR_ISOBMFF_TYPE("grid");
constexpr uint32_t kTypeAv1C = PR_ISOBMFF_TYPE("av1C");
constexpr uint32_t kTypeA1op = PR_ISOBMFF_TYPE("a1op");
constexpr uint32_t kTypeLsel = PR_ISOBMFF_TYPE("lsel");

// The layer_id of an lsel property that selects no layer (AV1 Image File Format, 4.3.1).
constexpr uint32_t kLayerAny = 0xffff;

// The most thumbnails that the codec reads as previews.
constexpr uint32_t kMaxPreviews = 8;

// The bytes of the tables that a conversion allocates, which a reader counts as working bytes.
constexpr uint64_t kConversionBytes = 2 * 4096 * sizeof(float);

// A coded image that a reader decodes: its configuration OBUs, the operating point and the layer that it shows, its
// sequence, and its data, which the reader holds. The configuration is a view of the HEIF's bytes.
struct Coded {
    PrByteView config;
    uint32_t operatingPoint;        // a1op's op_index, or zero
    uint32_t layer;                 // lsel's layer_id, or kLayerAny
    PrAv1SequenceHeader sequence;
    uint64_t workingBytes;          // the most that a decoder holds to decode it
    const PrBlob* data;             // its temporal unit
    uint64_t copiedBytes;           // of its data, if they are a copy and not a slice of the file's bytes
};

// An image that a reader decodes: a coded image, or a grid of coded tiles, and how its planes convert.
struct Source {
    uint32_t index;                 // of the image in the HEIF
    PrUVec2 extent;                 // of its reconstructed image, or zero for a coded image without ispe
    bool grid;
    bool tileAlphas;                // its tiles are the alpha images of the grid's tiles
    PrHeifGrid layout;              // of a grid
    PrUVec2 tileExtent;             // of a grid's tiles
    uint32_t codedAt;               // its coded image, or its first tile's, in the reader's
    AvifPlanes format;              // of its planes and every tile's, whose data are null
    AvifYcbcr ycbcr;
    PrAv1ColorConfig color;         // of its first coded image's sequence header
    uint64_t workingBytes;          // the most that a decoder holds to decode one of its coded images
    uint64_t canvasBytes;           // of a grid's planes, or zero
};

// A thumbnail that is a preview: its image, its alpha, and the window that it stores.
struct Preview {
    Source color;
    Source alpha;
    bool hasAlpha;
    AvifView view;
};

// An open AVIF: its HEIF, the images that it decodes and their coded images, and the decoder and the canvas that they
// decode with.
struct AvifReader : PrImageReader {
    const PrBlob* bytes;
    PrHeif* heif;
    const PrBlob* PR_NULLABLE exif;
    PrImageFormat format;
    Source color;
    Source alpha;
    bool hasAlpha;
    AvifView view;
    uint32_t previewCount;
    Preview previews[kMaxPreviews];
    RawArray<Coded> coded;          // of the sources, in the order that they were read
    uint64_t available;             // the working bytes that the reader may still take
    PrAv1Decoder* PR_NULLABLE decoder;
    AvifCanvas canvas;
};

bool isOk(PrStatus status) {
    return status == PrStatus_Ok;
}

// Reads the operating point that an a1op property selects and the layer that an lsel property selects, of item `item`
// of `meta`.
void readSelection(const PrIsobmffMeta* meta, uint32_t item, Coded* out) {
    PrIsobmffBox box{};
    if (prIsobmffMetaFindProperty(meta, item, kTypeA1op, &box, nullptr) && box.payload.size >= 1)
        out->operatingPoint = box.payload.data[0];
    if (prIsobmffMetaFindProperty(meta, item, kTypeLsel, &box, nullptr) && box.payload.size >= 2)
        out->layer = uint32_t(box.payload.data[0]) << 8 | box.payload.data[1];
}

// Reads how coded image `index` of the reader's HEIF decodes, and its data, into the reader's coded images, within the
// bytes that the reader has available. Returns NotSupported for an image that is not AV1 or that has an essential
// property that neither lib/heif nor the codec interprets, InvalidData for an image without a configuration, whose
// sequence header breaks the specification, or whose operating point it does not have, and Limit for data whose copy
// does not fit.
PrStatus addCoded(AvifReader& reader, uint32_t index) {
    const PrHeif* heif = reader.heif;
    Coded coded{.layer = kLayerAny};
    const PrHeifImage& image = *prHeifImage(heif, index);
    if (image.type != kTypeAv01)
        return PrStatus_NotSupported;
    for (uint32_t i = 0; i < image.essentialCount; ++i) {
        if (image.essentials[i] != kTypeA1op && image.essentials[i] != kTypeLsel)
            return PrStatus_NotSupported;
    }
    PrAv1Config config{};
    if (image.configType != kTypeAv1C || !prAv1ConfigRead(image.config, &config))
        return PrStatus_InvalidData;
    coded.config = config.obus;
    const PrIsobmffMeta* meta = prHeifMeta(heif);
    readSelection(meta, prIsobmffMetaFindItem(meta, image.item), &coded);
    // A layer is one of AV1's four spatial layers.
    if (coded.layer != kLayerAny && coded.layer > 3)
        return PrStatus_InvalidData;
    PrStatus status = prHeifImageData(heif, index, &coded.data);
    if (!isOk(status))
        return status;
    const PrByteView data = prBlobBytes(coded.data);
    const PrByteView file = prBlobBytes(reader.bytes);
    if (data.data < file.data || data.data + data.size > file.data + file.size)
        coded.copiedBytes = data.size;
    status = prAv1SequenceHeaderRead(config.obus, data, &coded.sequence);
    if (status == PrStatus_NotFound)
        status = PrStatus_InvalidData;
    if (isOk(status))
        coded.workingBytes = prAv1DecoderWorkingBytes(&coded.sequence);
    if (isOk(status) && coded.operatingPoint >= coded.sequence.operatingPointCount)
        status = PrStatus_InvalidData;
    if (isOk(status) && coded.copiedBytes > reader.available)
        status = PrStatus_Limit;
    if (!isOk(status)) {
        prBlobRelease(coded.data);
        return status;
    }
    reader.coded.push(coded);
    reader.available -= coded.copiedBytes;
    return PrStatus_Ok;
}

// Releases the reader's coded images from `from` on, and gives back the bytes of their copies.
void dropCoded(AvifReader& reader, uint32_t from) {
    for (uint32_t i = from; i < reader.coded.count; ++i) {
        reader.available += reader.coded.data[i].copiedBytes;
        prBlobRelease(reader.coded.data[i].data);
    }
    reader.coded.resize(from);
}

// Returns the image that is tile `tile` of the grid of `source`: the grid's input, or the input's alpha image.
uint32_t tileOf(const PrHeif* heif, const Source& source, uint32_t tile) {
    const uint32_t input = prHeifImage(heif, source.index)->inputs[tile];
    return source.tileAlphas ? prHeifImage(heif, input)->alpha : input;
}

// Returns the chroma position of AV1's chroma sample position `position` (AV1 6.4.2). An unknown position is centered,
// as libavif and the browsers take it.
AvifChroma chromaOf(uint8_t position) {
    switch (position) {
        case 1: return AvifChroma_Left;
        case 2: return AvifChroma_TopLeft;
        default: return AvifChroma_Center;
    }
}

// The format of the planes of a sequence of `color`, whose data are null.
AvifPlanes formatOf(const PrAv1ColorConfig& color) {
    return AvifPlanes{
        .subsampling = {color.subsamplingX, color.subsamplingY},
        .bitDepth = color.bitDepth,
        .sampleBytes = uint8_t(color.bitDepth > 8 ? 2 : 1),
        .planeCount = color.planeCount,
        .chroma = chromaOf(color.chromaSamplePosition),
    };
}

bool sameFormat(const AvifPlanes& a, const AvifPlanes& b) {
    return a.bitDepth == b.bitDepth && a.planeCount == b.planeCount && a.subsampling == b.subsampling;
}

// Reads image `index` of the reader's HEIF, a coded image or a grid of them, into `*out`, and its coded images into the
// reader's, as sourceOf does, which drops them on failure.
PrStatus readSource(AvifReader& reader, uint32_t index, bool tileAlphas, Source* out) {
    const PrHeif* heif = reader.heif;
    *out = Source{.index = index, .tileAlphas = tileAlphas, .codedAt = reader.coded.count};
    const PrHeifImage& image = *prHeifImage(heif, index);
    PrHeifColor color = image.color;
    if (image.type == kTypeGrid) {
        if (image.essentialCount != 0)
            return PrStatus_NotSupported;
        PrStatus status = prHeifGrid(heif, index, &out->layout);
        if (!isOk(status))
            return status;
        out->grid = true;
        out->extent = out->layout.extent;
        for (uint32_t i = 0; i < image.inputCount; ++i) {
            const uint32_t tileIndex = tileOf(heif, *out, i);
            if (tileIndex == kPrHeifImageNone)
                return PrStatus_NotSupported;
            const PrHeifImage& tile = *prHeifImage(heif, tileIndex);
            status = addCoded(reader, tileIndex);
            if (!isOk(status))
                return status;
            if (tile.transformCount != 0)
                return PrStatus_NotSupported;
            const Coded& coded = reader.coded.data[reader.coded.count - 1];
            const AvifPlanes format = formatOf(coded.sequence.color);
            if (i == 0) {
                out->tileExtent = tile.extent;
                out->format = format;
                // A grid without code points of its own takes its first tile's.
                if (!color.hasCodePoints)
                    color = tile.color;
            }
            if (tile.extent != out->tileExtent || !sameFormat(format, out->format))
                return PrStatus_InvalidData;
            out->workingBytes = max(out->workingBytes, coded.workingBytes);
        }
        const PrHeifGrid& layout = out->layout;
        const PrUVec2 tiles = out->tileExtent;
        const PrUVec2 subsampling = out->format.subsampling;
        // Each tile but the last of a row or a column lies within the grid (ISO/IEC 23008-12, 6.6.2.3.1), and a tile of
        // subsampled chroma is a whole number of chroma samples (ISO/IEC 23000-22, 7.3.11.4.2).
        if (image.inputCount == 0 || tiles.x == 0 || tiles.y == 0 ||
                uint64_t(tiles.x) * layout.columns < layout.extent.x ||
                uint64_t(tiles.y) * layout.rows < layout.extent.y ||
                uint64_t(tiles.x) * (layout.columns - 1) >= layout.extent.x ||
                uint64_t(tiles.y) * (layout.rows - 1) >= layout.extent.y ||
                (tiles.x >> subsampling.x << subsampling.x) != tiles.x || (tiles.y >> subsampling.y << subsampling.y) != tiles.y)
            return PrStatus_InvalidData;
        out->canvasBytes = avifCanvasBytes(out->extent, out->format);
    } else if (tileAlphas) {
        return PrStatus_NotSupported;
    } else {
        const PrStatus status = addCoded(reader, index);
        if (!isOk(status))
            return status;
        const Coded& coded = reader.coded.data[out->codedAt];
        out->extent = image.extent;
        out->format = formatOf(coded.sequence.color);
        out->workingBytes = coded.workingBytes;
    }
    // The colr property's code points take precedence over the sequence header's (ISO/IEC 23008-12, 6.5.5.1).
    const PrAv1ColorConfig& coded = reader.coded.data[out->codedAt].sequence.color;
    out->color = coded;
    if (color.hasCodePoints && (color.matrix > 0xff || color.primaries > 0xff))
        return PrStatus_NotSupported;
    const uint8_t matrix = color.hasCodePoints ? uint8_t(color.matrix) : coded.matrix;
    const uint8_t primaries = color.hasCodePoints ? uint8_t(color.primaries) : coded.primaries;
    const bool fullRange = color.hasCodePoints ? color.fullRange : coded.fullRange;
    // Monochrome planes have no chroma for a matrix to convert.
    if (!avifYcbcrFromCicp(matrix, primaries, fullRange, &out->ycbcr)) {
        if (out->format.planeCount != 1)
            return PrStatus_NotSupported;
        out->ycbcr = AvifYcbcr{.kind = AvifMatrixKind_Ycbcr, .fullRange = fullRange};
    }
    return PrStatus_Ok;
}

// Reads image `index` of the reader's HEIF, a coded image or a grid of them, into `*out`, with its conversion from the
// code points that its color property or its sequence header gives, and adds its coded images to the reader's. If
// `tileAlphas` is set, the image is a grid whose tiles are the alpha images of the tiles of grid `index`. Returns
// NotSupported for an image of another kind, a coded image that addCoded refuses, a tile with transforms, or a matrix
// that the codec does not convert, InvalidData for a grid that breaks ISO/IEC 23008-12 or MIAF: tiles of different
// extents or formats, that do not cover the grid, or whose extent is not a whole number of chroma samples, and Limit
// for coded images whose data do not fit. A failure adds no coded images.
PrStatus sourceOf(AvifReader& reader, uint32_t index, bool tileAlphas, Source* out) {
    const uint32_t codedAt = reader.coded.count;
    const PrStatus status = readSource(reader, index, tileAlphas, out);
    if (!isOk(status))
        dropCoded(reader, codedAt);
    return status;
}

// Reads the alpha of image `index` into `*out`: its alpha auxiliary image, or for a grid without one whose every tile
// has one, a grid of its tiles' alpha images. Alpha's color property does not apply, and its range is its sequence
// header's (AV1 Image File Format, 4.2.1). Returns NotFound if the image has no alpha.
PrStatus alphaOf(AvifReader& reader, uint32_t index, Source* out) {
    const PrHeif* heif = reader.heif;
    const PrHeifImage& image = *prHeifImage(heif, index);
    bool tileAlphas = image.alpha == kPrHeifImageNone && image.type == kTypeGrid && image.inputCount != 0;
    for (uint32_t i = 0; tileAlphas && i < image.inputCount; ++i)
        tileAlphas = prHeifImage(heif, image.inputs[i])->alpha != kPrHeifImageNone;
    if (image.alpha == kPrHeifImageNone && !tileAlphas)
        return PrStatus_NotFound;
    const PrStatus status = sourceOf(reader, tileAlphas ? index : image.alpha, tileAlphas, out);
    if (!isOk(status))
        return status;
    out->ycbcr = AvifYcbcr{.kind = AvifMatrixKind_Ycbcr, .fullRange = out->color.fullRange};
    return PrStatus_Ok;
}

// Returns true if `alpha` may be the alpha of `color`: its extent is the color's, as an alpha image's must be, or it
// has none of its own, and then the extent of its picture must be the color's when it decodes.
bool alphaFits(const Source& alpha, const Source& color) {
    return alpha.extent == PrUVec2{} || alpha.extent == color.extent;
}

// Returns true if the color of image `index` is premultiplied by the alpha that alphaOf reads, as its prem reference,
// or its first tile's, says.
bool premultipliedOf(const PrHeif* heif, uint32_t index, const Source& alpha) {
    const PrHeifImage& image = *prHeifImage(heif, index);
    return alpha.tileAlphas ? prHeifImage(heif, image.inputs[0])->premultiplied : image.premultiplied;
}

// Returns the color of the image of `source`, image `index`: the space that its ICC profile's cicp tag names, or the
// profile itself, or else the space of its code points as R'G'B' at full range, which its colr property or else its
// sequence header gives, or uncharacterized color if they name none.
PrImageColor colorOf(const PrHeif* heif, const Source& source) {
    const PrHeifImage& image = *prHeifImage(heif, source.index);
    PrHeifColor color = image.color;
    if (source.grid && !color.hasCodePoints && color.profile.size == 0)
        color = prHeifImage(heif, image.inputs[0])->color;
    if (color.profile.size != 0) {
        const PrColorSpace named = imageProfileCicpSpace(color.profile);
        if (named != PrColorSpace_Count)
            return PrImageColor{.encoding = PrImageColorEncoding_Named, .space = named};
        return PrImageColor{.encoding = PrImageColorEncoding_Icc, .profile = color.profile};
    }
    const uint32_t primaries = color.hasCodePoints ? color.primaries : source.color.primaries;
    const uint32_t transfer = color.hasCodePoints ? color.transfer : source.color.transfer;
    PrColorSpace named = PrColorSpace_Count;
    if (primaries <= 0xff && transfer <= 0xff)
        named = imageCicpSpace(uint8_t(primaries), uint8_t(transfer), 0, 1);
    if (named == PrColorSpace_Count)
        return PrImageColor{.encoding = PrImageColorEncoding_Unknown};
    return PrImageColor{.encoding = PrImageColorEncoding_Named, .space = named};
}

// Decodes `coded` with the reader's decoder into `*out`, whose samples are the decoder's until its next decode.
// `extent` is the extent that the image must decode to, or zero for any. Returns NotSupported if the frame that shows
// is not the layer that the image selects, or is a smaller layer than the image's extent, which a later frame of the
// operating point refines, and InvalidData for a picture of another extent or format than the image's.
PrStatus decodeCoded(AvifReader& reader, const Coded& coded, PrUVec2 extent, const AvifPlanes& format, AvifPlanes* out) {
    PrAv1Picture picture{};
    const PrStatus status =
        prAv1DecoderDecode(reader.decoder, coded.config, prBlobBytes(coded.data), coded.operatingPoint, &picture);
    if (!isOk(status))
        return status;
    if (coded.layer != kLayerAny && picture.spatialId != coded.layer)
        return PrStatus_NotSupported;
    if (extent.x != 0 && picture.extent != extent) {
        const bool smaller = picture.extent.x <= extent.x && picture.extent.y <= extent.y;
        return coded.layer == kLayerAny && smaller ? PrStatus_NotSupported : PrStatus_InvalidData;
    }
    *out = AvifPlanes{
        .extent = picture.extent,
        .subsampling = {picture.color.subsamplingX, picture.color.subsamplingY},
        .bitDepth = picture.color.bitDepth,
        .sampleBytes = picture.sampleBytes,
        .planeCount = picture.color.planeCount,
        .chroma = chromaOf(picture.color.chromaSamplePosition),
    };
    if (!sameFormat(*out, format))
        return PrStatus_InvalidData;
    for (uint32_t plane = 0; plane < picture.color.planeCount; ++plane) {
        out->data[plane] = picture.planes[plane].bytes;
        out->strides[plane] = picture.planes[plane].stride;
    }
    return PrStatus_Ok;
}

// Decodes the image of `source` into `*out`: a coded image's planes, which are the decoder's, or a grid's, which are
// the reader's canvas.
PrStatus decodeSource(AvifReader& reader, const Source& source, AvifPlanes* out) {
    if (!source.grid)
        return decodeCoded(reader, reader.coded.data[source.codedAt], source.extent, source.format, out);
    const PrHeifImage& image = *prHeifImage(reader.heif, source.index);
    avifCanvasLayout(reader.canvas, source.extent, source.format);
    for (uint32_t i = 0; i < image.inputCount; ++i) {
        AvifPlanes tile{};
        const Coded& coded = reader.coded.data[source.codedAt + i];
        const PrStatus status = decodeCoded(reader, coded, source.tileExtent, source.format, &tile);
        if (!isOk(status))
            return status;
        const uint32_t row = i / source.layout.columns;
        const uint32_t column = i % source.layout.columns;
        avifCanvasPlace(reader.canvas, tile, PrUVec2{column * source.tileExtent.x, row * source.tileExtent.y});
    }
    *out = reader.canvas.planes;
    return PrStatus_Ok;
}

uint32_t sampleBytes(PrImageSample sample) {
    return sample == PrImageSample_U8 ? 1 : 2;
}

// Decodes the window `view` of the image of `color` and of its alpha into `output`, in the reader's format. Alpha is
// opaque if the image has none.
PrStatus decodeWindow(AvifReader& reader, const Source& color, const Source* PR_NULLABLE alpha, const AvifView& view,
        PrPixels output) {
    const PrImageFormat& format = reader.format;
    const uint32_t pixelSize = prImageFormatSize(&format);
    const uint32_t channels = format.model == PrColorModel_Gray ? 1 : 3;
    const uint32_t alphaOffset = channels * sampleBytes(format.sample);
    AvifPlanes planes{};
    PrStatus status = decodeSource(reader, color, &planes);
    if (!isOk(status))
        return status;
    const PrUVec2 extent = planes.extent;
    const AvifOutput target = {
        .pixels = output,
        .sampleBytes = uint8_t(sampleBytes(format.sample)),
        .channels = uint8_t(pixelSize / sampleBytes(format.sample)),
    };
    if (channels == 1)
        avifConvertLuma(planes, color.ycbcr.fullRange, view.origin, 0, target);
    else
        avifConvertColor(planes, color.ycbcr, view.origin, target);
    if (format.alpha == PrImageAlpha_None)
        return PrStatus_Ok;
    if (alpha == nullptr) {
        avifFillAlpha(format.sample, alphaOffset, pixelSize, output);
        return PrStatus_Ok;
    }
    // Alpha without ispe decodes to the extent that its picture has, which must be its image's.
    status = decodeSource(reader, *alpha, &planes);
    if (!isOk(status))
        return status;
    if (planes.extent != extent)
        return PrStatus_InvalidData;
    avifConvertLuma(planes, alpha->ycbcr.fullRange, view.origin, channels, target);
    return PrStatus_Ok;
}

void close(PrImageReader* reader) {
    AvifReader* avif = static_cast<AvifReader*>(reader);
    avifCanvasFree(avif->canvas);
    prAv1DecoderDestroy(avif->decoder);
    dropCoded(*avif, 0);
    avif->coded.reset();
    prBlobRelease(avif->exif);
    prHeifDestroy(avif->heif);
    prBlobRelease(avif->bytes);
    prMemoryFree(avif);
}

PrStatus frameInfo(PrImageReader*, uint32_t, PrImageFrameInfo* info) {
    info->durationMs = 0;
    return PrStatus_Ok;
}

PrStatus read(PrImageReader* reader, uint32_t, uint32_t, PrPixels output) {
    AvifReader& avif = *static_cast<AvifReader*>(reader);
    return decodeWindow(avif, avif.color, avif.hasAlpha ? &avif.alpha : nullptr, avif.view, output);
}

PrUVec2 previewExtent(const PrImageReader* reader, uint32_t preview) {
    return static_cast<const AvifReader*>(reader)->previews[preview].view.extent;
}

// A thumbnail is an image item of its own, which reads from its own bytes.
bool previewEmbedded(const PrImageReader*, uint32_t) {
    return true;
}

PrStatus readPreview(PrImageReader* reader, uint32_t index, PrPixels output) {
    AvifReader& avif = *static_cast<AvifReader*>(reader);
    const Preview& preview = avif.previews[index];
    return decodeWindow(avif, preview.color, preview.hasAlpha ? &preview.alpha : nullptr, preview.view, output);
}

// Reads the image of `index` and its alpha into `*out`, and their coded images into the reader's, if it is a preview of
// an image whose window is `view`: an image that the codec decodes, which shows in the same orientation, smaller on one
// axis and larger on neither. Returns false, and adds no coded images, for any other image.
bool previewOf(AvifReader& reader, uint32_t index, const AvifView& view, Preview* out) {
    *out = Preview{};
    const uint32_t codedAt = reader.coded.count;
    const PrHeifImage& image = *prHeifImage(reader.heif, index);
    if (!isOk(sourceOf(reader, index, false, &out->color)))
        return false;
    bool preview = out->color.extent.x != 0 && out->color.extent.y != 0 &&
        avifViewFromTransforms(out->color.extent, image.transforms, image.transformCount, &out->view);
    const PrUVec2 extent = out->view.extent;
    preview = preview && out->view.orientation == view.orientation && extent.x <= view.extent.x &&
        extent.y <= view.extent.y && (extent.x != view.extent.x || extent.y != view.extent.y);
    if (preview) {
        const PrStatus alpha = alphaOf(reader, index, &out->alpha);
        out->hasAlpha = isOk(alpha);
        preview = (isOk(alpha) && alphaFits(out->alpha, out->color)) || alpha == PrStatus_NotFound;
    }
    if (!preview)
        dropCoded(reader, codedAt);
    return preview;
}

// Raises `*decoderBytes` and `*canvasBytes` to the bytes that the decoder and the canvas hold to decode the image of
// `source`, if they are fewer.
void countSource(const Source& source, uint64_t* decoderBytes, uint64_t* canvasBytes) {
    *decoderBytes = max(*decoderBytes, source.workingBytes);
    *canvasBytes = max(*canvasBytes, source.canvasBytes);
}

bool supportsType(const PrImageCodec*, PrStringView type) {
    return type == "image/avif";
}

// An AVIF file is a HEIF whose file type box has the brand of an AVIF image or image sequence (AV1 Image File Format,
// 6.2 and 6.3) among its major and compatible brands. The codec tells once the file type box is whole.
PrImageRecognition recognize(const PrImageCodec*, PrByteView prefix, bool complete, uint64_t* needed) {
    const uint64_t signature = prHeifSignatureBytes(prefix);
    if (prefix.size < signature && !complete) {
        *needed = signature;
        return PrImageRecognition_More;
    }
    PrIsobmffFileType fileType{};
    const bool avif = prHeifHasSignature(prefix, &fileType) &&
        (prIsobmffFileTypeHasBrand(&fileType, PR_ISOBMFF_TYPE("avif")) ||
            prIsobmffFileTypeHasBrand(&fileType, PR_ISOBMFF_TYPE("avis")));
    return avif ? PrImageRecognition_Yes : PrImageRecognition_No;
}

// Reads the images of the reader's HEIF that it decodes: its primary image, the primary image's alpha, and the
// thumbnails that are its previews, and the coded images of each. Writes the primary image's index to `*primary`.
PrStatus readImages(AvifReader& reader, const PrImageLimits& limits, uint32_t* primary) {
    const PrHeif* heif = reader.heif;
    // An image sequence without a primary image item has only frames, which predict from each other.
    *primary = prHeifPrimaryImage(heif);
    if (*primary == kPrHeifImageNone)
        return PrStatus_NotSupported;
    PrStatus status = sourceOf(reader, *primary, false, &reader.color);
    if (!isOk(status))
        return status;
    const PrHeifImage& image = *prHeifImage(heif, *primary);
    if (reader.color.extent.x == 0 || reader.color.extent.y == 0 ||
            !avifViewFromTransforms(reader.color.extent, image.transforms, image.transformCount, &reader.view))
        return PrStatus_InvalidData;
    if (uint64_t(reader.color.extent.x) * reader.color.extent.y > limits.pixels)
        return PrStatus_Limit;
    status = alphaOf(reader, *primary, &reader.alpha);
    reader.hasAlpha = isOk(status);
    if (!isOk(status) && status != PrStatus_NotFound)
        return status;
    if (reader.hasAlpha && !alphaFits(reader.alpha, reader.color))
        return PrStatus_InvalidData;

    // The thumbnails that are previews, from the largest to the smallest.
    for (uint32_t i = 0; i < image.thumbnailCount && reader.previewCount < kMaxPreviews; ++i) {
        Preview preview{};
        if (!previewOf(reader, image.thumbnails[i], reader.view, &preview))
            continue;
        const uint64_t area = uint64_t(preview.view.extent.x) * preview.view.extent.y;
        uint32_t at = reader.previewCount++;
        for (; at > 0; --at) {
            const PrUVec2 before = reader.previews[at - 1].view.extent;
            if (uint64_t(before.x) * before.y >= area)
                break;
            reader.previews[at] = reader.previews[at - 1];
        }
        reader.previews[at] = preview;
    }
    return PrStatus_Ok;
}

PrStatus open(const PrImageCodec*, const PrImageCodecSet*, const PrBlob* blob, bool, const PrImageLimits* limits,
        PrImageReader* PR_NULLABLE* PR_NONNULL out, PrImageInfo* info) {
    *out = nullptr;
    const uint64_t size = prBlobBytes(blob).size;
    PrStatus status = imageCheckBytes(blob, *limits, sizeof(AvifReader) + kConversionBytes);
    if (!isOk(status))
        return status;
    const uint64_t held = size + sizeof(AvifReader) + kConversionBytes;
    const PrHeifLimits heifLimits{.workingBytes = limits->workingBytes - held};
    PrHeif* heif = nullptr;
    status = prHeifCreate(blob, &heifLimits, &heif);
    if (!isOk(status))
        return status;
    AvifReader* reader = allocZeroed<AvifReader>();
    reader->heif = heif;
    reader->bytes = blob;
    prBlobRetain(blob);
    reader->available = heifLimits.workingBytes - prHeifWorkingBytes(heif);
    reader->closeFn = close;
    reader->frameInfoFn = frameInfo;
    reader->readFn = read;
    uint32_t primary = kPrHeifImageNone;
    status = readImages(*reader, *limits, &primary);
    if (!isOk(status)) {
        close(reader);
        return status;
    }

    const Source& color = reader->color;
    PrImageAlpha alpha = PrImageAlpha_None;
    if (reader->hasAlpha)
        alpha = premultipliedOf(heif, primary, reader->alpha) ? PrImageAlpha_Premultiplied : PrImageAlpha_Straight;
    reader->format = PrImageFormat{
        .model = PrColorModel(color.format.planeCount == 1 ? PrColorModel_Gray : PrColorModel_Rgb),
        .sample = PrImageSample(color.format.bitDepth == 8 ? PrImageSample_U8 : PrImageSample_U16),
        .alpha = alpha,
        .color = colorOf(heif, color),
    };
    if (reader->previewCount != 0) {
        reader->previewExtentFn = previewExtent;
        reader->readPreviewFn = readPreview;
        reader->previewEmbeddedFn = previewEmbedded;
    }

    // The coded images' list is no longer than the HEIF's lists, which its limits bound, so it is counted once whole.
    // The decoder decodes one coded image at a time, and the canvas holds one grid.
    const uint64_t codedBytes = reader->coded.capacityBytes();
    if (codedBytes > reader->available) {
        close(reader);
        return PrStatus_Limit;
    }
    reader->available -= codedBytes;
    uint64_t decoderBytes = 0;
    uint64_t canvasBytes = 0;
    countSource(reader->color, &decoderBytes, &canvasBytes);
    if (reader->hasAlpha)
        countSource(reader->alpha, &decoderBytes, &canvasBytes);
    for (uint32_t i = 0; i < reader->previewCount; ++i) {
        countSource(reader->previews[i].color, &decoderBytes, &canvasBytes);
        if (reader->previews[i].hasAlpha)
            countSource(reader->previews[i].alpha, &decoderBytes, &canvasBytes);
    }
    if (canvasBytes > reader->available || decoderBytes > reader->available - canvasBytes) {
        close(reader);
        return PrStatus_Limit;
    }
    const uint64_t workingBytes = limits->workingBytes - reader->available + canvasBytes + decoderBytes;
    const PrAv1Limits av1Limits{.pixels = limits->pixels, .workingBytes = decoderBytes};
    reader->decoder = prAv1DecoderCreate(&av1Limits);

    // Exif data begins with a TIFF header, and its orientation does not apply: the image's transforms orient it.
    ImageMetadata metadata{};
    if (isOk(prHeifImageMetadata(heif, primary, PrHeifMetadata_Exif, &reader->exif))) {
        const PrByteView exif = prBlobBytes(reader->exif);
        imageReadExif(exif.data, exif.size, &metadata);
    }
    *info = PrImageInfo{
        .extent = reader->view.extent,
        .format = reader->format,
        .orientation = reader->view.orientation,
        .pixelsPerMeter = PrVec2{metadata.pixelsPerMeterX, metadata.pixelsPerMeterY},
        .frameCount = 1,
        .playCount = 1,
        .workingBytes = workingBytes,
        .previewCount = reader->previewCount,
        .exif = reader->exif != nullptr ? prBlobBytes(reader->exif) : PrByteView{},
    };
    *out = reader;
    return PrStatus_Ok;
}

// The codec has no state, so one serves every call and nothing is destroyed.
PrImageCodec gCodec = {.supportsTypeFn = supportsType, .recognizeFn = recognize, .decoderOpenFn = open};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrImageCodec* prImageAvifCreate(void) {
    return &gCodec;
}
