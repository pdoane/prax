// Unicode normalization.
//
// Decomposition, canonical ordering and canonical composition are those of The Unicode Standard, section 3.11, and the
// Hangul syllables decompose and compose by the algorithm of section 3.12.

#include "pr/unicode_normalization.h"
#include "unicode/src/unicode_normalization.h"

#include "pr/mem.h"
#include "pr/sort.h"
#include "pr/text_buffer.h"
#include "pr/unicode.h"
#include "pr/utf8.h"

namespace pr_impl {
namespace {

// The Hangul syllables, each a leading consonant, a vowel and an optional trailing consonant.
constexpr uint32_t kSyllableFirst = 0xac00;
constexpr uint32_t kLeadFirst = 0x1100;
constexpr uint32_t kVowelFirst = 0x1161;
constexpr uint32_t kTrailBase = 0x11a7;     // one before the first trailing consonant
constexpr uint32_t kLeadCount = 19;
constexpr uint32_t kVowelCount = 21;
constexpr uint32_t kTrailCount = 28;        // the trailing consonants, and their absence
constexpr uint32_t kSyllablesPerLead = kVowelCount * kTrailCount;
constexpr uint32_t kSyllableCount = kLeadCount * kSyllablesPerLead;

// Code points below these neither decompose nor follow anything that they compose with, so text made only of them is in
// every canonical form, or every form.
constexpr uint32_t kFirstChanging = 0xc0;
constexpr uint32_t kFirstCompatibilityChanging = 0xa0;

// The absent index of a starter.
constexpr uint32_t kStarterNone = UINT32_MAX;

bool isCompatibility(PrUnicodeNormalForm form) {
    return form == PrUnicodeNormalForm_Nfkd || form == PrUnicodeNormalForm_Nfkc;
}

bool isUnchanging(const uint32_t* PR_NULLABLE codePoints, uint32_t count, PrUnicodeNormalForm form) {
    uint32_t first = isCompatibility(form) ? kFirstCompatibilityChanging : kFirstChanging;
    for (uint32_t i = 0; i < count; ++i) {
        if (codePoints[i] >= first)
            return false;
    }
    return true;
}

void appendDecomposition(RawArray<uint32_t>* out, uint32_t codePoint, bool compatibility) {
    if (codePoint - kSyllableFirst < kSyllableCount) {
        uint32_t index = codePoint - kSyllableFirst;
        out->push(kLeadFirst + index / kSyllablesPerLead);
        out->push(kVowelFirst + index % kSyllablesPerLead / kTrailCount);
        if (index % kTrailCount != 0)
            out->push(kTrailBase + index % kTrailCount);
        return;
    }
    const uint32_t* parts = nullptr;
    uint32_t count = 0;
    if (compatibility)
        count = unicodeCompatibilityDecomposition(codePoint, &parts);
    else
        count = unicodeDecomposition(codePoint, &parts);
    if (count == 0)
        out->push(codePoint);
    else
        out->append(parts, count);
}

// The number of code points that a code point decomposes into, itself alone if it does not decompose.
uint32_t decompositionLength(uint32_t codePoint, bool compatibility) {
    if (codePoint - kSyllableFirst < kSyllableCount)
        return (codePoint - kSyllableFirst) % kTrailCount != 0 ? 3 : 2;
    const uint32_t* parts = nullptr;
    uint32_t count = 0;
    if (compatibility)
        count = unicodeCompatibilityDecomposition(codePoint, &parts);
    else
        count = unicodeDecomposition(codePoint, &parts);
    return count != 0 ? count : 1;
}

// Sorts each run of non-starters by combining class, keeping the order of code points of the same class.
void reorder(RawArray<uint32_t>* text) {
    uint32_t i = 0;
    while (i < text->count) {
        if (prUnicodeCombiningClass(text->data[i]) == 0) {
            ++i;
            continue;
        }
        uint32_t start = i;
        while (i < text->count && prUnicodeCombiningClass(text->data[i]) != 0)
            ++i;
        stableSortItems(Span<uint32_t>(text->data + start, i - start),
            [](uint32_t a, uint32_t b) { return prUnicodeCombiningClass(a) < prUnicodeCombiningClass(b); });
    }
}

bool composes(uint32_t first, uint32_t second, uint32_t* composite) {
    if (first - kLeadFirst < kLeadCount && second - kVowelFirst < kVowelCount) {
        *composite = kSyllableFirst + ((first - kLeadFirst) * kVowelCount + second - kVowelFirst) * kTrailCount;
        return true;
    }
    if (first - kSyllableFirst < kSyllableCount && (first - kSyllableFirst) % kTrailCount == 0 &&
            second - kTrailBase - 1 < kTrailCount - 1) {
        *composite = first + second - kTrailBase;
        return true;
    }
    return unicodeComposition(first, second, composite);
}

// Composes each code point that is not blocked from the last starter with it, in canonically ordered text. A code point
// is blocked if a code point between them has a combining class of zero or of at least its own. In ordered text, the
// last code point kept carries the highest class between them.
void compose(RawArray<uint32_t>* text) {
    uint32_t starter = kStarterNone;
    uint8_t lastCombining = 0;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < text->count; ++i) {
        uint32_t codePoint = text->data[i];
        uint8_t combining = prUnicodeCombiningClass(codePoint);
        uint32_t composite;
        if (starter != kStarterNone && (lastCombining == 0 || lastCombining < combining) &&
                composes(text->data[starter], codePoint, &composite)) {
            text->data[starter] = composite;
            continue;
        }
        if (combining == 0)
            starter = kept;
        lastCombining = combining;
        text->data[kept++] = codePoint;
    }
    text->count = kept;
}

// Writes the full canonical decomposition of `codePoint` to `out` and returns its length.
uint32_t decompose(uint32_t codePoint, uint32_t out[kPrUnicodeDecompositionMax]) {
    if ((prUnicodeFlags(codePoint) & PrUnicodeFlag_CanonicalDecomposition) == 0) {
        out[0] = codePoint;
        return 1;
    }
    if (codePoint - kSyllableFirst < kSyllableCount) {
        uint32_t index = codePoint - kSyllableFirst;
        out[0] = kLeadFirst + index / kSyllablesPerLead;
        out[1] = kVowelFirst + index % kSyllablesPerLead / kTrailCount;
        out[2] = kTrailBase + index % kTrailCount;
        return index % kTrailCount != 0 ? 3 : 2;
    }
    const uint32_t* parts = nullptr;
    uint32_t count = unicodeDecomposition(codePoint, &parts);
    if (count == 0) {
        out[0] = codePoint;
        return 1;
    }
    PR_ASSERT(count <= kPrUnicodeDecompositionMax);
    prMemCopy(out, parts, count * sizeof(uint32_t));
    return count;
}

void appendDecoded(RawArray<uint32_t>* out, PrStringView text) {
    for (size_t at = 0; at < text.size;) {
        uint32_t codePoint;
        at += prWtf8Decode(text, at, &codePoint);
        out->push(codePoint);
    }
}

} // namespace

