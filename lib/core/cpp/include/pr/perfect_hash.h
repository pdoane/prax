// Perfect hashes: lookups over a fixed set of names or integer keys.
//
// tools/gen/perfect_hash.py generates each table: a perfect hash over the set, and for names, the names in one blob. A
// lookup hashes the text or the key once and reads the one entry that the hash selects. Two texts can share a hash, so
// the lookup then compares the name of that entry against the text.

#pragma once

#include "pr/ascii.h"
#include "pr/base.h"
#include "pr/bit_cast.h"
#include "pr/mem.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr {

// Returns the text at `index` of `blob`, whose texts start at the offsets in `at`. `at` has one more entry than the
// blob has texts.
template <typename Offset>
inline PrStringView perfectHashText(const char* blob, const Offset* PR_NONNULL at, uint32_t index) {
    return PrStringView{blob + at[index], size_t(at[index + 1] - at[index])};
}

// Returns the `size` bytes at `text` in the low bytes of the result, with zeros above them. `size` must be below eight.
// The reads overlap and stay inside the text, and a byte that two reads cover has the same value in each.
constexpr uint64_t perfectHashWordPart(const char* text, size_t size) {
    if (size >= 4)
        return uint64_t(loadUnaligned<uint32_t>(text)) |
            (uint64_t(loadUnaligned<uint32_t>(text + size - 4)) << (8 * (size - 4)));
    if (size == 0)
        return 0;
    return uint64_t(uint8_t(text[0])) | (uint64_t(uint8_t(text[size >> 1])) << (8 * (size >> 1))) |
        (uint64_t(uint8_t(text[size - 1])) << (8 * (size - 1)));
}

// Returns a mask with the low `size` bytes set and zeros above them. `size` must be eight or fewer.
constexpr uint64_t perfectHashWordMask(size_t size) {
    return size == 8 ? ~uint64_t(0) : (uint64_t(1) << (8 * size)) - 1;
}

// Returns `word` with every ASCII uppercase byte folded to lowercase. A byte is uppercase if adding 0x3f carries into
// the high bit and adding 0x25 does not, which is 0x41 through 0x5A. Only the low seven bits go into either sum, so the
// carry of each byte stays inside that byte.
constexpr uint64_t perfectHashFold(uint64_t word) {
    uint64_t low = word & 0x7f7f7f7f7f7f7f7full;
    uint64_t upper = (low + 0x3f3f3f3f3f3f3f3full) & ~(low + 0x2525252525252525ull) & ~word & 0x8080808080808080ull;
    return word | (upper >> 2);
}

// Returns `hash` with its bits mixed by the 64-bit finalizer of MurmurHash3.
constexpr uint64_t perfectHashMix(uint64_t hash) {
    hash ^= hash >> 33;
    hash *= 0xff51afd7ed558ccdull;
    hash ^= hash >> 29;
    hash *= 0xc4ceb9fe1a85ec53ull;
    hash ^= hash >> 32;
    return hash;
}

// Returns the slot of `hash`: its low half moved by the displacement of the bucket that its high half picks, by a
// stride of its own, so that the members of one bucket move apart. The masks are the counts of buckets and slots less
// one.
template <typename Displacement>
constexpr uint32_t perfectHashSlot(uint64_t hash, const Displacement* PR_NONNULL displace, uint32_t bucketMask,
        uint32_t slotMask) {
    uint32_t high = uint32_t(hash >> 32);
    return (uint32_t(hash) + uint32_t(displace[high & bucketMask]) * (high | 1)) & slotMask;
}

// Returns the hash of the `size` bytes at `text` with `seed`, and writes the first eight bytes, or all of a shorter
// text, to `*word`. The low half of the hash selects the slot, and the high half selects the displacement.
constexpr uint64_t perfectHash(const char* text, size_t size, uint64_t seed, uint64_t* word) {
    uint64_t hash = seed ^ size;
    if (size < 8) {
        *word = perfectHashWordPart(text, size);
        return perfectHashMix(hash ^ *word);
    }
    *word = loadUnaligned<uint64_t>(text);
    const char* last = text + size - 8;
    for (; text < last; text += 8)
        hash = perfectHashMix(hash ^ loadUnaligned<uint64_t>(text));
    return perfectHashMix(hash ^ loadUnaligned<uint64_t>(last));
}

// Computes perfectHash over the text with ASCII case folded. The word that it writes is folded too.
constexpr uint64_t perfectHashLower(const char* text, size_t size, uint64_t seed, uint64_t* word) {
    uint64_t hash = seed ^ size;
    if (size < 8) {
        *word = perfectHashFold(perfectHashWordPart(text, size));
        return perfectHashMix(hash ^ *word);
    }
    *word = perfectHashFold(loadUnaligned<uint64_t>(text));
    const char* last = text + size - 8;
    for (; text < last; text += 8)
        hash = perfectHashMix(hash ^ perfectHashFold(loadUnaligned<uint64_t>(text)));
    return perfectHashMix(hash ^ perfectHashFold(loadUnaligned<uint64_t>(last)));
}

// The seed for hashing a name outside the generated tables, such as an author-defined name that is looked up by its
// hash.
constexpr uint64_t kPerfectHashSeed = 0x9e3779b97f4a7c15ull;

// Overloads of perfectHash and perfectHashLower for callers that need only the hash.
constexpr uint64_t perfectHash(const char* text, size_t size, uint64_t seed) {
    uint64_t word;
    return perfectHash(text, size, seed, &word);
}
constexpr uint64_t perfectHashLower(const char* text, size_t size, uint64_t seed) {
    uint64_t word;
    return perfectHashLower(text, size, seed, &word);
}

// Returns true if `name` equals `text`, whose first eight bytes are in `word`. `name` is an entry of a generated blob.
// Eight bytes of padding follow the last name of a blob, so a full word can be read from any name.
inline bool perfectHashEquals(PrStringView name, PrStringView text, uint64_t word) {
    if (name.size != text.size)
        return false;
    if (text.size <= 8)
        return ((loadUnaligned<uint64_t>(name.data) ^ word) & perfectHashWordMask(text.size)) == 0;
    return prMemEquals(name.data, text.data, text.size);
}

// Returns true if `name` equals `text` with ASCII case folded. `word` holds the folded first eight bytes of `text`,
// which perfectHashLower writes. `name` is lowercase, because the generator writes the names of such a table in
// lowercase.
inline bool perfectHashEqualsLower(PrStringView name, PrStringView text, uint64_t word) {
    if (name.size != text.size)
        return false;
    if (text.size <= 8)
        return ((loadUnaligned<uint64_t>(name.data) ^ word) & perfectHashWordMask(text.size)) == 0;
    return prAsciiEqualsFold(text, name);
}

} // namespace pr

PR_ASSUME_NONNULL_END
