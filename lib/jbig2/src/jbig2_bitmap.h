// JBIG2's bitmaps (T.88, 4.2), the budget of their resources, and the bits that its Huffman coding and MMR read.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/jbig2.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What a decoder has spent against its limits: the bytes of the bitmaps that it holds and the pixels that it has
// decoded. Once a bitmap would pass a limit, `exceeded` is set and the decode fails with Limit.
struct Jbig2Budget {
    PrJbig2Limits limits;
    uint64_t heldBytes;
    uint64_t work;
    bool exceeded;
};

// Spends `pixels` of work. Returns false, and sets `exceeded`, past the limit.
bool jbig2BudgetWork(Jbig2Budget& budget, uint64_t pixels);

// Holds `bytes` more. Returns false, and sets `exceeded`, past the limit, holding nothing more.
bool jbig2BudgetHold(Jbig2Budget& budget, uint64_t bytes);

// Releases `bytes` that jbig2BudgetHold held.
void jbig2BudgetRelease(Jbig2Budget& budget, uint64_t bytes);

// A bitmap: a bit for each pixel, 1 for black, the first pixel of a row in the high bit of its first byte, and each row
// filled out to a byte with 0 bits. An empty bitmap has no bytes.
struct Jbig2Bitmap {
    uint8_t* PR_NULLABLE bytes;
    uint32_t width;
    uint32_t height;
    uint32_t stride;        // in bytes
};

// The combination operators of regions with pages and of symbols with regions (T.88, 7.4.1.5 and 6.4.5).
enum {
    Jbig2Combination_Or,
    Jbig2Combination_And,
    Jbig2Combination_Xor,
    Jbig2Combination_Xnor,
    Jbig2Combination_Replace,
};
typedef uint8_t Jbig2Combination;

// Creates a bitmap of `width` × `height` white pixels in `*out`. Returns false, with `*out` empty, if the bitmap would
// pass the budget's limits.
bool jbig2BitmapCreate(Jbig2Budget& budget, uint32_t width, uint32_t height, Jbig2Bitmap* out);

// Frees the bitmap's bytes, and empties it.
void jbig2BitmapReset(Jbig2Budget& budget, Jbig2Bitmap& bitmap);

// Returns the pixel at (x, y), or 0 outside the bitmap.
inline uint32_t jbig2BitmapPixel(const Jbig2Bitmap& bitmap, int64_t x, int64_t y) {
    if (x < 0 || y < 0 || x >= int64_t(bitmap.width) || y >= int64_t(bitmap.height))
        return 0;
    return uint32_t(bitmap.bytes[size_t(y) * bitmap.stride + size_t(x >> 3)] >> (7 - (x & 7))) & 1u;
}

// Makes the pixel at (x, y) black. The pixel is inside the bitmap.
inline void jbig2BitmapSet(Jbig2Bitmap& bitmap, uint32_t x, uint32_t y) {
    bitmap.bytes[size_t(y) * bitmap.stride + (x >> 3)] |= uint8_t(0x80u >> (x & 7));
}

// Sets every pixel of the bitmap to `value`.
void jbig2BitmapFill(Jbig2Bitmap& bitmap, uint32_t value);

// Combines `source` into `target` with its top left at (x, y), by `operation`. The pixels of `source` outside `target`
// are clipped.
void jbig2BitmapCompose(Jbig2Bitmap& target, const Jbig2Bitmap& source, int64_t x, int64_t y,
    Jbig2Combination operation);

// Copies the `width` × `height` pixels of `source` from (x, y) into a new bitmap. Pixels outside `source` are white.
// Returns false past the budget's limits.
bool jbig2BitmapCopy(Jbig2Budget& budget, const Jbig2Bitmap& source, int64_t x, int64_t y, uint32_t width,
    uint32_t height, Jbig2Bitmap* out);

// Makes `bitmap` `height` rows tall, keeping its rows and filling new ones with `value`. Returns false past the
// budget's limits.
bool jbig2BitmapGrow(Jbig2Budget& budget, Jbig2Bitmap& bitmap, uint32_t height, uint32_t value);

// A position in bytes, in bits from the first byte's most significant bit, which the Huffman coding and MMR read. A
// read past the end reads zeros and sets `overrun`.
struct Jbig2Bits {
    const uint8_t* PR_NULLABLE data;
    size_t size;            // in bytes
    uint64_t position;      // in bits
    bool overrun;
};

// Reads an unsigned number of `count` bits, at most 32, most significant first.
uint32_t jbig2BitsRead(Jbig2Bits& bits, uint32_t count);

// Moves to the next byte, unless the position is at one.
void jbig2BitsAlign(Jbig2Bits& bits);

// The bytes from the position, which is at a byte, to the end.
PrByteView jbig2BitsRest(const Jbig2Bits& bits);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
