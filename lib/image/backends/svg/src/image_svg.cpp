// The SVG image codec: decodes SVG documents by drawing them into pixels with lib/svg (image_svg.h).
//
// svg - https://www.w3.org/TR/SVG2/
// css-images-3 - https://www.w3.org/TR/css-images-3/#default-object-size

#include "pr/image_svg.h"

#include "pr/alloc.h"
#include "pr/css.h"
#include "pr/dom.h"
#include "pr/dom_xml.h"
#include "pr/draw_picture.h"
#include "pr/float.h"
#include "pr/image_backend.h"
#include "pr/mem.h"
#include "pr/mutex.h"
#include "pr/string_ops.h"
#include "pr/svg.h"
#include "pr/svg_element.h"
#include "pr/svg_render.h"

#include "image/backends/shared/src/image_shared.h"

namespace pr_impl {

namespace {

// The number of bytes that format detection reads: enough for an XML declaration, a comment and a doctype before the
// root.
constexpr uint32_t kHeaderBytes = 1024;

// CSS's default object size, used for a document without a natural size.
constexpr float kDefaultWidth = 300;
constexpr float kDefaultHeight = 150;

// The codec. Drawing holds `mutex`, because the rasterizer, fonts and shaper can serve only one draw at a time.
struct SvgCodec : PrImageCodec {
    PrImageSvgDesc desc;
    mutable PrMutex mutex;
};

// An open image: its drawing, and the size in CSS pixels that the drawing fills.
struct SvgReader : PrImageReader {
    const SvgCodec* codec;
    const PrSvgImage* image;
    PrVec2 size;
};

// Returns the size in CSS pixels at which a document with `natural` dimensions is drawn, as CSS sizes an unconstrained
// replaced element.
PrVec2 drawnSize(PrSvgNaturalSize natural) {
    float width = natural.width;
    float height = natural.height;
    if (width >= 0 && height >= 0)
        return PrVec2{width, height};
    if (natural.ratio > 0) {
        if (width >= 0)
            return PrVec2{width, width / natural.ratio};
        if (height >= 0)
            return PrVec2{height * natural.ratio, height};
        // The default object size, fitted to the aspect ratio as with object-fit: contain.
        float fitted = kDefaultWidth / natural.ratio;
        if (fitted <= kDefaultHeight)
            return PrVec2{kDefaultWidth, fitted};
        return PrVec2{kDefaultHeight * natural.ratio, kDefaultHeight};
    }
    return PrVec2{width >= 0 ? width : kDefaultWidth, height >= 0 ? height : kDefaultHeight};
}

// Returns true if `prefix` begins an XML document whose root is an svg element. After an optional byte order mark and
// whitespace, the prefix must show an svg root element, or an XML declaration, comment or doctype that mentions svg.
bool isSvg(PrByteView prefix) {
    const uint8_t* at = prefix.data;
    const uint8_t* end = prefix.data + prefix.size;
    if (end - at >= 3 && at[0] == 0xef && at[1] == 0xbb && at[2] == 0xbf)
        at += 3;
    while (at < end && (*at == ' ' || *at == '\t' || *at == '\r' || *at == '\n'))
        ++at;
    PrStringView text{reinterpret_cast<const char*>(at), size_t(end - at)};
    if (prStringStartsWith(text, "<svg"))
        return true;
    if (!prStringStartsWith(text, "<?xml") && !prStringStartsWith(text, "<!--") && !prStringStartsWith(text, "<!DOCTYPE"))
        return false;
    return prStringFind(text, "<svg") != text.size;
}

void close(PrImageReader* reader) {
    SvgReader* svg = static_cast<SvgReader*>(reader);
    prSvgImageRelease(svg->image);
    prMemoryFree(svg);
}

PrStatus frameInfo(PrImageReader*, uint32_t, PrImageFrameInfo* info) {
    info->durationMs = 0;
    return PrStatus_Ok;
}

PrStatus read(PrImageReader* reader, uint32_t, uint32_t, PrPixels output) {
    SvgReader& svg = *static_cast<SvgReader*>(reader);
    // The renderer draws over the pixels' existing contents.
    for (uint32_t y = 0; y < output.extent.y; ++y)
        prMemZero(output.data + size_t(y) * output.stride, size_t(output.extent.x) * 4);
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    // The drawing fills the image, whose extent is the scaled size rounded up.
    PrDrawTransform scale{
        .affine = PrDAffine2{
            double(output.extent.x) / double(svg.size.x), 0, 0,
            double(output.extent.y) / double(svg.size.y), 0, 0,
        },
    };
    prDrawPushTransform(recorder, scale);
    prSvgImageDraw(svg.image, svg.size, recorder);
    prDrawPop(recorder);
    PrDrawPlay play{.picture = prDrawRecorderFinish(recorder)};
    prDrawRecorderDestroy(recorder);
    prMutexLock(&svg.codec->mutex);
    PrStatus status = prDrawRendererRenderPixels(svg.codec->desc.rasterizer, &play, output, PrPixelFormat_Rgba8);
    prMutexUnlock(&svg.codec->mutex);
    prDrawPictureRelease(play.picture);
    return status;
}

bool supportsType(const PrImageCodec*, PrStringView type) {
    return type == "image/svg+xml";
}

PrImageRecognition recognize(const PrImageCodec*, PrByteView prefix, bool complete, uint64_t* needed) {
    return imageRecognizeSignature(prefix, complete, kHeaderBytes, isSvg, needed);
}

PrStatus open(const PrImageCodec* base, const PrImageCodecSet*, const PrBlob* blob, bool, const PrImageLimits* limits,
        PrImageReader* PR_NULLABLE* PR_NONNULL out, PrImageInfo* info) {
    *out = nullptr;
    const SvgCodec& codec = *static_cast<const SvgCodec*>(base);
    PrStatus status = imageCheckBytes(blob, *limits, sizeof(SvgReader));
    if (status != PrStatus_Ok)
        return status;
    PrXmlError error{};
    PrDomDocument* document = prDomParseXmlBytes(prBlobBytes(blob), "image/svg+xml", &error);
    PrDomElement* root = document != nullptr && error.message.data == nullptr ? prDomDocumentElement(document) : nullptr;
    PrSvgElement* svg = nullptr;
    if (root != nullptr) {
        prCssEnable(document);
        prSvgEnable(document);
        svg = prSvgElementQuery(prDomElementAsEventTarget(root));
    }
    if (svg == nullptr) {
        prDomDocumentRelease(document);
        return PrStatus_InvalidData;
    }
    PrSvgDrawOptions options = prSvgDrawOptionsDefault();
    options.fonts = codec.desc.fonts;
    options.shaper = codec.desc.shaper;
    // The image does not keep the document. Building the drawing styles the document, using the fonts and shaper that
    // drawing also uses.
    prMutexLock(&codec.mutex);
    const PrSvgImage* image = prSvgImageCreate(svg, PrStringView{}, &options);
    PrVec2 drawn = drawnSize(prSvgImageNaturalSize(image));
    prMutexUnlock(&codec.mutex);
    prDomDocumentRelease(document);
    float scale = codec.desc.scale > 0 ? codec.desc.scale : 1;
    // The size is checked as the document gives it, in floating point, before it becomes a whole number of pixels: a
    // document may give one that is not finite, or far larger than any image.
    double width = prF64Ceil(double(drawn.x) * double(scale));
    double height = prF64Ceil(double(drawn.y) * double(scale));
    // A size so small that filling a whole pixel with it takes a scale that is not finite in the drawing's floating
    // point, as 1e-40 does, is no size to draw at.
    float fillX = float(width) / drawn.x;
    float fillY = float(height) / drawn.y;
    if (!(width > 0 && height > 0) || !prF64IsFinite(double(fillX)) || !prF64IsFinite(double(fillY))) {
        prSvgImageRelease(image);
        return PrStatus_InvalidData;
    }
    if (width > double(UINT32_MAX) || height > double(UINT32_MAX) || width * height > double(limits->pixels)) {
        prSvgImageRelease(image);
        return PrStatus_Limit;
    }
    PrUVec2 extent{uint32_t(width), uint32_t(height)};
    *info = PrImageInfo{
        .extent = extent,
        .format = PrImageFormat{
            .model = PrColorModel_Rgb,
            .sample = PrImageSample_U8,
            .alpha = PrImageAlpha_Premultiplied,
            .color = PrImageColor{.encoding = PrImageColorEncoding_Named, .space = PrColorSpace_Srgb},
        },
        .frameCount = 1,
        .playCount = 1,
        .workingBytes = sizeof(SvgReader),
    };
    SvgReader* reader = allocZeroed<SvgReader>();
    reader->closeFn = close;
    reader->frameInfoFn = frameInfo;
    reader->readFn = read;
    reader->codec = &codec;
    reader->image = image;
    reader->size = drawn;
    *out = reader;
    return PrStatus_Ok;
}

void destroy(PrImageCodec* base) {
    SvgCodec* codec = static_cast<SvgCodec*>(base);
    prMutexReset(&codec->mutex);
    prMemoryFree(codec);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrImageCodec* prImageSvgCreate(const PrImageSvgDesc* desc) {
    SvgCodec* codec = allocZeroed<SvgCodec>();
    codec->destroyFn = destroy;
    codec->supportsTypeFn = supportsType;
    codec->recognizeFn = recognize;
    codec->decoderOpenFn = open;
    codec->desc = *desc;
    prMutexInit(&codec->mutex);
    return codec;
}
