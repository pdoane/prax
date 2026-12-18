// JBIG2's bitmaps, the budget of their resources, and its bits.

#include "jbig2/src/jbig2_bitmap.h"

#include "pr/align.h"
#include "pr/mem.h"
#include "pr/memory.h"

namespace pr_impl {

namespace {

// Returns the 8 pixels of `row`, of `bytes` bytes, from pixel `at`, which may be negative, as a byte. Pixels outside
// the row are 0.
uint32_t rowByte(const uint8_t* row, uint32_t bytes, int64_t at) {
    if (at <= -8 || at >= int64_t(bytes) * 8)
        return 0;
    if (at < 0)
        return uint32_t(row[0]) >> uint32_t(-at);
    const uint32_t index = uint32_t(at >> 3);
    const uint32_t shift = uint32_t(at & 7);
    uint32_t value = uint32_t(row[index]) << shift;
    if (shift != 0 && index + 1 < bytes)
        value |= uint32_t(row[index + 1]) >> (8 - shift);
    return value & 0xFF;
}

uint32_t combine(uint32_t target, uint32_t source, Jbig2Combination operation) {
    switch (operation) {
        case Jbig2Combination_Or:
            return target | source;
        case Jbig2Combination_And:
            return target & source;
        case Jbig2Combination_Xor:
            return target ^ source;
        case Jbig2Combination_Xnor:
            return ~(target ^ source);
        default:
            return source;
    }
}

} // namespace

bool jbig2BudgetWork(Jbig2Budget& budget, uint64_t pixels) {
    budget.work += pixels;
    if (budget.work > budget.limits.work)
        budget.exceeded = true;
    return !budget.exceeded;
}

bool jbig2BudgetHold(Jbig2Budget& budget, uint64_t bytes) {
    if (budget.heldBytes + bytes > budget.limits.workingBytes) {
        budget.exceeded = true;
        return false;
    }
    budget.heldBytes += bytes;
    return true;
}

void jbig2BudgetRelease(Jbig2Budget& budget, uint64_t bytes) {
    budget.heldBytes -= bytes;
}

bool jbig2BitmapCreate(Jbig2Budget& budget, uint32_t width, uint32_t height, Jbig2Bitmap* out) {
    *out = Jbig2Bitmap{};
    const uint64_t pixels = uint64_t(width) * height;
    const uint64_t stride = (uint64_t(width) + 7) / 8;
    const uint64_t bytes = stride * height;
    if (pixels > budget.limits.pixels) {
        budget.exceeded = true;
        return false;
    }
    if (!jbig2BudgetHold(budget, bytes))
        return false;
    out->width = width;
    out->height = height;
    out->stride = uint32_t(stride);
    if (bytes != 0)
        out->bytes = static_cast<uint8_t*>(prMemoryAllocZeroed(size_t(bytes)));
    return true;
}

void jbig2BitmapReset(Jbig2Budget& budget, Jbig2Bitmap& bitmap) {
    jbig2BudgetRelease(budget, uint64_t(bitmap.stride) * bitmap.height);
    prMemoryFree(bitmap.bytes);
    bitmap = Jbig2Bitmap{};
}

void jbig2BitmapFill(Jbig2Bitmap& bitmap, uint32_t value) {
    if (bitmap.bytes == nullptr)
        return;
    prMemFill(bitmap.bytes, value != 0 ? 0xFF : 0x00, size_t(bitmap.stride) * bitmap.height);
    // The bits past the last pixel of each row stay 0.
    if (value != 0 && (bitmap.width & 7) != 0) {
        const uint8_t mask = uint8_t(0xFF00u >> (bitmap.width & 7));
        for (uint32_t y = 0; y < bitmap.height; ++y)
            bitmap.bytes[size_t(y) * bitmap.stride + bitmap.stride - 1] &= mask;
    }
}

void jbig2BitmapCompose(Jbig2Bitmap& target, const Jbig2Bitmap& source, int64_t x, int64_t y,
        Jbig2Combination operation) {
    const int64_t left = x > 0 ? x : 0;
    const int64_t right = x + source.width < int64_t(target.width) ? x + source.width : int64_t(target.width);
    const int64_t top = y > 0 ? y : 0;
    const int64_t bottom = y + source.height < int64_t(target.height) ? y + source.height : int64_t(target.height);
    if (left >= right || top >= bottom)
        return;
    const uint32_t firstByte = uint32_t(left >> 3);
    const uint32_t lastByte = uint32_t((right - 1) >> 3);
    for (int64_t row = top; row < bottom; ++row) {
        const uint8_t* from = source.bytes + size_t(row - y) * source.stride;
        uint8_t* to = target.bytes + size_t(row) * target.stride;
        for (uint32_t at = firstByte; at <= lastByte; ++at) {
            uint32_t mask = 0xFF;
            if (at == firstByte)
                mask &= 0xFFu >> (left & 7);
            if (at == lastByte)
                mask &= (0xFF00u >> (((right - 1) & 7) + 1)) & 0xFF;
            const uint32_t value = rowByte(from, source.stride, int64_t(at) * 8 - x);
            const uint32_t combined = combine(to[at], value, operation);
            to[at] = uint8_t((to[at] & ~mask) | (combined & mask));
        }
    }
}

bool jbig2BitmapCopy(Jbig2Budget& budget, const Jbig2Bitmap& source, int64_t x, int64_t y, uint32_t width,
        uint32_t height, Jbig2Bitmap* out) {
    if (!jbig2BitmapCreate(budget, width, height, out))
        return false;
    jbig2BitmapCompose(*out, source, -x, -y, Jbig2Combination_Replace);
    return true;
}

bool jbig2BitmapGrow(Jbig2Budget& budget, Jbig2Bitmap& bitmap, uint32_t height, uint32_t value) {
    if (height <= bitmap.height)
        return true;
    Jbig2Bitmap grown{};
    if (!jbig2BitmapCreate(budget, bitmap.width, height, &grown))
        return false;
    jbig2BitmapFill(grown, value);
    if (bitmap.bytes != nullptr)
        prMemCopy(grown.bytes, bitmap.bytes, size_t(bitmap.stride) * bitmap.height);
    jbig2BitmapReset(budget, bitmap);
    bitmap = grown;
    return true;
}

uint32_t jbig2BitsRead(Jbig2Bits& bits, uint32_t count) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t byte = bits.position >> 3;
        uint32_t bit = 0;
        if (byte < bits.size)
            bit = uint32_t(bits.data[byte] >> (7 - (bits.position & 7))) & 1u;
        else
            bits.overrun = true;
        value = value << 1 | bit;
        ++bits.position;
    }
    return value;
}

void jbig2BitsAlign(Jbig2Bits& bits) {
    bits.position = alignUp(bits.position, uint64_t(8));
}

PrByteView jbig2BitsRest(const Jbig2Bits& bits) {
    const uint64_t byte = bits.position >> 3;
    if (byte >= bits.size)
        return PrByteView{nullptr, 0};
    return PrByteView{bits.data + byte, size_t(bits.size - byte)};
}

} // namespace pr_impl
