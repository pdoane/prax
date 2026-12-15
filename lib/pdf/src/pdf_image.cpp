// PDF images: reading an image's samples through its filters, and converting them to pixels through its color space,
// its decode array and its masks.

#include "pdf/src/pdf_image.h"

#include "pr/assert.h"
#include "pr/blob.h"
#include "pr/ccitt.h"
#include "pr/float.h"
#include "pr/format.h"
#include "pr/jbig2.h"
#include "pr/jpeg2000.h"
#include "pr/mem.h"
#include "pr/pdf_file.h"
#include "pr/pdf_filter.h"
#include "pr/string_ops.h"

#include "pdf/src/pdf_document.h"

namespace pr_impl {

namespace {

// An image's samples, unpacked: one value of `bits` bits for each component of each pixel, by row from the top.
struct Samples {
    RawArray<uint16_t> values;
    uint32_t width;
    uint32_t height;
    uint32_t components;
    uint32_t bits;

    // The color space that the data gives, which an image without one takes: a JPX file's. Null if it gives none.
    const PdfColorSpace* PR_NULLABLE space;

    // The opacity that the data gives, as SMaskInData asks of JPX data (11.6.5.3, Table 89): one byte for each pixel,
    // or none. Premultiplied opacity has multiplied the color samples, which the samples undo.
    RawArray<uint8_t> alpha;
    bool premultiplied;
};

void samplesReset(Samples& samples) {
    samples.values.reset();
    samples.alpha.reset();
}

void diagnose(const PdfImageContext& context, PrPdfDiagnosticKind kind, PrPdfReference object, PrStringView detail) {
    pdfDocumentDiagnose(context.diagnostics, kind, object, detail);
}

// Reads a positive integer entry, or zero.
uint32_t positive(PrPdfFile* file, const PrPdfValue& image, PrStringView key) {
    double value = 0;
    if (!pdfDocumentNumber(file, pdfDocumentGet(file, image, key), &value) || !(value >= 1) || value > 1e9)
        return 0;
    return uint32_t(value);
}

bool flag(PrPdfFile* file, const PrPdfValue& image, PrStringView key) {
    PrPdfValue value = pdfDocumentGet(file, image, key);
    return value.kind == PrPdfKind_Boolean && value.boolean;
}

// Unpacks `count` values of `bits` bits from rows of `rowValues` values, each row starting on a byte, from `bytes`.
// Values past the end of the bytes are zero.
void unpack(PrByteView bytes, uint32_t bits, uint32_t rows, uint32_t rowValues, uint16_t* out) {
    size_t rowBytes = (size_t(rowValues) * bits + 7) / 8;
    for (uint32_t y = 0; y < rows; ++y) {
        size_t row = size_t(y) * rowBytes;
        uint16_t* values = out + size_t(y) * rowValues;
        for (uint32_t x = 0; x < rowValues; ++x) {
            size_t bit = size_t(x) * bits;
            size_t at = row + bit / 8;
            uint32_t value = 0;
            if (bits >= 8) {
                for (uint32_t i = 0; i < bits / 8; ++i)
                    value = (value << 8) | (at + i < bytes.size ? bytes.data[at + i] : 0u);
            } else {
                uint32_t byte = at < bytes.size ? bytes.data[at] : 0u;
                value = (byte >> (8 - bits - bit % 8)) & ((1u << bits) - 1);
            }
            values[x] = uint16_t(value);
        }
    }
}

// Returns true if the JPEG in `bytes` has an Adobe segment, found before its first scan. Such a file stores CMYK
// inverted, and its decoders restore it, where PDF's samples are those stored: producers give the image a Decode array
// that inverts them.
bool jpegHasAdobeSegment(PrByteView bytes) {
    size_t at = 2;
    while (at + 4 <= bytes.size) {
        if (bytes.data[at] != 0xFF) {
            return false;
        }
        uint8_t marker = bytes.data[at + 1];
        if (marker == 0xFF) {
            ++at;
            continue;
        }
        if (marker == 0xDA || marker == 0xD9) {
            return false;
        }
        size_t length = size_t(bytes.data[at + 2]) << 8 | bytes.data[at + 3];
        static const uint8_t kAdobe[] = {'A', 'd', 'o', 'b', 'e'};
        if (marker == 0xEE && length >= 2 + sizeof(kAdobe) && at + 4 + sizeof(kAdobe) <= bytes.size &&
                prMemEquals(bytes.data + at + 4, kAdobe, sizeof(kAdobe))) {
            return true;
        }
        at += 2 + length;
    }
    return false;
}

// Reads an integer entry of a filter's decode parameters, or `fallback` if it has none.
int64_t parameter(PrPdfFile* file, const PrPdfValue& parameters, PrStringView key, int64_t fallback) {
    PrPdfValue value = parameters.kind == PrPdfKind_Dictionary ? pdfDocumentGet(file, parameters, key) : PrPdfValue{};
    return value.kind == PrPdfKind_Integer ? value.integer : fallback;
}

bool parameterFlag(PrPdfFile* file, const PrPdfValue& parameters, PrStringView key, bool fallback) {
    PrPdfValue value = parameters.kind == PrPdfKind_Dictionary ? pdfDocumentGet(file, parameters, key) : PrPdfValue{};
    return value.kind == PrPdfKind_Boolean ? value.boolean : fallback;
}

// Decodes CCITTFaxDecode's data (7.4.6) into `width` × `height` samples of one bit, by its parameters (Table 11). The
// filter's 1 bits are white, or black with BlackIs1, as the decoder writes them. Rows past the data's, and pixels past
// its columns, are white.
bool decodeCcitt(const PdfImageContext& context, PrPdfReference object, const PrPdfStreamData& data, uint32_t width,
        uint32_t height, Samples& out) {
    PrPdfFile* file = prPdfDocumentFile(context.color.document);
    const PrPdfValue& parameters = data.parameters;
    PrCcittOptions options = prCcittOptionsDefault();
    const int64_t k = parameter(file, parameters, "K", 0);
    if (k < 0)
        options.coding = PrCcittCoding_TwoDimensional;
    else if (k > 0)
        options.coding = PrCcittCoding_Mixed;
    const int64_t columns = parameter(file, parameters, "Columns", 1728);
    options.columns = columns >= 1 && columns <= kPrCcittMaxColumns ? uint32_t(columns) : width;
    const int64_t rows = parameter(file, parameters, "Rows", 0);
    options.rows = rows >= 1 && rows <= int64_t(height) ? uint32_t(rows) : height;
    options.byteAlign = parameterFlag(file, parameters, "EncodedByteAlign", false);
    options.endOfLine = parameterFlag(file, parameters, "EndOfLine", false);
    options.endOfBlock = parameterFlag(file, parameters, "EndOfBlock", true);
    options.blackIs1 = parameterFlag(file, parameters, "BlackIs1", false);
    const int64_t damaged = parameter(file, parameters, "DamagedRowsBeforeError", 0);
    options.damagedRowsBeforeError = damaged >= 0 && damaged <= int64_t(height) ? uint32_t(damaged) : height;
    PrCcittDecoder* decoder = nullptr;
    if (prCcittDecoderCreate(prBlobBytes(data.data), &options, &decoder) != PrStatus_Ok) {
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's CCITTFaxDecode parameters are damaged");
        return false;
    }
    const uint16_t white = options.blackIs1 ? 0 : 1;
    out.width = width;
    out.height = height;
    out.components = 1;
    out.bits = 1;
    out.values.resize(width * height);
    RawArray<uint8_t> row;
    row.resizeZeroed(uint32_t(prCcittRowBytes(options.columns)));
    PrStatus status = PrStatus_Ok;
    for (uint32_t y = 0; y < height; ++y) {
        uint16_t* values = out.values.data + size_t(y) * width;
        if (status == PrStatus_Ok)
            status = prCcittDecoderReadRow(decoder, row.data);
        for (uint32_t x = 0; x < width; ++x) {
            const bool coded = status == PrStatus_Ok && x < options.columns;
            values[x] = coded ? uint16_t((row.data[x >> 3] >> (7 - (x & 7))) & 1) : white;
        }
    }
    prCcittDecoderDestroy(decoder);
    row.reset();
    if (status == PrStatus_Truncated || status == PrStatus_InvalidData)
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's CCITT data is damaged");
    return true;
}

// Decodes JBIG2Decode's data (7.4.7): the segments of its page, with those of its JBIG2Globals stream, into `width` ×
// `height` samples of one bit. JBIG2's 1 bits are black, and the filter's are white. Pixels past the page are white.
bool decodeJbig2(const PdfImageContext& context, PrPdfReference object, const PrPdfStreamData& data, uint32_t width,
        uint32_t height, Samples& out) {
    PrPdfFile* file = prPdfDocumentFile(context.color.document);
    PrPdfStreamData globals{};
    if (data.parameters.kind == PrPdfKind_Dictionary) {
        PrPdfValue stream = pdfDocumentGet(file, data.parameters, "JBIG2Globals");
        if (stream.kind == PrPdfKind_Stream)
            prPdfStreamDecode(file, &stream, &globals);
    }
    const PrJbig2Limits limits{
        .pixels = kPdfImageMaxPixels,
        .workingBytes = kPdfImageMaxPixels,
        .work = kPdfImageMaxPixels * 16,
    };
    const PrByteView globalBytes = globals.data != nullptr ? prBlobBytes(globals.data) : PrByteView{};
    PrJbig2Decoder* decoder = nullptr;
    PrStatus status = prJbig2DecoderCreateEmbedded(globalBytes, prBlobBytes(data.data), &limits, &decoder);
    prBlobRelease(globals.data);
    PrJbig2PageBitmap page{};
    if (decoder != nullptr && prJbig2DecoderPageCount(decoder) != 0)
        status = prJbig2DecoderReadPage(decoder, 0, &page);
    if (page.bytes == nullptr) {
        prJbig2DecoderDestroy(decoder);
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's JBIG2 data does not decode");
        return false;
    }
    out.width = width;
    out.height = height;
    out.components = 1;
    out.bits = 1;
    out.values.resize(width * height);
    for (uint32_t y = 0; y < height; ++y) {
        uint16_t* values = out.values.data + size_t(y) * width;
        const uint8_t* bits = page.bytes + size_t(y) * page.stride;
        for (uint32_t x = 0; x < width; ++x) {
            const bool black = y < page.extent.y && x < page.extent.x && ((bits[x >> 3] >> (7 - (x & 7))) & 1) != 0;
            values[x] = black ? 0 : 1;
        }
    }
    prJbig2DecoderDestroy(decoder);
    if (status != PrStatus_Ok)
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's JBIG2 data is damaged");
    return true;
}

// Returns the color space of a JPX image's own color, of `colors` channels: the space of its ICC profile, or of the
// device family of its enumerated space or of its number of channels.
const PdfColorSpace* jpxSpace(const PdfImageContext& context, const PrJpeg2000Info& info, uint32_t colors) {
    if (info.color == PrJpeg2000Color_Icc) {
        const PdfColorSpace* space = pdfColorSpaceFromProfile(context.color, info.profile);
        if (space != nullptr && space->components == colors)
            return space;
    }
    if (colors == 1)
        return pdfColorSpaceDevice(*context.color.cache, PdfColorFamily_DeviceGray);
    if (colors == 3)
        return pdfColorSpaceDevice(*context.color.cache, PdfColorFamily_DeviceRgb);
    return pdfColorSpaceDevice(*context.color.cache, PdfColorFamily_DeviceCmyk);
}

// Decodes JPXDecode's data (7.4.9), a JPEG 2000 file or codestream, at the finest resolution that the most pixels of an
// image allow. An image without a color space takes the data's own (`space`); with one, the data's first channels are
// its components. SMaskInData asks for the data's opacity channel as the image's soft mask. Each channel is scaled to
// the most bits of the color channels.
bool decodeJpx(const PdfImageContext& context, const PrPdfValue& image, PrPdfReference object,
        const PrPdfStreamData& data, const PdfColorSpace* PR_NULLABLE space, Samples& out) {
    PrPdfFile* file = prPdfDocumentFile(context.color.document);
    PrJpeg2000Decoder* decoder = nullptr;
    if (prJpeg2000DecoderCreate(prBlobBytes(data.data), nullptr, &decoder) != PrStatus_Ok) {
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's JPX data does not decode");
        return false;
    }
    const PrJpeg2000Info& info = *prJpeg2000DecoderInfo(decoder);
    uint32_t reduction = 0;
    PrUVec2 extent = prJpeg2000DecoderExtent(decoder, 0);
    while (uint64_t(extent.x) * extent.y > kPdfImageMaxPixels && reduction < info.reductionCount)
        extent = prJpeg2000DecoderExtent(decoder, ++reduction);
    // The color channels: the space's components, or the data's own, of which a codestream alone gives gray, RGB or
    // CMYK by their number.
    uint32_t colors = info.colorChannels;
    if (space != nullptr)
        colors = space->components;
    else if (!info.isFile)
        colors = info.channelCount >= 4 ? 4 : info.channelCount >= 3 ? 3 : 1;
    else if (colors == 2 || colors > 4)
        colors = colors > 4 ? 4 : 1;
    const PrPdfValue smaskInData = pdfDocumentGet(file, image, "SMaskInData");
    const int64_t opacity = smaskInData.kind == PrPdfKind_Integer ? smaskInData.integer : 0;
    const bool hasAlpha = info.alpha != PrJpeg2000Alpha_None || (!info.isFile && info.channelCount > colors);
    const uint32_t alphaChannel = info.alpha != PrJpeg2000Alpha_None ? info.colorChannels : colors;
    if (uint64_t(extent.x) * extent.y > kPdfImageMaxPixels) {
        prJpeg2000DecoderDestroy(decoder);
        diagnose(context, PrPdfDiagnosticKind_ResourceUnsupported, object, "the image's JPX data is too large");
        return false;
    }
    // Data whose color channels are not its color space's components is damaged, and draws nothing, as PDFium has it. A
    // codestream alone may follow them with an opacity channel.
    bool matches = info.colorChannels == colors;
    if (!info.isFile)
        matches = info.channelCount == colors || info.channelCount == colors + 1;
    if (space != nullptr && !matches) {
        prJpeg2000DecoderDestroy(decoder);
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object,
            "the image's JPX data has other color channels than its color space's components");
        return false;
    }
    RawArray<uint16_t> channels;
    const size_t stride = size_t(extent.x) * info.channelCount;
    channels.resize(uint32_t(stride * extent.y));
    const PrStatus status = prJpeg2000DecoderRead(decoder, reduction, channels.data, stride);
    if (status != PrStatus_Ok)
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's JPX data is damaged");
    uint32_t bits = 1;
    for (uint32_t c = 0; c < colors; ++c)
        bits = info.channelPrecision[c] > bits ? info.channelPrecision[c] : bits;
    out.width = extent.x;
    out.height = extent.y;
    out.components = colors;
    out.bits = bits;
    out.space = space == nullptr ? jpxSpace(context, info, colors) : nullptr;
    const uint32_t pixels = extent.x * extent.y;
    out.values.resize(pixels * colors);
    const uint32_t most = (1u << bits) - 1;
    for (uint32_t c = 0; c < colors; ++c) {
        const uint32_t range = (1u << info.channelPrecision[c]) - 1;
        for (uint32_t p = 0; p < pixels; ++p) {
            const uint32_t value = channels.data[size_t(p) * info.channelCount + c];
            out.values.data[size_t(p) * colors + c] = uint16_t(range == most ? value : (value * most + range / 2) / range);
        }
    }
    if (hasAlpha && opacity != 0 && alphaChannel < info.channelCount) {
        const uint32_t range = (1u << info.channelPrecision[alphaChannel]) - 1;
        out.alpha.resize(pixels);
        for (uint32_t p = 0; p < pixels; ++p)
            out.alpha.data[p] = uint8_t((channels.data[size_t(p) * info.channelCount + alphaChannel] * 255u + range / 2) / range);
        out.premultiplied = opacity == 2 || info.alpha == PrJpeg2000Alpha_Premultiplied;
    }
    channels.reset();
    prJpeg2000DecoderDestroy(decoder);
    return true;
}

// Decodes DCTDecode's data (7.4.8) through the image codecs. The codec decides the components, of eight bits each.
bool decodeDct(const PdfImageContext& context, PrPdfReference object, const PrPdfStreamData& data, Samples& out) {
    if (context.codec == nullptr) {
        diagnose(context, PrPdfDiagnosticKind_ResourceUnsupported, object, "no image codecs decode the image's data");
        return false;
    }
    PrImageDecoder* decoder = prImageDecoderCreate(context.codec);
    const PrBlobSource* source = prBlobSourceCreateBlob(data.data);
    PrStatus status = prImageDecoderOpen(decoder, source, nullptr);
    prBlobSourceRelease(source);
    if (status != PrStatus_Ok) {
        prImageDecoderDestroy(decoder);
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's JPEG data does not decode");
        return false;
    }
    PrImageInfo info = *prImageDecoderInfo(decoder);
    uint32_t components = 0;
    if (info.format.model == PrColorModel_Gray)
        components = 1;
    else if (info.format.model == PrColorModel_Rgb)
        components = 3;
    else if (info.format.model == PrColorModel_Cmyk)
        components = 4;
    if (components == 0 || info.format.sample != PrImageSample_U8 || info.format.alpha != PrImageAlpha_None ||
            uint64_t(info.extent.x) * info.extent.y > kPdfImageMaxPixels) {
        prImageDecoderDestroy(decoder);
        diagnose(context, PrPdfDiagnosticKind_ResourceUnsupported, object, "the image's JPEG data is of no PDF format");
        return false;
    }
    RawArray<uint8_t> bytes;
    size_t stride = size_t(info.extent.x) * components;
    bytes.resizeZeroed(uint32_t(stride * info.extent.y));
    status = prImageDecoderRead(decoder, 0, PrPixels{bytes.data, stride, info.extent});
    prImageDecoderDestroy(decoder);
    if (status != PrStatus_Ok)
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's JPEG data is damaged");
    out.width = info.extent.x;
    out.height = info.extent.y;
    out.components = components;
    out.bits = 8;
    // The decoder restores an Adobe file's inverted CMYK, which the samples keep as stored.
    const uint16_t invert = components == 4 && jpegHasAdobeSegment(prBlobBytes(data.data)) ? 255 : 0;
    out.values.resize(bytes.count);
    for (uint32_t i = 0; i < bytes.count; ++i)
        out.values.data[i] = uint16_t(bytes.data[i] ^ invert);
    bytes.reset();
    return true;
}

// Decodes the data of an image codec's filter into samples of `width` × `height` pixels of `space`, or of the codec's
// own extent and components.
bool decodeCodec(const PdfImageContext& context, const PrPdfValue& image, PrPdfReference object,
        const PrPdfStreamData& data, uint32_t width, uint32_t height, const PdfColorSpace* PR_NULLABLE space, Samples& out) {
    switch (data.filter) {
        case PrPdfFilter_CcittFax: return decodeCcitt(context, object, data, width, height, out);
        case PrPdfFilter_Jbig2: return decodeJbig2(context, object, data, width, height, out);
        case PrPdfFilter_Jpx: return decodeJpx(context, image, object, data, space, out);
        default: return decodeDct(context, object, data, out);
    }
}

// Reads the samples of `image`, of `components` components of `bits` bits each, of `space` if it has one. An image
// codec's data may give its own extent, components, color space and opacity.
bool readSamples(const PdfImageContext& context, const PrPdfValue& image, PrPdfReference object, uint32_t width,
        uint32_t height, uint32_t components, uint32_t bits, const PdfColorSpace* PR_NULLABLE space, Samples& out) {
    PrPdfFile* file = prPdfDocumentFile(context.color.document);
    PrPdfStreamData data{};
    PrStatus status = prPdfStreamDecode(file, &image, &data);
    if (data.data == nullptr) {
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's data does not decode");
        return false;
    }
    bool ok = true;
    if (data.filter != PrPdfFilter_None) {
        ok = decodeCodec(context, image, object, data, width, height, space, out);
    } else {
        PrByteView bytes = prBlobBytes(data.data);
        out.width = width;
        out.height = height;
        out.components = components;
        out.bits = bits;
        uint32_t rowValues = width * components;
        uint64_t needed = (uint64_t(rowValues) * bits + 7) / 8 * height;
        if (status == PrStatus_Truncated || bytes.size < needed)
            diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's data is short, and reads as zeros past its end");
        out.values.resize(rowValues * height);
        unpack(bytes, bits, height, rowValues, out.values.data);
    }
    prBlobRelease(data.data);
    return ok;
}

uint8_t toByte(float value) {
    float v = value * 255 + 0.5f;
    if (!(v >= 0))
        return 0;
    return v >= 255 ? 255 : uint8_t(v);
}

// Reads the alpha of a stencil mask (8.9.6.2): `width` × `height` values of one bit, of which those that decode to zero
// paint. Returns false if the mask is damaged.
bool readStencil(const PdfImageContext& context, const PrPdfValue& mask, PrPdfReference object, RawArray<uint8_t>& alpha,
        uint32_t* width, uint32_t* height) {
    PrPdfFile* file = prPdfDocumentFile(context.color.document);
    uint32_t w = positive(file, mask, "Width");
    uint32_t h = positive(file, mask, "Height");
    if (w == 0 || h == 0 || uint64_t(w) * h > kPdfImageMaxPixels) {
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the stencil mask's extent is missing or too large");
        return false;
    }
    Samples samples{};
    if (!readSamples(context, mask, object, w, h, 1, 1, nullptr, samples)) {
        samplesReset(samples);
        return false;
    }
    float decode[2] = {0, 1};
    pdfDocumentNumbers(file, pdfDocumentGet(file, mask, "Decode"), decode, 2);
    bool inverted = decode[0] > decode[1];
    uint32_t max = (1u << samples.bits) - 1;
    alpha.resize(samples.width * samples.height);
    for (uint32_t i = 0; i < alpha.count; ++i) {
        // A codec's samples of more than one bit mark where they are dark, as one bit's zero does.
        bool zero = samples.values.data[i * samples.components] * 2 < max;
        alpha.data[i] = zero != inverted ? 255 : 0;
    }
    *width = samples.width;
    *height = samples.height;
    samplesReset(samples);
    return true;
}

// Reads a soft-mask image (11.6.5.3) as alpha, and its matte color, of `matteCount` components, if it has one.
bool readSoftMask(const PdfImageContext& context, const PrPdfValue& mask, PrPdfReference object, RawArray<uint8_t>& alpha,
        uint32_t* width, uint32_t* height, float* matte, uint32_t matteCount, bool* hasMatte) {
    PrPdfFile* file = prPdfDocumentFile(context.color.document);
    uint32_t w = positive(file, mask, "Width");
    uint32_t h = positive(file, mask, "Height");
    uint32_t bits = positive(file, mask, "BitsPerComponent");
    if (bits == 0)
        bits = 8;
    if (w == 0 || h == 0 || uint64_t(w) * h > kPdfImageMaxPixels || (bits != 1 && bits != 2 && bits != 4 && bits != 8 &&
            bits != 16)) {
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the soft mask's entries are missing or damaged");
        return false;
    }
    Samples samples{};
    if (!readSamples(context, mask, object, w, h, 1, bits, nullptr, samples)) {
        samplesReset(samples);
        return false;
    }
    float decode[2] = {0, 1};
    pdfDocumentNumbers(file, pdfDocumentGet(file, mask, "Decode"), decode, 2);
    float max = float((1u << samples.bits) - 1);
    alpha.resize(samples.width * samples.height);
    for (uint32_t i = 0; i < alpha.count; ++i) {
        float value = float(samples.values.data[i * samples.components]) / max;
        alpha.data[i] = toByte(decode[0] + value * (decode[1] - decode[0]));
    }
    *width = samples.width;
    *height = samples.height;
    // A matte of another count of components than the image's is of no use (11.6.5.3), and is ignored.
    PrPdfValue given = pdfDocumentGet(file, mask, "Matte");
    *hasMatte = matteCount != 0 && given.kind == PrPdfKind_Array && given.count == matteCount &&
        pdfDocumentNumbers(file, given, matte, matteCount) == matteCount;
    samplesReset(samples);
    return true;
}

// Multiplies the alpha of `pixels` by `mask`, which is `maskWidth` × `maskHeight`, sampling each at the nearest point
// of the other. `pixels` grows to the finer of the two extents along each axis first.
void applyMask(PdfImagePixels& image, const RawArray<uint8_t>& mask, uint32_t maskWidth, uint32_t maskHeight) {
    uint32_t width = image.width > maskWidth ? image.width : maskWidth;
    uint32_t height = image.height > maskHeight ? image.height : maskHeight;
    if (width != image.width || height != image.height) {
        RawArray<uint8_t> grown;
        grown.resize(width * height * 4);
        for (uint32_t y = 0; y < height; ++y) {
            uint32_t sy = uint32_t(uint64_t(y) * image.height / height);
            for (uint32_t x = 0; x < width; ++x) {
                uint32_t sx = uint32_t(uint64_t(x) * image.width / width);
                for (uint32_t c = 0; c < 4; ++c)
                    grown.data[(size_t(y) * width + x) * 4 + c] = image.pixels.data[(size_t(sy) * image.width + sx) * 4 + c];
            }
        }
        image.pixels.reset();
        image.pixels = grown;
        image.width = width;
        image.height = height;
    }
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t my = uint32_t(uint64_t(y) * maskHeight / height);
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t mx = uint32_t(uint64_t(x) * maskWidth / width);
            uint8_t& a = image.pixels.data[(size_t(y) * width + x) * 4 + 3];
            a = uint8_t((uint32_t(a) * mask.data[size_t(my) * maskWidth + mx] + 127) / 255);
        }
    }
    image.opaque = false;
}

