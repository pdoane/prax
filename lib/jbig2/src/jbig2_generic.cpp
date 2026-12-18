// JBIG2's generic regions, coded arithmetically or as MMR (T.88, 6.2), and its refinements (6.3).

#include "jbig2/src/jbig2_generic.h"

#include "pr/ccitt.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

// The pixels of a template that sit in fixed places, by row: the row two above, the row above and the row itself, each
// the columns from `left` before the pixel to `right` after it, and the bit of the context at which the run begins
// (T.88, Figures 3 to 6). The context's bits are those of the figures, so that the contexts that typical prediction
// reuses are theirs.
struct TemplateRow {
    int32_t left;
    int32_t right;
    uint32_t shift;
    bool used;
};

struct GenericTemplate {
    TemplateRow rows[3];        // two above, one above, and the pixel's own
    uint32_t adaptiveCount;
    uint32_t adaptiveShift[4];  // the bit of each adaptive pixel
    uint32_t typicalContext;    // SLTP's context (T.88, 6.2.5.7)
};

constexpr GenericTemplate kTemplates[4] = {
    {{{1, 1, 12, true}, {2, 2, 5, true}, {4, -1, 0, true}}, 4, {4, 10, 11, 15}, 0x9B25},
    {{{1, 2, 9, true}, {2, 2, 4, true}, {3, -1, 0, true}}, 1, {3, 0, 0, 0}, 0x0795},
    {{{1, 1, 7, true}, {2, 1, 3, true}, {2, -1, 0, true}}, 1, {2, 0, 0, 0}, 0x00E5},
    {{{0, 0, 0, false}, {3, 1, 5, true}, {4, -1, 0, true}}, 1, {4, 0, 0, 0}, 0x0195},
};

// Returns the pixel of `row`, a row of `width` pixels or null, at `x`, or 0 outside it.
inline uint32_t pixelOf(const uint8_t* PR_NULLABLE row, int64_t x, uint32_t width) {
    if (row == nullptr || x < 0 || x >= int64_t(width))
        return 0;
    return uint32_t(row[x >> 3] >> (7 - (x & 7))) & 1u;
}

} // namespace

void jbig2GenericDecode(PrCodingMqDecoder& decoder, PrCodingMqContext* contexts, const Jbig2GenericParams& params,
        Jbig2Bitmap& out) {
    const GenericTemplate& shape = kTemplates[params.templateIndex & 3];
    const uint32_t width = out.width;
    uint32_t typical = 0;
    for (uint32_t y = 0; y < out.height; ++y) {
        uint8_t* row = out.bytes + size_t(y) * out.stride;
        if (params.typicalPrediction) {
            PrCodingMqContext& context = contexts[shape.typicalContext];
            typical ^= prCodingMqDecode(&decoder, &context);
            if (typical != 0) {
                // The row repeats the one above, or is white at the top.
                if (y > 0)
                    prMemCopy(row, row - out.stride, out.stride);
                continue;
            }
        }
        const uint8_t* above[2] = {
            y >= 2 ? row - 2 * size_t(out.stride) : nullptr,
            y >= 1 ? row - size_t(out.stride) : nullptr,
        };
        // Each fixed run of the template is a window of pixels that slides one column to the right with each pixel.
        uint32_t windows[3] = {};
        uint32_t masks[3] = {};
        for (uint32_t r = 0; r < 2; ++r) {
            const TemplateRow& part = shape.rows[r];
            if (!part.used)
                continue;
            masks[r] = (1u << uint32_t(part.left + part.right + 1)) - 1;
            for (int32_t at = -part.left; at <= part.right; ++at)
                windows[r] = windows[r] << 1 | pixelOf(above[r], at, width);
        }
        masks[2] = (1u << uint32_t(shape.rows[2].left)) - 1;
        const uint8_t* skip = params.skip != nullptr ? params.skip->bytes + size_t(y) * params.skip->stride : nullptr;
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t context = windows[0] << shape.rows[0].shift | windows[1] << shape.rows[1].shift | windows[2];
            for (uint32_t a = 0; a < shape.adaptiveCount; ++a) {
                const int64_t ax = int64_t(x) + params.adaptive[2 * a];
                const int64_t ay = int64_t(y) + params.adaptive[2 * a + 1];
                context |= jbig2BitmapPixel(out, ax, ay) << shape.adaptiveShift[a];
            }
            uint32_t bit = 0;
            if (skip == nullptr || pixelOf(skip, x, width) == 0)
                bit = prCodingMqDecode(&decoder, &contexts[context]);
            if (bit != 0)
                row[x >> 3] |= uint8_t(0x80u >> (x & 7));
            windows[2] = (windows[2] << 1 | bit) & masks[2];
            for (uint32_t r = 0; r < 2; ++r) {
                if (shape.rows[r].used) {
                    const uint32_t entering = pixelOf(above[r], int64_t(x) + shape.rows[r].right + 1, width);
                    windows[r] = (windows[r] << 1 | entering) & masks[r];
                }
            }
        }
    }
}

