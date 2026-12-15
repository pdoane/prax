// JBIG2's pattern dictionaries (T.88, 6.7 and 7.4.4) and halftone regions (6.6 and 7.4.5), which render a gray-scale
// image with their patterns.

#include "jbig2/src/jbig2_halftone.h"

#include "pr/mem.h"

#include "jbig2/src/jbig2_generic.h"

namespace pr_impl {

namespace {

// Decodes a generic region of `width` × `height` from `data`, arithmetically with `mq` and `contexts`, or with MMR from
// `*rest`, which moves past it.
PrStatus decodePlane(PrCodingMqDecoder* PR_NULLABLE mq, PrCodingMqContext* PR_NULLABLE contexts,
        const Jbig2GenericParams& params, PrByteView* rest, Jbig2Bitmap& out) {
    if (mq != nullptr) {
        jbig2GenericDecode(*mq, contexts, params, out);
        return PrStatus_Ok;
    }
    size_t used = 0;
    const PrStatus status = jbig2GenericDecodeMmr(*rest, out, &used);
    *rest = PrByteView(rest->data + used, rest->size - used);
    return status;
}

// Returns ceil(log2(count)).
uint32_t bitsFor(uint64_t count) {
    uint32_t bits = 0;
    while ((uint64_t(1) << bits) < count)
        ++bits;
    return bits;
}

} // namespace

PrStatus jbig2PatternDictionaryDecode(Jbig2Context& context, PrByteView data, Jbig2Patterns* out) {
    *out = Jbig2Patterns{};
    if (data.size < 7)
        return PrStatus_Truncated;
    const uint32_t flags = data.data[0];
    const bool mmr = (flags & 1) != 0;
    const uint8_t templateIndex = uint8_t((flags >> 1) & 3);
    const uint32_t width = data.data[1];
    const uint32_t height = data.data[2];
    const uint32_t grayMax = uint32_t(data.data[3]) << 24 | uint32_t(data.data[4]) << 16 |
        uint32_t(data.data[5]) << 8 | data.data[6];
    const uint64_t count = uint64_t(grayMax) + 1;
    if (width == 0 || height == 0)
        return PrStatus_InvalidData;
    // The patterns code side by side in one collective bitmap (T.88, 6.7.5).
    const uint64_t collectiveWidth = count * width;
    if (collectiveWidth > 0xFFFFFFFFu || collectiveWidth * height > context.budget.limits.pixels)
        return PrStatus_Limit;
    Jbig2Bitmap collective{};
    if (!jbig2BitmapCreate(context.budget, uint32_t(collectiveWidth), height, &collective) ||
            !jbig2BudgetWork(context.budget, collectiveWidth * height)) {
        jbig2BitmapReset(context.budget, collective);
        return PrStatus_Limit;
    }
    PrByteView rest(data.data + 7, data.size - 7);
    Jbig2GenericParams params{
        .templateIndex = templateIndex,
        .adaptive = {int16_t(-int32_t(width)), 0, -3, -1, 2, -2, -2, -2},
    };
    PrStatus status = PrStatus_Ok;
    if (mmr) {
        status = decodePlane(nullptr, nullptr, params, &rest, collective);
    } else {
        PrCodingMqContext* contexts = static_cast<PrCodingMqContext*>(prMemoryAllocZeroed(kJbig2GenericContexts));
        PrCodingMqDecoder mq{};
        prCodingMqDecoderInit(&mq, rest);
        status = decodePlane(&mq, contexts, params, &rest, collective);
        prMemoryFree(contexts);
    }
    if (status == PrStatus_Ok || status == PrStatus_Truncated || status == PrStatus_InvalidData) {
        const PrStatus decoded = status;
        if (!jbig2BudgetHold(context.budget, count * sizeof(Jbig2Bitmap))) {
            status = PrStatus_Limit;
        } else {
            out->bitmaps.reserveExact(uint32_t(count));
            out->width = width;
            out->height = height;
            for (uint32_t i = 0; i < count; ++i) {
                Jbig2Bitmap& pattern = out->bitmaps.emplace();
                if (!jbig2BitmapCopy(context.budget, collective, int64_t(i) * width, 0, width, height, &pattern)) {
                    --out->bitmaps.count;
                    status = PrStatus_Limit;
                    break;
                }
            }
            if (status != PrStatus_Limit)
                status = decoded;
        }
    }
    jbig2BitmapReset(context.budget, collective);
    return status;
}

void jbig2PatternsReset(Jbig2Context& context, Jbig2Patterns& patterns) {
    for (Jbig2Bitmap& pattern : patterns.bitmaps)
        jbig2BitmapReset(context.budget, pattern);
    jbig2BudgetRelease(context.budget, uint64_t(patterns.bitmaps.capacity) * sizeof(Jbig2Bitmap));
    patterns.bitmaps.reset();
    patterns = Jbig2Patterns{};
}

PrStatus jbig2HalftoneRegionDecode(Jbig2Context& context, PrByteView data, const Jbig2Patterns& patterns, Jbig2Bitmap& region) {
    if (data.size < 21)
        return PrStatus_Truncated;
    Jbig2Bits bits{data.data, data.size, 0, false};
    const uint32_t flags = jbig2BitsRead(bits, 8);
    const bool mmr = (flags & 1) != 0;
    const uint8_t templateIndex = uint8_t((flags >> 1) & 3);
    const bool enableSkip = (flags & 8) != 0;
    const Jbig2Combination combination = Jbig2Combination((flags >> 4) & 7);
    const uint32_t defaultPixel = (flags >> 7) & 1;
    const uint32_t gridWidth = jbig2BitsRead(bits, 32);
    const uint32_t gridHeight = jbig2BitsRead(bits, 32);
    const int64_t gridX = int32_t(jbig2BitsRead(bits, 32));
    const int64_t gridY = int32_t(jbig2BitsRead(bits, 32));
    const int64_t vectorX = jbig2BitsRead(bits, 16);
    const int64_t vectorY = jbig2BitsRead(bits, 16);
    if (combination > Jbig2Combination_Replace || patterns.bitmaps.count == 0)
        return PrStatus_InvalidData;
    jbig2BitmapFill(region, defaultPixel);
    const uint64_t cells = uint64_t(gridWidth) * gridHeight;
    if (cells > context.budget.limits.pixels)
        return PrStatus_Limit;

    // The cell (m, n) of the grid, row m and column n, places its pattern at the grid's origin and vectors (T.88,
    // 6.6.5.2), in 1/256 of a pixel.
    auto cellX = [&](uint32_t m, uint32_t n) { return (gridX + int64_t(m) * vectorY + int64_t(n) * vectorX) >> 8; };
    auto cellY = [&](uint32_t m, uint32_t n) { return (gridY + int64_t(m) * vectorX - int64_t(n) * vectorY) >> 8; };

    // The cells whose patterns fall outside the region, which the gray-scale image skips (T.88, 6.6.5.1).
    Jbig2Bitmap skip{};
    if (!jbig2BitmapCreate(context.budget, gridWidth, gridHeight, &skip))
        return PrStatus_Limit;
    if (enableSkip) {
        for (uint32_t m = 0; m < gridHeight; ++m) {
            for (uint32_t n = 0; n < gridWidth; ++n) {
                const int64_t x = cellX(m, n);
                const int64_t y = cellY(m, n);
                if (x + patterns.width <= 0 || x >= int64_t(region.width) || y + patterns.height <= 0 ||
                        y >= int64_t(region.height))
                    jbig2BitmapSet(skip, n, m);
            }
        }
    }

    // The gray-scale image (T.88, Annex C.5): its bitplanes, most significant first, each coded as a generic region and
    // Gray-coded against the one above it.
    const uint32_t planeCount = bitsFor(patterns.bitmaps.count);
    Jbig2Bitmap planes[2] = {};
    RawArray<uint32_t> grays;
    PrStatus status = PrStatus_Ok;
    const bool held = jbig2BudgetHold(context.budget, cells * sizeof(uint32_t));
    if (!held || !jbig2BitmapCreate(context.budget, gridWidth, gridHeight, &planes[0]) ||
            !jbig2BitmapCreate(context.budget, gridWidth, gridHeight, &planes[1]) ||
            !jbig2BudgetWork(context.budget, cells * (planeCount + 1))) {
        status = PrStatus_Limit;
    }
    PrCodingMqContext* contexts = nullptr;
    PrCodingMqDecoder mq{};
    PrByteView rest = jbig2BitsRest(bits);
    if (status == PrStatus_Ok) {
        grays.resizeZeroed(uint32_t(cells));
        if (!mmr) {
            contexts = static_cast<PrCodingMqContext*>(prMemoryAllocZeroed(kJbig2GenericContexts));
            prCodingMqDecoderInit(&mq, rest);
        }
    }
    const Jbig2GenericParams params{
        .templateIndex = templateIndex,
        .adaptive = {int16_t(templateIndex <= 1 ? 3 : 2), -1, -3, -1, 2, -2, -2, -2},
        .skip = enableSkip ? &skip : nullptr,
    };
    for (uint32_t plane = planeCount; status == PrStatus_Ok && plane-- > 0;) {
        Jbig2Bitmap& current = planes[plane & 1];
        const Jbig2Bitmap& above = planes[(plane + 1) & 1];
        jbig2BitmapFill(current, 0);
        status = decodePlane(mmr ? nullptr : &mq, contexts, params, &rest, current);
        if (status != PrStatus_Ok && status != PrStatus_Truncated && status != PrStatus_InvalidData)
            break;
        if (plane + 1 < planeCount) {
            for (size_t i = 0; i < size_t(current.stride) * current.height; ++i)
                current.bytes[i] ^= above.bytes[i];
        }
        for (uint32_t m = 0; m < gridHeight; ++m) {
            for (uint32_t n = 0; n < gridWidth; ++n)
                grays.data[size_t(m) * gridWidth + n] |= jbig2BitmapPixel(current, n, m) << plane;
        }
        if (status != PrStatus_Ok)
            break;
    }
    // The patterns of the cells' gray values, past the last pattern the last.
    if (status == PrStatus_Ok || status == PrStatus_Truncated || status == PrStatus_InvalidData) {
        for (uint32_t m = 0; m < gridHeight; ++m) {
            for (uint32_t n = 0; n < gridWidth; ++n) {
                if (enableSkip && jbig2BitmapPixel(skip, n, m) != 0)
                    continue;
                uint32_t gray = grays.data[size_t(m) * gridWidth + n];
                if (gray >= patterns.bitmaps.count)
                    gray = patterns.bitmaps.count - 1;
                jbig2BitmapCompose(region, patterns.bitmaps.data[gray], cellX(m, n), cellY(m, n), combination);
            }
        }
    }
    if (held)
        jbig2BudgetRelease(context.budget, cells * sizeof(uint32_t));
    grays.reset();
    prMemoryFree(contexts);
    jbig2BitmapReset(context.budget, planes[0]);
    jbig2BitmapReset(context.budget, planes[1]);
    jbig2BitmapReset(context.budget, skip);
    return status;
}

} // namespace pr_impl