// A cache of the color of the last pixel, which repeats in runs in most images.
struct LastColor {
    uint16_t raw[kPdfColorMaxComponents];
    uint8_t rgba[4];
    bool valid;
};

} // namespace

bool pdfImageDecode(const PdfImageContext& context, const PrPdfValue& image, PrPdfReference object, PdfImagePixels* out) {
    PrPdfFile* file = prPdfDocumentFile(context.color.document);
    *out = PdfImagePixels{};
    out->interpolate = flag(file, image, "Interpolate");
    uint32_t width = positive(file, image, "Width");
    uint32_t height = positive(file, image, "Height");
    if (width == 0 || height == 0 || uint64_t(width) * height > kPdfImageMaxPixels) {
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's extent is missing or too large");
        return false;
    }
    if (flag(file, image, "ImageMask")) {
        // A stencil mask (8.9.6.2) paints the current color where it paints, which the painter applies.
        RawArray<uint8_t> alpha;
        uint32_t w = 0;
        uint32_t h = 0;
        if (!readStencil(context, image, object, alpha, &w, &h)) {
            alpha.reset();
            return false;
        }
        out->stencil = true;
        out->width = w;
        out->height = h;
        out->pixels.resizeZeroed(w * h * 4);
        for (uint32_t i = 0; i < alpha.count; ++i)
            out->pixels.data[i * 4 + 3] = alpha.data[i];
        alpha.reset();
        return true;
    }
    const PdfColorSpace* space = nullptr;
    PrPdfValue spaceValue = pdfDocumentGet(file, image, "ColorSpace");
    if (spaceValue.kind != PrPdfKind_Null)
        space = pdfColorSpaceCreate(context.color, spaceValue);
    uint32_t bits = positive(file, image, "BitsPerComponent");
    PrPdfValue filter = pdfDocumentGet(file, image, "Filter");
    PrPdfValue lastFilter = filter.kind == PrPdfKind_Array && filter.count != 0 ? filter.items[filter.count - 1] : filter;
    bool jpx = prPdfValueIsName(&lastFilter, "JPXDecode");
    bool dct = prPdfValueIsName(&lastFilter, "DCTDecode") || prPdfValueIsName(&lastFilter, "DCT");
    if (space != nullptr && space->family == PdfColorFamily_Pattern) {
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's color space is a Pattern space");
        return false;
    }
    if (space == nullptr) {
        // JPX data's own color space, or a JPEG's components, choose the space below, as do the samples' of an image
        // without one.
        if (spaceValue.kind != PrPdfKind_Null)
            diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object, "the image's color space is damaged");
        else if (!dct && !jpx)
            diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object,
                "the image has no color space, and is read as DeviceGray");
    }
    if (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 16)
        bits = 8;
    Samples samples{};
    uint32_t components = space != nullptr ? space->components : 1;
    if (!readSamples(context, image, object, width, height, components, bits, space, samples)) {
        samplesReset(samples);
        return false;
    }
    if (space == nullptr && samples.space != nullptr)
        space = samples.space;
    if (space == nullptr || samples.components != space->components) {
        // A codec's components that the color space does not have choose the device space of their number.
        if (samples.components == 1)
            space = pdfColorSpaceDevice(*context.color.cache, PdfColorFamily_DeviceGray);
        else if (samples.components == 3)
            space = pdfColorSpaceDevice(*context.color.cache, PdfColorFamily_DeviceRgb);
        else
            space = pdfColorSpaceDevice(*context.color.cache, PdfColorFamily_DeviceCmyk);
    }
    components = samples.components;
    float decode[2 * kPdfColorMaxComponents];
    pdfColorSpaceDecode(*space, samples.bits, decode);
    // JPX data's samples ignore a Decode array (Table 87).
    float given[2 * kPdfColorMaxComponents];
    if (!jpx && pdfDocumentNumbers(file, pdfDocumentGet(file, image, "Decode"), given, 2 * kPdfColorMaxComponents) ==
            2 * components) {
        for (uint32_t i = 0; i < 2 * components; ++i)
            decode[i] = given[i];
    }
    // A color key mask (8.9.6.4): ranges of the samples before decoding. Ranges past the components' are those of
    // another space, and are ignored as other readers ignore them.
    PrPdfValue mask = pdfDocumentGet(file, image, "Mask");
    float keys[2 * kPdfColorMaxComponents];
    uint32_t keyCount = mask.kind == PrPdfKind_Array ? pdfDocumentNumbers(file, mask, keys, 2 * kPdfColorMaxComponents) : 0;
    bool keyed = keyCount >= 2 * components;
    if (keyCount > 2 * components) {
        diagnose(context, PrPdfDiagnosticKind_ResourceDamaged, object,
            "the image's color key mask has more ranges than components, and its first are used");
    }

    out->width = samples.width;
    out->height = samples.height;
    out->opaque = !keyed;
    out->pixels.resize(samples.width * samples.height * 4);
    float max = float((1u << samples.bits) - 1);
    float scale[kPdfColorMaxComponents];
    for (uint32_t i = 0; i < components; ++i)
        scale[i] = (decode[2 * i + 1] - decode[2 * i]) / max;
    LastColor last{};
    uint32_t pixels = samples.width * samples.height;
    const uint32_t most = (1u << samples.bits) - 1;
    const bool unblend = samples.premultiplied && samples.alpha.count != 0;
    for (uint32_t p = 0; p < pixels; ++p) {
        const uint16_t* raw = samples.values.data + size_t(p) * components;
        uint16_t unblended[kPdfColorMaxComponents];
        if (unblend) {
            // Premultiplied samples are divided by their opacity.
            const uint32_t a = samples.alpha.data[p];
            for (uint32_t i = 0; i < components; ++i) {
                const uint32_t value = a == 0 ? 0 : (uint32_t(raw[i]) * 255 + a / 2) / a;
                unblended[i] = uint16_t(value > most ? most : value);
            }
            raw = unblended;
        }
        uint8_t* rgba = out->pixels.data + size_t(p) * 4;
        bool same = last.valid;
        for (uint32_t i = 0; same && i < components; ++i)
            same = last.raw[i] == raw[i];
        if (!same) {
            float values[kPdfColorMaxComponents];
            for (uint32_t i = 0; i < components; ++i)
                values[i] = decode[2 * i] + float(raw[i]) * scale[i];
            PrColor color = pdfColorToSrgb(*space, values, context.intent);
            last.rgba[0] = toByte(color.r);
            last.rgba[1] = toByte(color.g);
            last.rgba[2] = toByte(color.b);
            last.rgba[3] = toByte(color.a);
            for (uint32_t i = 0; i < components; ++i)
                last.raw[i] = raw[i];
            last.valid = true;
        }
        for (uint32_t c = 0; c < 4; ++c)
            rgba[c] = last.rgba[c];
        if (keyed) {
            bool masked = true;
            for (uint32_t i = 0; masked && i < components; ++i)
                masked = float(raw[i]) >= keys[2 * i] && float(raw[i]) <= keys[2 * i + 1];
            if (masked)
                rgba[3] = 0;
        }
        if (rgba[3] != 255)
            out->opaque = false;
    }

    // A soft mask in /SMask takes the place of JPX data's opacity (Table 89).
    PrPdfValue softMask = pdfDocumentGet(file, image, "SMask");
    if (softMask.kind == PrPdfKind_Stream) {
        RawArray<uint8_t> alpha;
        uint32_t w = 0;
        uint32_t h = 0;
        float matte[kPdfColorMaxComponents];
        bool hasMatte = false;
        uint32_t matteCount = space->family == PdfColorFamily_Indexed ? space->base->components : space->components;
        if (readSoftMask(context, softMask, object, alpha, &w, &h, matte, matteCount, &hasMatte)) {
            if (hasMatte && w == out->width && h == out->height && space->family != PdfColorFamily_Indexed) {
                // Pre-blended data (11.6.5.3) is unblended from the matte color, in the sRGB that it converts to, as c
                // = m + (c' - m) / α.
                PrColor m = pdfColorToSrgb(*space, matte, context.intent);
                float mc[3] = {m.r, m.g, m.b};
                for (uint32_t i = 0; i < alpha.count; ++i) {
                    if (alpha.data[i] == 0)
                        continue;
                    float a = float(alpha.data[i]) / 255;
                    for (uint32_t c = 0; c < 3; ++c) {
                        uint8_t& channel = out->pixels.data[size_t(i) * 4 + c];
                        channel = toByte(mc[c] + (float(channel) / 255 - mc[c]) / a);
                    }
                }
            }
            applyMask(*out, alpha, w, h);
        }
        alpha.reset();
    } else if (samples.alpha.count != 0) {
        applyMask(*out, samples.alpha, samples.width, samples.height);
    } else if (mask.kind == PrPdfKind_Stream) {
        // An explicit mask (8.9.6.3) is a stencil mask whose painted places show the image.
        RawArray<uint8_t> alpha;
        uint32_t w = 0;
        uint32_t h = 0;
        if (readStencil(context, mask, object, alpha, &w, &h))
            applyMask(*out, alpha, w, h);
        alpha.reset();
    }
    samplesReset(samples);
    return true;
}

void pdfImagePixelsReset(PdfImagePixels& pixels) {
    pixels.pixels.reset();
    pixels = PdfImagePixels{};
}

} // namespace pr_impl