PrStatus jbig2GenericDecodeMmr(PrByteView data, Jbig2Bitmap& out, size_t* used) {
    *used = 0;
    if (out.width == 0 || out.height == 0)
        return PrStatus_Ok;
    PrCcittOptions options = prCcittOptionsDefault();
    options.coding = PrCcittCoding_TwoDimensional;
    options.columns = out.width;
    options.rows = out.height;
    options.endOfBlock = false;
    options.blackIs1 = true;
    PrCcittDecoder* mmr = nullptr;
    PrStatus status = prCcittDecoderCreate(data, &options, &mmr);
    if (status != PrStatus_Ok)
        return PrStatus_InvalidData;
    for (uint32_t y = 0; y < out.height; ++y) {
        status = prCcittDecoderReadRow(mmr, out.bytes + size_t(y) * out.stride);
        if (status != PrStatus_Ok) {
            // Data that ends between rows ends the region: the rows below stay white.
            if (status == PrStatus_NotFound)
                status = PrStatus_Truncated;
            break;
        }
    }
    *used = prCcittDecoderReadEnd(mmr);
    prCcittDecoderDestroy(mmr);
    return status;
}

void jbig2RefinementDecode(PrCodingMqDecoder& decoder, PrCodingMqContext* contexts, const Jbig2RefinementParams& params,
        Jbig2Bitmap& out) {
    const Jbig2Bitmap& reference = *params.reference;
    const int64_t dx = params.referenceDx;
    const int64_t dy = params.referenceDy;
    const bool first = params.templateIndex == 0;
    // The context of typical prediction (T.88, 6.3.5.6) has only the reference's pixel at the pixel's place.
    const uint32_t typicalContext = first ? 0x100 : 0x080;
    uint32_t typical = 0;
    for (uint32_t y = 0; y < out.height; ++y) {
        if (params.typicalPrediction)
            typical ^= prCodingMqDecode(&decoder, &contexts[typicalContext]);
        const int64_t ry = int64_t(y) - dy;
        for (uint32_t x = 0; x < out.width; ++x) {
            const int64_t rx = int64_t(x) - dx;
            if (typical != 0) {
                // A pixel whose reference neighbourhood is all one color takes that color without a decode.
                const uint32_t center = jbig2BitmapPixel(reference, rx, ry);
                bool same = true;
                for (int64_t ny = -1; same && ny <= 1; ++ny) {
                    for (int64_t nx = -1; same && nx <= 1; ++nx)
                        same = jbig2BitmapPixel(reference, rx + nx, ry + ny) == center;
                }
                if (same) {
                    if (center != 0)
                        jbig2BitmapSet(out, x, y);
                    continue;
                }
            }
            uint32_t context = 0;
            if (first) {
                context = jbig2BitmapPixel(out, int64_t(x) - 1, y) | jbig2BitmapPixel(out, int64_t(x) + 1, int64_t(y) - 1) << 1 |
                    jbig2BitmapPixel(out, x, int64_t(y) - 1) << 2 |
                    jbig2BitmapPixel(out, int64_t(x) + params.adaptive[0], int64_t(y) + params.adaptive[1]) << 3 |
                    jbig2BitmapPixel(reference, rx + 1, ry + 1) << 4 | jbig2BitmapPixel(reference, rx, ry + 1) << 5 |
                    jbig2BitmapPixel(reference, rx - 1, ry + 1) << 6 | jbig2BitmapPixel(reference, rx + 1, ry) << 7 |
                    jbig2BitmapPixel(reference, rx, ry) << 8 | jbig2BitmapPixel(reference, rx - 1, ry) << 9 |
                    jbig2BitmapPixel(reference, rx + 1, ry - 1) << 10 | jbig2BitmapPixel(reference, rx, ry - 1) << 11 |
                    jbig2BitmapPixel(reference, rx + params.adaptive[2], ry + params.adaptive[3]) << 12;
            } else {
                context = jbig2BitmapPixel(out, int64_t(x) - 1, y) | jbig2BitmapPixel(out, int64_t(x) + 1, int64_t(y) - 1) << 1 |
                    jbig2BitmapPixel(out, x, int64_t(y) - 1) << 2 | jbig2BitmapPixel(out, int64_t(x) - 1, int64_t(y) - 1) << 3 |
                    jbig2BitmapPixel(reference, rx + 1, ry + 1) << 4 | jbig2BitmapPixel(reference, rx, ry + 1) << 5 |
                    jbig2BitmapPixel(reference, rx + 1, ry) << 6 | jbig2BitmapPixel(reference, rx, ry) << 7 |
                    jbig2BitmapPixel(reference, rx - 1, ry) << 8 | jbig2BitmapPixel(reference, rx, ry - 1) << 9;
            }
            if (prCodingMqDecode(&decoder, &contexts[context]) != 0)
                jbig2BitmapSet(out, x, y);
        }
    }
}

} // namespace pr_impl