void unicodeNormalize(RawArray<uint32_t>* codePoints, PrUnicodeNormalForm form) {
    if (isUnchanging(codePoints->data, codePoints->count, form))
        return;
    RawArray<uint32_t> normalized{};
    for (uint32_t i = 0; i < codePoints->count; ++i)
        appendDecomposition(&normalized, codePoints->data[i], isCompatibility(form));
    reorder(&normalized);
    if (form == PrUnicodeNormalForm_Nfc || form == PrUnicodeNormalForm_Nfkc)
        compose(&normalized);
    codePoints->reset();
    *codePoints = normalized;
}

bool unicodeIsNormalized(const uint32_t* PR_NULLABLE codePoints, uint32_t count, PrUnicodeNormalForm form) {
    if (isUnchanging(codePoints, count, form))
        return true;
    RawArray<uint32_t> normalized{};
    normalized.append(codePoints, count);
    unicodeNormalize(&normalized, form);
    bool same = normalized.count == count;
    for (uint32_t i = 0; same && i < count; ++i)
        same = normalized.data[i] == codePoints[i];
    normalized.reset();
    return same;
}

} // namespace pr_impl

using namespace pr_impl;

PrRawString prUnicodeNormalize(PrStringView text, PrUnicodeNormalForm form) {
    RawArray<uint32_t> codePoints{};
    appendDecoded(&codePoints, text);
    unicodeNormalize(&codePoints, form);
    PrTextBuffer out = {};
    for (uint32_t i = 0; i < codePoints.count; ++i)
        prTextBufferAppendWtf8CodePoint(&out, codePoints.data[i]);
    codePoints.reset();
    return prTextBufferTake(&out);
}

