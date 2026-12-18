// CCITT fax decoding: the run-length codes of T.4 and the two-dimensional codes of T.4 and T.6.

#include "pr/ccitt.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/mem.h"

namespace pr_impl {

// A decoder: the bits of the data, and the changing elements (T.4, 4.2.1.3.1) of the line being decoded and of the line
// above it, each the column at which a run of the other color begins. A line's first changing element begins black, and
// they alternate.
struct CcittDecoder {
    const uint8_t* bytes;
    uint64_t bitCount;
    uint64_t position;          // the next bit
    PrCcittOptions options;
    int32_t* coding;            // the changing elements of the line being decoded
    int32_t* reference;         // the changing elements of the line above, then sentinels at the columns
    uint32_t codingCount;
    uint32_t row;
    uint32_t damaged;
    bool referenceDamaged;      // the line above was replaced as damaged, and is white
    bool ended;
};

namespace {

// A code: its bits, written as binary digits, and the run that it codes or the mode that it names.
struct CodeSpelling {
    const char* bits;
    int16_t value;
};

// The value of the end-of-line code (T.4, 4.1.2) in a table of runs.
constexpr int16_t kEndOfLine = -1;

// The terminating and make-up codes of white runs (T.4, Tables 2 and 3).
constexpr CodeSpelling kWhiteCodes[] = {
    {"00110101", 0}, {"000111", 1}, {"0111", 2}, {"1000", 3}, {"1011", 4}, {"1100", 5}, {"1110", 6}, {"1111", 7},
    {"10011", 8}, {"10100", 9}, {"00111", 10}, {"01000", 11}, {"001000", 12}, {"000011", 13}, {"110100", 14},
    {"110101", 15}, {"101010", 16}, {"101011", 17}, {"0100111", 18}, {"0001100", 19}, {"0001000", 20},
    {"0010111", 21}, {"0000011", 22}, {"0000100", 23}, {"0101000", 24}, {"0101011", 25}, {"0010011", 26},
    {"0100100", 27}, {"0011000", 28}, {"00000010", 29}, {"00000011", 30}, {"00011010", 31}, {"00011011", 32},
    {"00010010", 33}, {"00010011", 34}, {"00010100", 35}, {"00010101", 36}, {"00010110", 37}, {"00010111", 38},
    {"00101000", 39}, {"00101001", 40}, {"00101010", 41}, {"00101011", 42}, {"00101100", 43}, {"00101101", 44},
    {"00000100", 45}, {"00000101", 46}, {"00001010", 47}, {"00001011", 48}, {"01010010", 49}, {"01010011", 50},
    {"01010100", 51}, {"01010101", 52}, {"00100100", 53}, {"00100101", 54}, {"01011000", 55}, {"01011001", 56},
    {"01011010", 57}, {"01011011", 58}, {"01001010", 59}, {"01001011", 60}, {"00110010", 61}, {"00110011", 62},
    {"00110100", 63}, {"11011", 64}, {"10010", 128}, {"010111", 192}, {"0110111", 256}, {"00110110", 320},
    {"00110111", 384}, {"01100100", 448}, {"01100101", 512}, {"01101000", 576}, {"01100111", 640},
    {"011001100", 704}, {"011001101", 768}, {"011010010", 832}, {"011010011", 896}, {"011010100", 960},
    {"011010101", 1024}, {"011010110", 1088}, {"011010111", 1152}, {"011011000", 1216}, {"011011001", 1280},
    {"011011010", 1344}, {"011011011", 1408}, {"010011000", 1472}, {"010011001", 1536}, {"010011010", 1600},
    {"011000", 1664}, {"010011011", 1728},
};

// The terminating and make-up codes of black runs (T.4, Tables 2 and 3).
constexpr CodeSpelling kBlackCodes[] = {
    {"0000110111", 0}, {"010", 1}, {"11", 2}, {"10", 3}, {"011", 4}, {"0011", 5}, {"0010", 6}, {"00011", 7},
    {"000101", 8}, {"000100", 9}, {"0000100", 10}, {"0000101", 11}, {"0000111", 12}, {"00000100", 13},
    {"00000111", 14}, {"000011000", 15}, {"0000010111", 16}, {"0000011000", 17}, {"0000001000", 18},
    {"00001100111", 19}, {"00001101000", 20}, {"00001101100", 21}, {"00000110111", 22}, {"00000101000", 23},
    {"00000010111", 24}, {"00000011000", 25}, {"000011001010", 26}, {"000011001011", 27}, {"000011001100", 28},
    {"000011001101", 29}, {"000001101000", 30}, {"000001101001", 31}, {"000001101010", 32}, {"000001101011", 33},
    {"000011010010", 34}, {"000011010011", 35}, {"000011010100", 36}, {"000011010101", 37}, {"000011010110", 38},
    {"000011010111", 39}, {"000001101100", 40}, {"000001101101", 41}, {"000011011010", 42}, {"000011011011", 43},
    {"000001010100", 44}, {"000001010101", 45}, {"000001010110", 46}, {"000001010111", 47}, {"000001100100", 48},
    {"000001100101", 49}, {"000001010010", 50}, {"000001010011", 51}, {"000000100100", 52}, {"000000110111", 53},
    {"000000111000", 54}, {"000000100111", 55}, {"000000101000", 56}, {"000001011000", 57}, {"000001011001", 58},
    {"000000101011", 59}, {"000000101100", 60}, {"000001011010", 61}, {"000001100110", 62}, {"000001100111", 63},
    {"0000001111", 64}, {"000011001000", 128}, {"000011001001", 192}, {"000001011011", 256},
    {"000000110011", 320}, {"000000110100", 384}, {"000000110101", 448}, {"0000001101100", 512},
    {"0000001101101", 576}, {"0000001001010", 640}, {"0000001001011", 704}, {"0000001001100", 768},
    {"0000001001101", 832}, {"0000001110010", 896}, {"0000001110011", 960}, {"0000001110100", 1024},
    {"0000001110101", 1088}, {"0000001110110", 1152}, {"0000001110111", 1216}, {"0000001010010", 1280},
    {"0000001010011", 1344}, {"0000001010100", 1408}, {"0000001010101", 1472}, {"0000001011010", 1536},
    {"0000001011011", 1600}, {"0000001100100", 1664}, {"0000001100101", 1728},
};

// The make-up codes that both colors share (T.4, Table 4), and the end-of-line code.
constexpr CodeSpelling kSharedCodes[] = {
    {"00000001000", 1792}, {"00000001100", 1856}, {"00000001101", 1920}, {"000000010010", 1984},
    {"000000010011", 2048}, {"000000010100", 2112}, {"000000010101", 2176}, {"000000010110", 2240},
    {"000000010111", 2304}, {"000000011100", 2368}, {"000000011101", 2432}, {"000000011110", 2496},
    {"000000011111", 2560}, {"000000000001", kEndOfLine},
};

// The modes of the two-dimensional coding (T.4, Table 5), and Zero for seven 0 bits, which begin only an end-of-line
// code.
enum {
    Mode_Invalid,
    Mode_Pass,
    Mode_Horizontal,
    Mode_Vertical0,
    Mode_VerticalRight1,
    Mode_VerticalRight2,
    Mode_VerticalRight3,
    Mode_VerticalLeft1,
    Mode_VerticalLeft2,
    Mode_VerticalLeft3,
    Mode_Extension,
    Mode_Zero,
};
typedef int16_t Mode;

constexpr CodeSpelling kModeCodes[] = {
    {"0001", Mode_Pass}, {"001", Mode_Horizontal}, {"1", Mode_Vertical0}, {"011", Mode_VerticalRight1},
    {"000011", Mode_VerticalRight2}, {"0000011", Mode_VerticalRight3}, {"010", Mode_VerticalLeft1},
    {"000010", Mode_VerticalLeft2}, {"0000010", Mode_VerticalLeft3}, {"0000001", Mode_Extension},
    {"0000000", Mode_Zero},
};

// An entry of a table of codes, by the bits that begin the code: the value of the code, and its length, or zero if no
// code begins so.
struct CodeEntry {
    int16_t value;
    uint8_t length;
    uint8_t _pad;
};

// A table of codes of at most `Bits` bits, by their next `Bits` bits.
template <uint32_t Bits>
struct CodeTable {
    CodeEntry entries[1u << Bits];
};

// Returns the table of the codes in `codes` and `shared`.
template <uint32_t Bits>
constexpr CodeTable<Bits> codeTable(const CodeSpelling* codes, size_t count, const CodeSpelling* shared,
        size_t sharedCount) {
    CodeTable<Bits> table{};
    for (size_t i = 0; i < count + sharedCount; ++i) {
        const CodeSpelling& code = i < count ? codes[i] : shared[i - count];
        uint32_t bits = 0;
        uint32_t length = 0;
        while (code.bits[length] != 0)
            bits = bits << 1 | uint32_t(code.bits[length++] - '0');
        const uint32_t first = bits << (Bits - length);
        for (uint32_t at = first; at < first + (1u << (Bits - length)); ++at)
            table.entries[at] = CodeEntry{.value = code.value, .length = uint8_t(length)};
    }
    return table;
}

constexpr uint32_t kWhiteBits = 12;
constexpr uint32_t kBlackBits = 13;
constexpr uint32_t kModeBits = 7;
constexpr CodeTable<kWhiteBits> kWhite = codeTable<kWhiteBits>(kWhiteCodes, countOf(kWhiteCodes), kSharedCodes,
    countOf(kSharedCodes));
constexpr CodeTable<kBlackBits> kBlack = codeTable<kBlackBits>(kBlackCodes, countOf(kBlackCodes), kSharedCodes,
    countOf(kSharedCodes));
constexpr CodeTable<kModeBits> kModes = codeTable<kModeBits>(kModeCodes, countOf(kModeCodes), nullptr, 0);

// The changing elements past the end of a line that a reference line holds, so that b1 and b2 are found past its last
// change without a bound.
constexpr uint32_t kSentinels = 4;

// Returns the `count` bits from the decoder's position, at most 25, the first in the highest place. Bits past the
// data's end are 0.
uint32_t peek(const CcittDecoder& decoder, uint32_t count) {
    const uint64_t byte = decoder.position >> 3;
    uint32_t word = 0;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint64_t at = byte + i;
        word = word << 8 | (at < (decoder.bitCount >> 3) ? decoder.bytes[at] : 0u);
    }
    return (word << (decoder.position & 7)) >> (32 - count);
}

bool exhausted(const CcittDecoder& decoder) {
    return decoder.position >= decoder.bitCount;
}

// Reads a run of white or black, its make-up codes and its terminating code (T.4, 4.1.1). Returns Truncated if the data
// ends inside it, and InvalidData for bits that begin no code, or an end-of-line code.
PrStatus readRun(CcittDecoder& decoder, bool white, int32_t* run) {
    int32_t total = 0;
    for (;;) {
        if (exhausted(decoder))
            return PrStatus_Truncated;
        const uint32_t bits = white ? kWhiteBits : kBlackBits;
        const uint32_t next = peek(decoder, bits);
        const CodeEntry entry = white ? kWhite.entries[next] : kBlack.entries[next];
        if (entry.length == 0 || entry.value == kEndOfLine) {
            if (decoder.position + bits > decoder.bitCount)
                return PrStatus_Truncated;
            return PrStatus_InvalidData;
        }
        decoder.position += entry.length;
        if (decoder.position > decoder.bitCount)
            return PrStatus_Truncated;
        total += entry.value;
        if (entry.value < 64) {
            *run = total;
            return PrStatus_Ok;
        }
    }
}

// Appends a changing element at `column`, at most the line's end.
void push(CcittDecoder& decoder, int32_t column) {
    const int32_t columns = int32_t(decoder.options.columns);
    decoder.coding[decoder.codingCount++] = column < columns ? column : columns;
}

// Decodes a line of runs (T.4, 4.1), from white. A run past the line's end ends at its end.
PrStatus decodeOneDimensional(CcittDecoder& decoder, int32_t* reached) {
    const int32_t columns = int32_t(decoder.options.columns);
    int32_t a0 = 0;
    bool white = true;
    while (a0 < columns) {
        int32_t run = 0;
        PrStatus status = readRun(decoder, white, &run);
        if (status != PrStatus_Ok)
            return status;
        a0 = a0 + run < columns ? a0 + run : columns;
        push(decoder, a0);
        *reached = a0;
        white = !white;
    }
    return PrStatus_Ok;
}

// Decodes a line coded against the reference line (T.4, 4.2.1.3; T.6, 2.2). a0 starts on an imaginary white element
// before the line.
PrStatus decodeTwoDimensional(CcittDecoder& decoder, int32_t* reached) {
    const int32_t columns = int32_t(decoder.options.columns);
    const int32_t* reference = decoder.reference;
    int32_t a0 = -1;
    bool white = true;
    uint32_t at = 0;
    while (a0 < columns) {
        if (exhausted(decoder))
            return PrStatus_Truncated;
        const CodeEntry mode = kModes.entries[peek(decoder, kModeBits)];
        if (mode.length == 0 || mode.value == Mode_Extension || mode.value == Mode_Zero)
            return decoder.position + kModeBits > decoder.bitCount ? PrStatus_Truncated : PrStatus_InvalidData;
        decoder.position += mode.length;
        if (decoder.position > decoder.bitCount)
            return PrStatus_Truncated;
        // b1 is the first changing element of the reference line past a0 of the color opposite a0's, which is at an
        // even index for a white a0, and b2 the one after it. a0 moves left in a vertical mode, so the search may step
        // back.
        while (at > 0 && reference[at - 1] > a0)
            --at;
        while (reference[at] <= a0)
            ++at;
        if ((at & 1) != (white ? 0u : 1u))
            ++at;
        const int32_t b1 = reference[at];
        const int32_t b2 = reference[at + 1];
        const int32_t start = a0 < 0 ? 0 : a0;
        switch (mode.value) {
            case Mode_Pass:
                a0 = b2;
                break;
            case Mode_Horizontal: {
                int32_t first = 0;
                int32_t second = 0;
                PrStatus status = readRun(decoder, white, &first);
                if (status == PrStatus_Ok)
                    status = readRun(decoder, !white, &second);
                if (status != PrStatus_Ok)
                    return status;
                const int32_t a1 = start + first < columns ? start + first : columns;
                a0 = a1 + second < columns ? a1 + second : columns;
                push(decoder, a1);
                push(decoder, a0);
                break;
            }
            default: {
                static constexpr int32_t kOffsets[] = {0, 1, 2, 3, -1, -2, -3};
                const int32_t a1 = b1 + kOffsets[mode.value - Mode_Vertical0];
                if (a1 < start)
                    return PrStatus_InvalidData;
                push(decoder, a1);
                a0 = a1 < columns ? a1 : columns;
                white = !white;
                break;
            }
        }
        *reached = a0 < 0 ? 0 : a0;
    }
    return PrStatus_Ok;
}

// Writes the line of the changing elements in `coding` to `row`.
void render(const PrCcittOptions& options, const int32_t* coding, uint32_t count, uint8_t* row) {
    const size_t bytes = prCcittRowBytes(options.columns);
    const uint8_t white = options.blackIs1 ? 0x00 : 0xFF;
    prMemFill(row, white, bytes);
    auto paint = [&](uint32_t at, uint32_t mask) {
        row[at] = uint8_t(options.blackIs1 ? row[at] | mask : row[at] & ~mask);
    };
    for (uint32_t i = 0; i < count; i += 2) {
        const uint32_t from = uint32_t(coding[i]);
        const uint32_t to = i + 1 < count ? uint32_t(coding[i + 1]) : options.columns;
        if (from >= to)
            continue;
        // The partial bytes at either end take a mask, and the bytes between are whole.
        const uint32_t first = from >> 3;
        const uint32_t last = (to - 1) >> 3;
        const uint32_t firstMask = 0xFFu >> (from & 7);
        const uint32_t lastMask = (0xFF00u >> (((to - 1) & 7) + 1)) & 0xFF;
        if (first == last) {
            paint(first, firstMask & lastMask);
            continue;
        }
        paint(first, firstMask);
        prMemFill(row + first + 1, uint8_t(~white), last - first - 1);
        paint(last, lastMask);
    }
    if ((options.columns & 7) != 0)
        row[bytes - 1] &= uint8_t(0xFF00u >> (options.columns & 7));
}

// Makes the line just decoded the reference line.
void advance(CcittDecoder& decoder) {
    int32_t* line = decoder.reference;
    decoder.reference = decoder.coding;
    decoder.coding = line;
    for (uint32_t i = 0; i < kSentinels; ++i)
        decoder.reference[decoder.codingCount + i] = int32_t(decoder.options.columns);
    decoder.codingCount = 0;
}

// Makes the reference line white.
void clearReference(CcittDecoder& decoder) {
    for (uint32_t i = 0; i < kSentinels; ++i)
        decoder.reference[i] = int32_t(decoder.options.columns);
}

// Moves the position to the next end-of-line code, or the data's end. Returns true if it found one.
bool findEndOfLine(CcittDecoder& decoder) {
    while (!exhausted(decoder)) {
        if (peek(decoder, 12) == 1)
            return true;
        ++decoder.position;
    }
    return false;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

struct PrCcittDecoder : CcittDecoder {};

PrCcittOptions prCcittOptionsDefault(void) {
    return PrCcittOptions{.coding = PrCcittCoding_OneDimensional, .columns = 1728, .endOfBlock = true};
}

size_t prCcittRowBytes(uint32_t columns) {
    return (size_t(columns) + 7) / 8;
}

PrStatus prCcittDecoderCreate(PrByteView bytes, const PrCcittOptions* options, PrCcittDecoder** out) {
    *out = nullptr;
    const PrCcittOptions given = options != nullptr ? *options : prCcittOptionsDefault();
    if (given.columns == 0 || given.columns > kPrCcittMaxColumns || given.coding > PrCcittCoding_TwoDimensional)
        return PrStatus_InvalidData;
    PrCcittDecoder* decoder = allocZeroed<PrCcittDecoder>();
    decoder->bytes = bytes.data;
    decoder->bitCount = uint64_t(bytes.size) * 8;
    decoder->options = given;
    // A line has at most a changing element for each column, and two for a horizontal mode's runs that end at the
    // line's end.
    const size_t capacity = size_t(given.columns) + 2 + kSentinels;
    decoder->coding = static_cast<int32_t*>(prMemoryAlloc(capacity * sizeof(int32_t)));
    decoder->reference = static_cast<int32_t*>(prMemoryAlloc(capacity * sizeof(int32_t)));
    clearReference(*decoder);
    *out = decoder;
    return PrStatus_Ok;
}

void prCcittDecoderDestroy(PrCcittDecoder* decoder) {
    if (decoder == nullptr)
        return;
    prMemoryFree(decoder->coding);
    prMemoryFree(decoder->reference);
    prMemoryFree(decoder);
}

PrStatus prCcittDecoderReadRow(PrCcittDecoder* decoder, uint8_t* row) {
    const PrCcittOptions& options = decoder->options;
    if (decoder->ended || (options.rows != 0 && decoder->row >= options.rows && !options.endOfBlock)) {
        decoder->ended = true;
        return PrStatus_NotFound;
    }
    // Fill bits, 0s, may come before an end-of-line code (T.4, 4.1.3), which the decoder takes whether or not the
    // options say that the lines have them. Two end-of-line codes in a row begin the end of the block: T.4's RTC, or
    // T.6's EOFB.
    //
    // Aligned lines align their end-of-line codes too: T.4's fill ends the code on a byte, and some writers begin it on
    // one instead. The code is found in either place, and an aligned line without one begins on a byte. Fill before an
    // unaligned code takes any bits. The 0s that align a line and those that begin its first code can look like an
    // end-of-line code that ends on a byte, so aligned lines without end-of-line codes take only one that begins on a
    // byte.
    const uint64_t start = decoder->position;
    const uint64_t aligned = options.byteAlign ? alignUp(start, uint64_t(8)) : start;
    constexpr uint64_t kNoCode = ~uint64_t(0);
    uint64_t code = kNoCode;
    bool ends = false;
    if (!options.byteAlign || options.endOfLine) {
        while (!exhausted(*decoder) && peek(*decoder, 12) == 0)
            ++decoder->position;
        ends = exhausted(*decoder);
        if (!ends && peek(*decoder, 12) == 1)
            code = decoder->position;
    }
    if (options.byteAlign && (code == kNoCode || ((code + 12) & 7) != 0)) {
        decoder->position = aligned;
        while (!exhausted(*decoder) && peek(*decoder, 12) == 0)
            decoder->position += 8;
        ends = ends || exhausted(*decoder);
        if (!exhausted(*decoder) && peek(*decoder, 12) == 1)
            code = decoder->position;
    }
    if (code == kNoCode && ends) {
        decoder->ended = true;
        return PrStatus_NotFound;
    }
    const bool mixed = options.coding == PrCcittCoding_Mixed;
    if (code != kNoCode) {
        decoder->position = code + 12;
        const uint64_t tag = mixed ? 1 : 0;
        decoder->position += tag;
        const bool another = !exhausted(*decoder) && peek(*decoder, 12) == 1;
        decoder->position -= tag;
        if (another || exhausted(*decoder)) {
            decoder->ended = true;
            return PrStatus_NotFound;
        }
    } else {
        decoder->position = aligned;
    }
    bool oneDimensional = options.coding == PrCcittCoding_OneDimensional;
    if (mixed) {
        oneDimensional = peek(*decoder, 1) == 1;
        ++decoder->position;
    }
    int32_t reached = 0;
    decoder->codingCount = 0;
    PrStatus status = oneDimensional ? decodeOneDimensional(*decoder, &reached) : decodeTwoDimensional(*decoder, &reached);
    if (status == PrStatus_Ok) {
        render(options, decoder->coding, decoder->codingCount, row);
        advance(*decoder);
        decoder->referenceDamaged = false;
        ++decoder->row;
        return PrStatus_Ok;
    }
    const bool replaces = status == PrStatus_InvalidData && options.endOfLine &&
        options.coding != PrCcittCoding_TwoDimensional && decoder->damaged < options.damagedRowsBeforeError;
    if (replaces && findEndOfLine(*decoder)) {
        // The row above stands for the damaged row, or white if it was replaced too, and stays the reference.
        ++decoder->damaged;
        if (decoder->referenceDamaged)
            clearReference(*decoder);
        uint32_t count = 0;
        while (decoder->reference[count] < int32_t(options.columns))
            ++count;
        render(options, decoder->reference, count, row);
        decoder->referenceDamaged = true;
        decoder->codingCount = 0;
        ++decoder->row;
        return PrStatus_Ok;
    }
    // The pixels after the last code that decoded are white.
    if ((decoder->codingCount & 1) != 0)
        push(*decoder, reached);
    render(options, decoder->coding, decoder->codingCount, row);
    decoder->ended = true;
    return status == PrStatus_Truncated ? PrStatus_Truncated : PrStatus_InvalidData;
}

uint32_t prCcittDecoderDamagedRows(const PrCcittDecoder* decoder) {
    return decoder->damaged;
}

size_t prCcittDecoderReadEnd(PrCcittDecoder* decoder) {
    // T.6's EOFB is two end-of-line codes, and T.4's RTC six, each with its tag bit in the mixed coding.
    const uint64_t tag = decoder->options.coding == PrCcittCoding_Mixed ? 1 : 0;
    while (!exhausted(*decoder) && peek(*decoder, 12) == 1)
        decoder->position += 12 + tag;
    decoder->ended = true;
    const uint64_t bytes = (decoder->position + 7) / 8;
    return size_t(bytes < decoder->bitCount / 8 ? bytes : decoder->bitCount / 8);
}
