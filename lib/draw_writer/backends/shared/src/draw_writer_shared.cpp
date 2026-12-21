// What the writers of documents share: the text that formats are written in, and the images and gradients that they
// hold as straight sRGB.

#include "draw_writer/backends/shared/src/draw_writer_shared.h"

#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/draw_lower.h"
#include "pr/float.h"
#include "pr/image.h"
#include "pr/integer.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

constexpr uint64_t kPowersOfTen[] = {1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000};

// Writes to `units` the magnitude of `value` in units of 10^-decimals, rounded half away from zero, and returns the
// places that it is in: `decimals`, or none for a magnitude past what 64 bits hold at that precision, which keeps only
// its integer part, up to 9e18.
uint32_t roundedUnits(double value, uint32_t decimals, uint64_t* units) {
    double magnitude = value < 0 ? -value : value;
    double scale = double(kPowersOfTen[decimals]);
    if (magnitude * scale >= 9.0e18) {
        *units = uint64_t(magnitude >= 9.0e18 ? 9.0e18 : magnitude + 0.5);
        return 0;
    }
    *units = uint64_t(magnitude * scale + 0.5);
    return decimals;
}

} // namespace

void drawWriterAppendNumber(PrTextBuffer& out, double value, uint32_t decimals) {
    PR_ASSERT(decimals < countOf(kPowersOfTen));
    if (!prF64IsFinite(value)) {
        prTextBufferAppendChar(&out, '0');
        return;
    }
    uint64_t units = 0;
    uint32_t places = roundedUnits(value, decimals, &units);
    if (units == 0) {
        prTextBufferAppendChar(&out, '0');
        return;
    }
    // The integer's digits, then the fraction's without its trailing zeros.
    char digits[kPrU64TextMaxBytes + 2];
    char* end = digits + sizeof(digits);
    char* at = end;
    bool fraction = false;
    for (uint32_t place = 0; place < places; ++place) {
        uint32_t digit = uint32_t(units % 10);
        units /= 10;
        if (!fraction && digit == 0)
            continue;
        fraction = true;
        *--at = char('0' + digit);
    }
    if (fraction)
        *--at = '.';
    do {
        *--at = char('0' + units % 10);
        units /= 10;
    } while (units != 0);
    if (value < 0)
        *--at = '-';
    prTextBufferAppend(&out, PrStringView{at, size_t(end - at)});
}

double drawWriterRound(double value, uint32_t decimals) {
    if (!prF64IsFinite(value))
        return 0;
    uint64_t units = 0;
    uint32_t places = roundedUnits(value, decimals, &units);
    double rounded = double(units) / double(kPowersOfTen[places]);
    return value < 0 ? -rounded : rounded;
}

void drawWriterAppendHex(PrTextBuffer& out, uint64_t value, uint32_t bytes) {
    char digits[kPrU64TextMaxBytes];
    uint32_t count = uint32_t(prU64Format(value, digits, 16));
    for (uint32_t i = count; i < bytes * 2; ++i)
        prTextBufferAppendChar(&out, '0');
    prAsciiUpperText(digits, count);
    prTextBufferAppend(&out, PrStringView{digits, count});
}

PrColor drawWriterClamp(PrColor color) {
    return PrColor{
        prF32Clamp(color.r, 0, 1), prF32Clamp(color.g, 0, 1), prF32Clamp(color.b, 0, 1), prF32Clamp(color.a, 0, 1),
    };
}

bool drawWriterImageRgba8(const PrDrawTranslateImage& image, RawArray<uint8_t>& out) {
    PrUVec2 extent = image.pixels.extent;
    out.resize(extent.x * extent.y * 4);
    // Colors in lib/draw are encoded sRGB. An opaque texture's alpha holds nothing, so it is read as straight and set
    // opaque after.
    PrImageColor srgb{.encoding = PrImageColorEncoding_Named, .space = PrColorSpace_Srgb};
    bool premultiplied = image.key.alpha == PrTextureAlpha_Premultiplied;
    PrImageFormat from = prImageFormatFromPixelFormat(image.format,
        premultiplied ? PrImageAlpha_Premultiplied : PrImageAlpha_Straight, srgb);
    PrImageFormat to = prImageFormatFromPixelFormat(PrPixelFormat_Rgba8, PrImageAlpha_Straight, srgb);
    PrPixels converted{out.data, size_t(extent.x) * 4, extent};
    if (prImageConvert(image.pixels, &from, converted, &to, 0) != PrStatus_Ok) {
        prMemZero(out.data, out.count);
        return true;
    }
    bool translucent = false;
    for (uint32_t i = 3; i < out.count; i += 4) {
        if (image.key.alpha == PrTextureAlpha_None)
            out.data[i] = 255;
        translucent = translucent || out.data[i] != 255;
    }
    return translucent;
}

} // namespace pr_impl