bool prUnicodeNormalizeWithin(PrStringView text, PrUnicodeNormalForm form, uint32_t maxCodePoints, PrRawString* out) {
    // The decomposition's length, counted before any of it is made.
    bool compatibility = isCompatibility(form);
    uint64_t decomposed = 0;
    for (size_t at = 0; at < text.size && decomposed <= maxCodePoints;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(text, at, &codePoint);
        decomposed += decompositionLength(codePoint, compatibility);
    }
    if (decomposed > maxCodePoints)
        return false;
    *out = prUnicodeNormalize(text, form);
    return true;
}

bool prUnicodeIsNormalized(PrStringView text, PrUnicodeNormalForm form) {
    if (prWtf8Validate(text) != text.size)
        return false;
    RawArray<uint32_t> codePoints{};
    appendDecoded(&codePoints, text);
    bool normalized = unicodeIsNormalized(codePoints.data, codePoints.count, form);
    codePoints.reset();
    return normalized;
}

uint32_t prUnicodeDecompose(uint32_t codePoint, uint32_t out[PR_NONNULL kPrUnicodeDecompositionMax]) {
    return decompose(codePoint, out);
}

bool prUnicodeCompose(uint32_t first, uint32_t second, uint32_t* composite) {
    return composes(first, second, composite);
}

void prUnicodeNfdReaderStart(PrUnicodeNfdReader* reader, PrStringView text) {
    reader->text = text;
    reader->at = 0;
    reader->count = 0;
    reader->next = 0;
}

bool prUnicodeNfdReaderNext(PrUnicodeNfdReader* reader, uint32_t* codePoint) {
    if (reader->next < reader->count) {
        *codePoint = reader->segment[reader->next++];
        return true;
    }
    PrStringView text = reader->text;
    size_t at = reader->at;
    if (at >= text.size)
        return false;
    // An ASCII character that another starts the next segment after is a segment by itself.
    if (uint8_t(text.data[at]) < 0x80 && (at + 1 == text.size || uint8_t(text.data[at + 1]) < 0x80)) {
        *codePoint = uint8_t(text.data[at]);
        reader->at = at + 1;
        reader->count = 0;
        reader->next = 0;
        return true;
    }
    // The next code point and each one after it whose decomposition starts with a non-starter.
    uint32_t count = 0;
    uint32_t decoded = 0;
    at += prWtf8Decode(text, at, &decoded);
    count = decompose(decoded, reader->segment);
    while (at < text.size) {
        uint32_t parts[kPrUnicodeDecompositionMax];
        size_t length = prWtf8Decode(text, at, &decoded);
        uint32_t partCount = decompose(decoded, parts);
        if (prUnicodeCombiningClass(parts[0]) == 0 || count + partCount > kPrUnicodeNfdSegmentMax)
            break;
        prMemCopy(reader->segment + count, parts, partCount * sizeof(uint32_t));
        count += partCount;
        at += length;
    }
    // Each run of non-starters in order of combining class, those of a class in their order.
    uint32_t* segment = reader->segment;
    for (uint32_t i = 1; i < count; ++i) {
        uint32_t c = segment[i];
        uint8_t combining = prUnicodeCombiningClass(c);
        if (combining == 0)
            continue;
        uint32_t j = i;
        while (j != 0 && prUnicodeCombiningClass(segment[j - 1]) > combining) {
            segment[j] = segment[j - 1];
            --j;
        }
        segment[j] = c;
    }
    reader->at = at;
    reader->count = count;
    reader->next = 1;
    *codePoint = segment[0];
    return true;
}
