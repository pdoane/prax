// Image decoding and pixel representation.

#include "pr/image.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/image_backend.h"
#include "pr/mem.h"
#include "pr/min_max.h"

#include "image/src/convert.h"

namespace pr_impl {

// The codecs of a set, in priority order, which the set owns.
struct ImageCodecSet {
    PrImageCodec** codecs;
    uint32_t count;
};

namespace {

// A decoder of the image that a blob source provides. It hands the codec the bytes of the source that have arrived: all
// of them once, to open the image, and for a reader that opened from incomplete bytes, each later piece once. The
// functions that decode take the set's codecs beside the decoder from the C API's functions, which see the set's handle
// as the set.
struct ImageDecoder {
    const PrImageCodecSet* set;
    const PrBlobSource* PR_NULLABLE source;     // of the open image, which the decoder retains
    const PrImageCodec* PR_NULLABLE codec;      // the codec that recognized the image
    uint32_t asking;                            // the first codec of the set that has not said No
    uint64_t needed;                            // the bytes that it needs to tell whether it decodes the image
    PrImageReader* PR_NULLABLE reader;
    PrImageLimits limits;
    PrImageInfo info;
    uint64_t taken;                             // the bytes of the source that the codec has
    PrStatus status;                            // the status of the bytes so far
    bool settled;                               // the status is final: a failure, or the end of complete bytes
};

bool usable(PrStatus status) {
    return status == PrStatus_Ok || status == PrStatus_Truncated;
}

// Computes the number of bytes of packed pixels of the format and size. Returns false for a format that is not valid,
// an empty size, or a size whose byte count overflows.
bool packedBytes(const PrImageFormat& format, uint32_t width, uint32_t height, size_t* out) {
    *out = 0;
    const uint32_t pixel = imagePixelBytes(format);
    if (pixel == 0 || width == 0 || height == 0 || uint64_t(width) * pixel > SIZE_MAX / height)
        return false;
    *out = size_t(width) * pixel * height;
    return true;
}

// The most levels that an image has: those of a rip map of 2^31 pixels to a side.
constexpr uint32_t kMaxLevels = 32 * 32;

// Checks that the information a backend reported for an image is possible and within the limits. A reader that reports
// its levels' extents may have levels of any extent, and any other has levels that halve.
PrStatus validateInfo(const PrImageInfo& info, const PrImageLimits& limits, bool levelExtents) {
    size_t bytes = 0;
    const bool halving = info.levels == PrImageLevels_Mip && info.levelCount <= 32 &&
        (info.extent.x >> (info.levelCount - 1) != 0 || info.extent.y >> (info.levelCount - 1) != 0);
    const bool rip = info.levels == PrImageLevels_Rip && info.levelColumns != 0 && info.levelCount % info.levelColumns == 0;
    if (info.orientation > PrImageOrientation_Rotate270 || info.frameCount == 0 || info.levelCount == 0 ||
            info.levelCount > kMaxLevels || info.levels > PrImageLevels_Rip || (!levelExtents && !halving) ||
            (info.levels == PrImageLevels_Rip && !rip) || (info.levels == PrImageLevels_Mip && info.levelColumns != 1) ||
            (info.faceCount != 1 && info.faceCount != 6) || info.frameCount % info.faceCount != 0 ||
            !(info.pixelsPerMeter.x >= 0 && info.pixelsPerMeter.x <= 1e30f) ||
            !(info.pixelsPerMeter.y >= 0 && info.pixelsPerMeter.y <= 1e30f) ||
            !packedBytes(info.format, info.extent.x, info.extent.y, &bytes))
        return PrStatus_InvalidData;
    if (info.frameCount > limits.frames || uint64_t(info.extent.x) * info.extent.y > limits.pixels ||
            info.workingBytes > limits.workingBytes || (info.format.color.encoding == PrImageColorEncoding_Icc &&
                info.format.color.profile.size > limits.metadataBytes) || bytes > limits.outputBytes)
        return PrStatus_Limit;
    return PrStatus_Ok;
}

// Returns true if the reader's previews are valid. Each preview is no larger than the image on either axis and is
// smaller on at least one axis. The previews are ordered from the largest to the smallest.
bool validPreviews(const PrImageReader& reader, const PrImageInfo& info) {
    if (info.previewCount == 0)
        return true;
    if (reader.previewExtentFn == nullptr || reader.readPreviewFn == nullptr || info.previewCount > kMaxLevels)
        return false;
    PrUVec2 above = info.extent;
    for (uint32_t i = 0; i < info.previewCount; ++i) {
        PrUVec2 extent = reader.previewExtentFn(&reader, i);
        if (extent.x == 0 || extent.y == 0 || extent.x > above.x || extent.y > above.y ||
                (extent.x == above.x && extent.y == above.y))
            return false;
        above = extent;
    }
    return true;
}

bool hasFrame(const PrImageInfo& info, uint32_t frame) {
    return frame < info.frameCount || (frame == kPrImageFrameCover && info.hasCover);
}

PrUVec2 levelExtent(const ImageDecoder& data, uint32_t level) {
    if (data.reader->levelExtentFn != nullptr)
        return data.reader->levelExtentFn(data.reader, level);
    return prImageLevelExtent(data.info.extent, level);
}

// Reads `range` of the decoder's source into `*out`. Returns Io if the bytes cannot be read.
PrStatus readSource(const ImageDecoder& d, PrBlobRange range, const PrBlob* PR_NULLABLE* PR_NONNULL out) {
    return prBlobSourceRead(d.source, range, out) == PrStatus_Ok ? PrStatus_Ok : PrStatus_Io;
}

// Completes the info that a reader reported: a reader that reports no levels or faces has one of each, the image being
// its own mip chain and not a cube.
void completeInfo(PrImageInfo* info) {
    info->levelCount = info->levelCount != 0 ? info->levelCount : 1;
    info->levelColumns = info->levelColumns != 0 ? info->levelColumns : 1;
    info->faceCount = info->faceCount != 0 ? info->faceCount : 1;
}

// Checks the info that a reader reported the first time that it describes the image. A reader of complete bytes
// describes it when it opens, and one of arriving bytes once they give the extent.
PrStatus checkInfo(const ImageDecoder& d, const PrImageInfo& info, bool described, bool complete) {
    if (described || (info.extent.x == 0 && !complete))
        return PrStatus_Ok;
    PrStatus status = validateInfo(info, d.limits, d.reader->levelExtentFn != nullptr);
    if (status == PrStatus_Ok && !validPreviews(*d.reader, info))
        status = PrStatus_InvalidData;
    return status;
}

// Opens the reader of the codec that recognized the image, with `bytes`, which hold every byte if `complete` is set.
PrStatus openReader(ImageDecoder& d, const PrBlob* bytes, bool complete) {
    PrImageInfo info{};
    PrStatus status = d.codec->decoderOpenFn(d.codec, d.set, bytes, complete, &d.limits, &d.reader, &info);
    d.taken = prBlobBytes(bytes).size;
    if (!usable(status))
        return status;
    if (d.reader == nullptr)
        return PrStatus_InvalidData;
    completeInfo(&info);
    PrStatus checked = checkInfo(d, info, false, complete);
    if (checked != PrStatus_Ok)
        return checked;
    d.info = info;
    return status;
}

// Asks the codecs of `codecs`, the decoder's set's, from the one that it asks next, whether they decode the image whose
// first `available` bytes have arrived, which `whole` holds if it is not null. `complete` says that no bytes follow
// them. Sets the decoder's codec to the first that says Yes, or the bytes that the codec it asks needs if it says More.
// Returns Truncated while the codecs need more bytes, NotSupported if every codec says No, and Limit for a codec that
// needs more bytes than the limits allow.
PrStatus recognize(ImageDecoder& d, const ImageCodecSet& codecs, const PrBlob* PR_NULLABLE whole, uint64_t available,
        bool complete) {
    // The codecs see the bytes that have arrived, up to the limit of the bytes that recognition reads.
    const uint64_t size = min(available, uint64_t(d.limits.headerBytes));
    const bool all = complete && available <= d.limits.headerBytes;
    const PrBlob* prefix = nullptr;
    PrStatus status = PrStatus_Ok;
    if (whole != nullptr)
        prefix = prBlobSlice(whole, 0, size);
    else
        status = readSource(d, PrBlobRange{0, size}, &prefix);
    if (status != PrStatus_Ok)
        return status;
    const PrByteView bytes = prBlobBytes(prefix);
    status = PrStatus_NotSupported;
    for (; d.asking < codecs.count; ++d.asking) {
        const PrImageCodec* codec = codecs.codecs[d.asking];
        uint64_t needed = 0;
        const PrImageRecognition recognition = codec->recognizeFn(codec, bytes, all, &needed);
        if (recognition == PrImageRecognition_Yes) {
            d.codec = codec;
            status = PrStatus_Ok;
            break;
        }
        if (recognition == PrImageRecognition_More) {
            PR_ASSERT(!all && needed > bytes.size);
            d.needed = needed;
            status = needed > d.limits.headerBytes ? PrStatus_Limit : PrStatus_Truncated;
            break;
        }
    }
    prBlobRelease(prefix);
    return status;
}

// Hands the codec of `codecs`, the decoder's set's, the bytes that have arrived since it last took some, and returns
// the status of the bytes so far. `complete` says that no bytes follow them: every byte is there, or the bytes failed
// after those that arrived.
PrStatus advance(ImageDecoder& d, const ImageCodecSet& codecs, const PrBlobProgress& progress, bool complete) {
    // Complete bytes are read whole, once, to open the image. The size of a source whose bytes are all there may not be
    // known until they are read, and those of one that failed are the bytes that arrived.
    const PrBlob* whole = nullptr;
    if (progress.available != kPrBlobSizeUnknown && progress.available > d.limits.inputBytes)
        return PrStatus_Limit;
    if (complete && d.reader == nullptr) {
        const bool failed = progress.status != PrStatus_Ok;
        PrStatus status = readSource(d, failed ? PrBlobRange{0, progress.available} : prBlobRangeWhole(), &whole);
        if (status != PrStatus_Ok)
            return status;
    }
    const uint64_t available = whole != nullptr ? prBlobBytes(whole).size : progress.available;
    PrStatus status = d.status;
    if (available > d.limits.inputBytes)
        status = PrStatus_Limit;
    else if (d.codec == nullptr && (complete || available >= d.needed))
        status = recognize(d, codecs, whole, available, complete);
    if (d.codec != nullptr && usable(status)) {
        if (d.reader == nullptr && (complete || d.codec->streams)) {
            const PrBlob* bytes = whole;
            status = PrStatus_Ok;
            if (bytes == nullptr)
                status = readSource(d, PrBlobRange{0, available}, &bytes);
            else
                prBlobRetain(bytes);
            if (status == PrStatus_Ok)
                status = openReader(d, bytes, complete);
            prBlobRelease(bytes);
        } else if (d.reader != nullptr && d.reader->appendFn != nullptr && (available > d.taken || complete)) {
            const PrBlob* bytes = nullptr;
            status = PrStatus_Ok;
            if (available > d.taken)
                status = readSource(d, PrBlobRange{d.taken, available - d.taken}, &bytes);
            if (status == PrStatus_Ok) {
                PrImageInfo info = d.info;
                PrByteView appended = bytes != nullptr ? prBlobBytes(bytes) : PrByteView{};
                status = d.reader->appendFn(d.reader, appended, complete, &info);
                d.taken = available;
                if (usable(status)) {
                    completeInfo(&info);
                    PrStatus checked = checkInfo(d, info, d.info.extent.x != 0, complete);
                    if (checked != PrStatus_Ok)
                        status = checked;
                    else
                        d.info = info;
                }
            }
            prBlobRelease(bytes);
        } else if (d.reader == nullptr) {
            status = PrStatus_Truncated;
        }
    }
    prBlobRelease(whole);
    return status;
}

// Decodes what has arrived of the decoder's source with `codecs`, its set's, and settles its status once the bytes end
// or fail to decode. Bytes that fail end where they stopped, and the image decodes as far as they go, unless no codec
// recognizes the bytes that arrived, which fails with the source's failure. A failure closes the reader.
PrStatus update(ImageDecoder& d, const ImageCodecSet& codecs) {
    if (d.settled)
        return d.status;
    const PrBlobProgress progress = prBlobSourceProgress(d.source);
    const bool failed = progress.complete && progress.status != PrStatus_Ok;
    d.status = advance(d, codecs, progress, progress.complete);
    if (failed && d.codec == nullptr && d.status == PrStatus_NotSupported)
        d.status = progress.status;
    if (!usable(d.status) || progress.complete)
        d.settled = true;
    if (!usable(d.status) && d.reader != nullptr) {
        d.reader->closeFn(d.reader);
        d.reader = nullptr;
        d.info = PrImageInfo{};
    }
    return d.status;
}

// Reads one picture of the open image in the image's own format. The picture is the frame or the preview at `index`.
typedef PrStatus (*PictureReadFn)(PrImageDecoder* decoder, uint32_t index, PrPixels output);

// Decodes the picture that `read` reads at `index` as sRGB Rgba8 with `alpha`. The picture has `extent` pixels as
// stored. The function applies `orientation` to the stored pixels. `state` is the state of the decoder `handle`.
PrStatus readRgba8(PrImageDecoder* handle, const ImageDecoder& state, PictureReadFn read, uint32_t index, PrUVec2 extent,
        PrImageAlpha alpha, PrImageOrientation orientation, PrPixels output) {
    const PrImageInfo& info = state.info;
    PR_ASSERT(alpha == PrImageAlpha_Straight || alpha == PrImageAlpha_Premultiplied);
    PR_ASSERT(orientation <= PrImageOrientation_Rotate270);
    const bool swaps = prImageOrientationSwapsAxes(orientation);
    PR_ASSERT(output.extent.x == (swaps ? extent.y : extent.x));
    PR_ASSERT(output.extent.y == (swaps ? extent.x : extent.y));
    PR_ASSERT(size_t(output.extent.x) * 4 <= output.stride);
    PrImageFormat format{};
    format.model = PrColorModel_Rgb;
    format.sample = PrImageSample_U8;
    format.alpha = alpha;
    format.color.encoding = PrImageColorEncoding_Named;
    format.color.space = PrColorSpace_Srgb;
    size_t rgbaSize = 0;
    if (!packedBytes(format, extent.x, extent.y, &rgbaSize))
        return PrStatus_Limit;
    if (info.format.alpha == PrImageAlpha_Independent)
        return PrStatus_NotSupported;
    size_t nativeSize = 0;
    if (!packedBytes(info.format, extent.x, extent.y, &nativeSize))
        return PrStatus_InvalidData;
    bool orient = orientation != PrImageOrientation_Identity;
    uint64_t available = state.limits.workingBytes - info.workingBytes;
    if (rgbaSize > state.limits.outputBytes || nativeSize > available)
        return PrStatus_Limit;
    available -= nativeSize;
    if (orient && rgbaSize > available)
        return PrStatus_Limit;

    uint8_t* native = static_cast<uint8_t*>(prMemoryAlloc(nativeSize));
    const PrPixels stored{native, nativeSize / extent.y, extent};
    PrStatus status = read(handle, index, stored);
    if (!usable(status)) {
        prMemoryFree(native);
        return status;
    }
    bool truncated = status == PrStatus_Truncated;
    uint8_t* converted = orient ? static_cast<uint8_t*>(prMemoryAlloc(rgbaSize)) : nullptr;
    const PrPixels destination = orient ? PrPixels{converted, size_t(extent.x) * 4, extent} : output;
    status = imageConvert(prPixelsView(stored), info.format, destination, format,
        PrImageConversionFlag_AssumeSrgb | PrImageConversionFlag_ApproximateCmyk);
    if (usable(status) && orient)
        prImageOrient(PrPixelView{converted, size_t(extent.x) * 4, extent}, 4, orientation, output);
    if (orient)
        prMemoryFree(converted);
    prMemoryFree(native);
    return status == PrStatus_Ok && truncated ? PrStatus_Truncated : status;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrImageCodecSet : ImageCodecSet {};
struct PrImageDecoder : ImageDecoder {};

PrImageFormat prImageFormatFromPixelFormat(PrPixelFormat format, PrImageAlpha alpha, PrImageColor color) {
    PrImageFormat out{.model = PrColorModel_Rgb, .sample = PrImageSample_U8, .alpha = alpha, .color = color};
    switch (format) {
        case PrPixelFormat_Rgba8:
            break;
        case PrPixelFormat_Bgra8:
            out.order = PrImageOrder_Reversed;
            break;
        case PrPixelFormat_Rgb10A2:
            out.sample = PrImageSample_U10A2;
            break;
        case PrPixelFormat_RgbaF16:
            out.sample = PrImageSample_F16;
            break;
        case PrPixelFormat_RgbaF32:
            out.sample = PrImageSample_F32;
            break;
        case PrPixelFormat_R8:
            out = PrImageFormat{.model = PrColorModel_Gray, .sample = PrImageSample_U8, .color = color};
            break;
        case PrPixelFormat_RF32:
            out = PrImageFormat{.model = PrColorModel_Gray, .sample = PrImageSample_F32, .color = color};
            break;
        default:
            PR_ASSERT(false);
            break;
    }
    return out;
}

void prImageCodecDestroy(PrImageCodec* PR_NULLABLE codec) {
    if (codec != nullptr && codec->destroyFn != nullptr)
        codec->destroyFn(codec);
}

PrImageCodecSet* prImageCodecSetCreate(PrImageCodec* PR_NONNULL const* PR_NULLABLE codecs, uint32_t count) {
    PrImageCodecSet* set = allocZeroed<PrImageCodecSet>();
    set->codecs = count != 0 ? static_cast<PrImageCodec**>(prMemoryAlloc(sizeof(PrImageCodec*) * count)) : nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        PR_ASSERT(codecs[i] != nullptr);
        set->codecs[i] = codecs[i];
    }
    set->count = count;
    return set;
}

void prImageCodecSetDestroy(PrImageCodecSet* PR_NULLABLE set) {
    if (set == nullptr)
        return;
    for (uint32_t i = 0; i < set->count; ++i)
        prImageCodecDestroy(set->codecs[i]);
    prMemoryFree(set->codecs);
    prMemoryFree(set);
}

bool prImageCodecSetSupportsType(const PrImageCodecSet* set, PrStringView type) {
    for (uint32_t i = 0; i < set->count; ++i) {
        if (set->codecs[i]->supportsTypeFn(set->codecs[i], type))
            return true;
    }
    return false;
}

PrStatus prImageCodecSetEncode(const PrImageCodecSet* set, PrStringView type, PrPixelView pixels,
        uint8_t* PR_NULLABLE out, size_t capacity, size_t* size) {
    PR_ASSERT(pixels.extent.x != 0 && pixels.extent.y != 0 && size_t(pixels.extent.x) * 4 <= pixels.stride);
    PR_ASSERT(out != nullptr || capacity == 0);
    *size = 0;
    for (uint32_t i = 0; i < set->count; ++i) {
        const PrImageCodec* codec = set->codecs[i];
        if (codec->encodeFn == nullptr)
            continue;
        PrStatus status = codec->encodeFn(codec, type, pixels, out, capacity, size);
        if (status != PrStatus_NotSupported)
            return status;
    }
    return PrStatus_NotSupported;
}

PrImageLimits prImageLimitsDefault(void) {
    return PrImageLimits{
        256u * 1024u * 1024u, 64u * 1024u * 1024u, 512u * 1024u * 1024u,
        512u * 1024u * 1024u, 1000000000u,         4096,
        16u * 1024u * 1024u,  64u * 1024u,
    };
}

PrImageDecoder* prImageDecoderCreate(const PrImageCodecSet* set) {
    PrImageDecoder* decoder = allocZeroed<PrImageDecoder>();
    decoder->set = set;
    return decoder;
}

void prImageDecoderDestroy(PrImageDecoder* PR_NULLABLE decoder) {
    if (decoder == nullptr)
        return;
    prImageDecoderClose(decoder);
    prMemoryFree(decoder);
}

PrStatus prImageDecoderOpen(PrImageDecoder* decoder, const PrBlobSource* source, const PrImageLimits* PR_NULLABLE limits) {
    ImageDecoder& d = *decoder;
    prImageDecoderClose(decoder);
    d.limits = limits != nullptr ? *limits : prImageLimitsDefault();
    if (sizeof(ImageDecoder) > d.limits.workingBytes)
        return PrStatus_Limit;
    d.limits.workingBytes -= sizeof(ImageDecoder);
    prBlobSourceRetain(source);
    d.source = source;
    d.status = PrStatus_Truncated;
    PrStatus status = update(d, *d.set);
    if (!usable(status)) {
        prImageDecoderClose(decoder);
        return status;
    }
    return status;
}

PrStatus prImageDecoderUpdate(PrImageDecoder* decoder) {
    PR_ASSERT(decoder->source != nullptr);
    return update(*decoder, *decoder->set);
}

void prImageDecoderClose(PrImageDecoder* decoder) {
    if (decoder->reader != nullptr)
        decoder->reader->closeFn(decoder->reader);
    prBlobSourceRelease(decoder->source);
    *static_cast<ImageDecoder*>(decoder) = ImageDecoder{.set = decoder->set};
}

uint64_t prImageDecoderWork(const PrImageDecoder* decoder) {
    if (decoder->reader != nullptr && decoder->reader->workFn != nullptr)
        return decoder->reader->workFn(decoder->reader);
    return decoder->taken;
}

const PrImageInfo* prImageDecoderInfo(const PrImageDecoder* decoder) {
    return &decoder->info;
}

PrStatus prImageDecoderFrameInfo(PrImageDecoder* decoder, uint32_t frame, PrImageFrameInfo* out) {
    *out = PrImageFrameInfo{};
    if (!hasFrame(decoder->info, frame))
        return PrStatus_OutOfRange;
    return decoder->reader->frameInfoFn(decoder->reader, frame, out);
}

PrStatus prImageDecoderRead(PrImageDecoder* decoder, uint32_t frame, PrPixels output) {
    return prImageDecoderReadLevel(decoder, frame, 0, output);
}

PrUVec2 prImageLevelExtent(PrUVec2 extent, uint32_t level) {
    const PrUVec2 size{level < 32 ? extent.x >> level : 0, level < 32 ? extent.y >> level : 0};
    return PrUVec2{size.x != 0 ? size.x : 1, size.y != 0 ? size.y : 1};
}

PrUVec2 prImageDecoderLevelExtent(const PrImageDecoder* decoder, uint32_t level) {
    PR_ASSERT(decoder->reader != nullptr && level < decoder->info.levelCount);
    return levelExtent(*decoder, level);
}

PrStatus prImageDecoderReadLevel(PrImageDecoder* decoder, uint32_t frame, uint32_t level, PrPixels output) {
    if (!hasFrame(decoder->info, frame) || level >= decoder->info.levelCount)
        return PrStatus_OutOfRange;
    const PrUVec2 extent = levelExtent(*decoder, level);
    PR_ASSERT(output.extent.x == extent.x && output.extent.y == extent.y);
    PR_ASSERT(size_t(output.extent.x) * imagePixelBytes(decoder->info.format) <= output.stride);
    size_t required = 0;
    packedBytes(decoder->info.format, output.extent.x, output.extent.y, &required);
    if (required > decoder->limits.outputBytes)
        return PrStatus_Limit;
    return decoder->reader->readFn(decoder->reader, frame, level, output);
}

PrUVec2 prImageDecoderPreviewExtent(const PrImageDecoder* decoder, uint32_t preview) {
    PR_ASSERT(decoder->reader != nullptr && preview < decoder->info.previewCount);
    return decoder->reader->previewExtentFn(decoder->reader, preview);
}

bool prImageDecoderPreviewEmbedded(const PrImageDecoder* decoder, uint32_t preview) {
    PR_ASSERT(decoder->reader != nullptr && preview < decoder->info.previewCount);
    return decoder->reader->previewEmbeddedFn != nullptr && decoder->reader->previewEmbeddedFn(decoder->reader, preview);
}

PrStatus prImageDecoderReadPreview(PrImageDecoder* decoder, uint32_t preview, PrPixels output) {
    if (decoder->reader == nullptr || preview >= decoder->info.previewCount)
        return PrStatus_OutOfRange;
    PR_ASSERT(output.extent == prImageDecoderPreviewExtent(decoder, preview));
    PR_ASSERT(size_t(output.extent.x) * imagePixelBytes(decoder->info.format) <= output.stride);
    size_t required = 0;
    packedBytes(decoder->info.format, output.extent.x, output.extent.y, &required);
    if (required > decoder->limits.outputBytes)
        return PrStatus_Limit;
    return decoder->reader->readPreviewFn(decoder->reader, preview, output);
}

PrStatus prImageDecoderReadPreviewRgba8(PrImageDecoder* decoder, uint32_t preview, PrImageAlpha alpha,
        PrImageOrientation orientation, PrPixels output) {
    if (decoder->reader == nullptr || preview >= decoder->info.previewCount)
        return PrStatus_OutOfRange;
    PrUVec2 extent = prImageDecoderPreviewExtent(decoder, preview);
    return readRgba8(decoder, *decoder, prImageDecoderReadPreview, preview, extent, alpha, orientation, output);
}

PrStatus prImageDecoderReadRgba8(PrImageDecoder* decoder, uint32_t frame, PrImageAlpha alpha,
        PrImageOrientation orientation, PrPixels output) {
    if (!hasFrame(decoder->info, frame))
        return PrStatus_OutOfRange;
    return readRgba8(decoder, *decoder, prImageDecoderRead, frame, decoder->info.extent, alpha, orientation, output);
}

uint32_t prImageFormatSize(const PrImageFormat* format) {
    return imagePixelBytes(*format);
}

PrStatus prImageConvert(PrPixelView source, const PrImageFormat* sourceFormat, PrPixels destination,
        const PrImageFormat* destinationFormat, PrImageConversionFlags flags) {
    return imageConvert(source, *sourceFormat, destination, *destinationFormat, flags);
}

bool prImageOrientationSwapsAxes(PrImageOrientation orientation) {
    return orientation >= PrImageOrientation_Transpose;
}

PrImageOrientation prImageOrientationInverse(PrImageOrientation orientation) {
    PR_ASSERT(orientation <= PrImageOrientation_Rotate270);
    switch (orientation) {
        case PrImageOrientation_Rotate90: return PrImageOrientation_Rotate270;
        case PrImageOrientation_Rotate270: return PrImageOrientation_Rotate90;
        default: return orientation;
    }
}

void prImageOrient(PrPixelView source, uint32_t pixelSize, PrImageOrientation orientation, PrPixels output) {
    PR_ASSERT(source.data != output.data && orientation <= PrImageOrientation_Rotate270);
    uint32_t width = source.extent.x;
    uint32_t height = source.extent.y;
    bool swaps = prImageOrientationSwapsAxes(orientation);
    PR_ASSERT(output.extent.x == (swaps ? height : width) && output.extent.y == (swaps ? width : height));
    for (uint32_t y = 0; y < output.extent.y; ++y) {
        for (uint32_t x = 0; x < output.extent.x; ++x) {
            uint32_t sx = x;
            uint32_t sy = y;
            switch (orientation) {
                case PrImageOrientation_FlipHorizontal:
                    sx = width - 1 - x;
                    break;
                case PrImageOrientation_Rotate180:
                    sx = width - 1 - x;
                    sy = height - 1 - y;
                    break;
                case PrImageOrientation_FlipVertical:
                    sy = height - 1 - y;
                    break;
                case PrImageOrientation_Transpose:
                    sx = y;
                    sy = x;
                    break;
                case PrImageOrientation_Rotate90:
                    sx = y;
                    sy = height - 1 - x;
                    break;
                case PrImageOrientation_Transverse:
                    sx = width - 1 - y;
                    sy = height - 1 - x;
                    break;
                case PrImageOrientation_Rotate270:
                    sx = width - 1 - y;
                    sy = x;
                    break;
                default:
                    break;
            }
            prMemCopy(output.data + size_t(y) * output.stride + size_t(x) * pixelSize,
                source.data + size_t(sy) * source.stride + size_t(sx) * pixelSize, pixelSize);
        }
    }
}
