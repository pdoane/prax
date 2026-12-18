// JBIG2's Huffman tables (T.88, Annex B): the standard tables, the tables of table segments, and decoding with them.

#include "jbig2/src/jbig2_huffman.h"

#include "pr/count_of.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

constexpr Jbig2HuffmanLine range(uint8_t prefixLength, uint8_t rangeLength, int32_t rangeLow) {
    return {rangeLow, prefixLength, rangeLength, Jbig2LineKind_Range, 0};
}

constexpr Jbig2HuffmanLine lower(uint8_t prefixLength, int32_t rangeHigh) {
    return {rangeHigh, prefixLength, 32, Jbig2LineKind_Lower, 0};
}

constexpr Jbig2HuffmanLine upper(uint8_t prefixLength, int32_t rangeLow) {
    return {rangeLow, prefixLength, 32, Jbig2LineKind_Upper, 0};
}

constexpr Jbig2HuffmanLine outOfBand(uint8_t prefixLength) {
    return {0, prefixLength, 0, Jbig2LineKind_OutOfBand, 0};
}

// The standard tables (T.88, Tables B.1 to B.15), each line as its table lists it.
constexpr Jbig2HuffmanLine kTable1[] = {range(1, 4, 0), range(2, 8, 16), range(3, 16, 272), upper(3, 65808)};
constexpr Jbig2HuffmanLine kTable2[] = {
    range(1, 0, 0), range(2, 0, 1), range(3, 0, 2), range(4, 3, 3), range(5, 6, 11), upper(6, 75), outOfBand(6),
};
constexpr Jbig2HuffmanLine kTable3[] = {
    range(8, 8, -256), range(1, 0, 0), range(2, 0, 1), range(3, 0, 2), range(4, 3, 3), range(5, 6, 11),
    lower(8, -257), upper(7, 75), outOfBand(6),
};
constexpr Jbig2HuffmanLine kTable4[] = {
    range(1, 0, 1), range(2, 0, 2), range(3, 0, 3), range(4, 3, 4), range(5, 6, 12), upper(5, 76),
};
constexpr Jbig2HuffmanLine kTable5[] = {
    range(7, 8, -255), range(1, 0, 1), range(2, 0, 2), range(3, 0, 3), range(4, 3, 4), range(5, 6, 12),
    lower(7, -256), upper(6, 76),
};
constexpr Jbig2HuffmanLine kTable6[] = {
    range(5, 10, -2048), range(4, 9, -1024), range(4, 8, -512), range(4, 7, -256), range(5, 6, -128),
    range(5, 5, -64), range(4, 5, -32), range(2, 7, 0), range(3, 7, 128), range(3, 8, 256), range(4, 9, 512),
    range(4, 10, 1024), lower(6, -2049), upper(6, 2048),
};
constexpr Jbig2HuffmanLine kTable7[] = {
    range(4, 9, -1024), range(3, 8, -512), range(4, 7, -256), range(5, 6, -128), range(5, 5, -64),
    range(4, 5, -32), range(4, 5, 0), range(5, 5, 32), range(5, 6, 64), range(4, 7, 128), range(3, 8, 256),
    range(3, 9, 512), range(3, 10, 1024), lower(5, -1025), upper(5, 2048),
};
constexpr Jbig2HuffmanLine kTable8[] = {
    range(8, 3, -15), range(9, 1, -7), range(8, 1, -5), range(9, 0, -3), range(7, 0, -2), range(4, 0, -1),
    range(2, 1, 0), range(5, 0, 2), range(6, 0, 3), range(3, 4, 4), range(6, 1, 20), range(4, 4, 22),
    range(4, 5, 38), range(5, 6, 70), range(5, 7, 134), range(6, 7, 262), range(7, 8, 390), range(6, 10, 646),
    lower(9, -16), upper(9, 1670), outOfBand(2),
};
constexpr Jbig2HuffmanLine kTable9[] = {
    range(8, 4, -31), range(9, 2, -15), range(8, 2, -11), range(9, 1, -7), range(7, 1, -5), range(4, 1, -3),
    range(3, 1, -1), range(3, 1, 1), range(5, 1, 3), range(6, 1, 5), range(3, 5, 7), range(6, 2, 39),
    range(4, 5, 43), range(4, 6, 75), range(5, 7, 139), range(5, 8, 267), range(6, 8, 523), range(7, 9, 779),
    range(6, 11, 1291), lower(9, -32), upper(9, 3339), outOfBand(2),
};
constexpr Jbig2HuffmanLine kTable10[] = {
    range(7, 4, -21), range(8, 0, -5), range(7, 0, -4), range(5, 0, -3), range(2, 2, -2), range(5, 0, 2),
    range(6, 0, 3), range(7, 0, 4), range(8, 0, 5), range(2, 6, 6), range(5, 5, 70), range(6, 5, 102),
    range(6, 6, 134), range(6, 7, 198), range(6, 8, 326), range(6, 9, 582), range(6, 10, 1094), range(7, 11, 2118),
    lower(8, -22), upper(8, 4166), outOfBand(2),
};
constexpr Jbig2HuffmanLine kTable11[] = {
    range(1, 0, 1), range(2, 1, 2), range(4, 0, 4), range(4, 1, 5), range(5, 1, 7), range(5, 2, 9),
    range(6, 2, 13), range(7, 2, 17), range(7, 3, 21), range(7, 4, 29), range(7, 5, 45), range(7, 6, 77),
    upper(7, 141),
};
constexpr Jbig2HuffmanLine kTable12[] = {
    range(1, 0, 1), range(2, 0, 2), range(3, 1, 3), range(5, 0, 5), range(5, 1, 6), range(6, 1, 8),
    range(7, 0, 10), range(7, 1, 11), range(7, 2, 13), range(7, 3, 17), range(7, 4, 25), range(8, 5, 41),
    upper(8, 73),
};
constexpr Jbig2HuffmanLine kTable13[] = {
    range(1, 0, 1), range(3, 0, 2), range(4, 0, 3), range(5, 0, 4), range(4, 1, 5), range(3, 3, 7),
    range(6, 1, 15), range(6, 2, 17), range(6, 3, 21), range(6, 4, 29), range(6, 5, 45), range(7, 6, 77),
    upper(7, 141),
};
constexpr Jbig2HuffmanLine kTable14[] = {range(3, 0, -2), range(3, 0, -1), range(1, 0, 0), range(3, 0, 1), range(3, 0, 2)};
constexpr Jbig2HuffmanLine kTable15[] = {
    range(7, 4, -24), range(6, 2, -8), range(5, 1, -4), range(4, 0, -2), range(3, 0, -1), range(1, 0, 0),
    range(3, 0, 1), range(4, 0, 2), range(5, 1, 3), range(6, 2, 5), range(7, 4, 9), lower(7, -25), upper(7, 25),
};

struct StandardTable {
    const Jbig2HuffmanLine* lines;
    uint32_t count;
};

constexpr StandardTable kStandardTables[kJbig2StandardTables] = {
    {kTable1, countOf(kTable1)},
    {kTable2, countOf(kTable2)},
    {kTable3, countOf(kTable3)},
    {kTable4, countOf(kTable4)},
    {kTable5, countOf(kTable5)},
    {kTable6, countOf(kTable6)},
    {kTable7, countOf(kTable7)},
    {kTable8, countOf(kTable8)},
    {kTable9, countOf(kTable9)},
    {kTable10, countOf(kTable10)},
    {kTable11, countOf(kTable11)},
    {kTable12, countOf(kTable12)},
    {kTable13, countOf(kTable13)},
    {kTable14, countOf(kTable14)},
    {kTable15, countOf(kTable15)},
};

// Reads a big-endian unsigned number of `count` bytes.
uint32_t readBig(const uint8_t* bytes, uint32_t count) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < count; ++i)
        value = value << 8 | bytes[i];
    return value;
}

} // namespace

bool jbig2HuffmanTableBuild(const Jbig2HuffmanLine* lines, uint32_t count, Jbig2HuffmanTable* out) {
    jbig2HuffmanTableReset(*out);
    out->lines.resize(count);
    prMemCopy(out->lines.data, lines, size_t(count) * sizeof(Jbig2HuffmanLine));
    // The canonical codes (T.88, B.3): the codes of each length follow on from those of the length before, and each
    // line takes the next code of its length in the order of the lines.
    uint32_t coded = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (lines[i].prefixLength > 32)
            return false;
        if (lines[i].prefixLength != 0) {
            ++out->count[lines[i].prefixLength];
            ++coded;
        }
    }
    uint64_t code = 0;
    uint32_t at = 0;
    for (uint32_t length = 1; length <= 32; ++length) {
        code = (code + out->count[length - 1]) << 1;
        // Codes that no longer fit in their length make no prefix code.
        if (out->count[length] != 0 && code + out->count[length] > (uint64_t(1) << length))
            return false;
        out->first[length] = uint32_t(code);
        out->start[length] = at;
        at += out->count[length];
    }
    uint32_t next[33];
    prMemCopy(next, out->start, sizeof(next));
    out->ordered.resize(coded);
    for (uint32_t i = 0; i < count; ++i) {
        if (lines[i].prefixLength != 0)
            out->ordered.data[next[lines[i].prefixLength]++] = i;
    }
    return true;
}

void jbig2HuffmanTableStandard(uint32_t number, Jbig2HuffmanTable* out) {
    const StandardTable& table = kStandardTables[number - 1];
    const bool built = jbig2HuffmanTableBuild(table.lines, table.count, out);
    PR_ASSERT(built);
    (void)built;
}

bool jbig2HuffmanTableRead(PrByteView data, Jbig2HuffmanTable* out) {
    if (data.size < 9)
        return false;
    const uint32_t flags = data.data[0];
    const bool outOfBandLine = (flags & 1) != 0;
    const uint32_t prefixBits = ((flags >> 1) & 7) + 1;
    const uint32_t rangeBits = ((flags >> 4) & 7) + 1;
    const int32_t low = int32_t(readBig(data.data + 1, 4));
    const int32_t high = int32_t(readBig(data.data + 5, 4));
    if (low >= high)
        return false;
    Jbig2Bits bits{data.data + 9, data.size - 9, 0, false};
    RawArray<Jbig2HuffmanLine> lines;
    int64_t current = low;
    bool ok = true;
    while (current < high) {
        const uint8_t prefixLength = uint8_t(jbig2BitsRead(bits, prefixBits));
        const uint8_t rangeLength = uint8_t(jbig2BitsRead(bits, rangeBits));
        if (bits.overrun || rangeLength > 31) {
            ok = false;
            break;
        }
        lines.push(range(prefixLength, rangeLength, int32_t(current)));
        current += int64_t(1) << rangeLength;
    }
    if (ok) {
        lines.push(lower(uint8_t(jbig2BitsRead(bits, prefixBits)), low - 1));
        lines.push(upper(uint8_t(jbig2BitsRead(bits, prefixBits)), high));
        if (outOfBandLine)
            lines.push(outOfBand(uint8_t(jbig2BitsRead(bits, prefixBits))));
        ok = !bits.overrun && jbig2HuffmanTableBuild(lines.data, lines.count, out);
    }
    lines.reset();
    return ok;
}

void jbig2HuffmanTableReset(Jbig2HuffmanTable& table) {
    table.lines.reset();
    table.ordered.reset();
    prMemFill(table.first, 0, sizeof(table.first));
    prMemFill(table.count, 0, sizeof(table.count));
    prMemFill(table.start, 0, sizeof(table.start));
}

PrStatus jbig2HuffmanDecode(const Jbig2HuffmanTable& table, Jbig2Bits& bits, int32_t* value) {
    uint32_t code = 0;
    for (uint32_t length = 1; length <= 32; ++length) {
        code = code << 1 | jbig2BitsRead(bits, 1);
        if (bits.overrun)
            return PrStatus_Truncated;
        const uint32_t index = code - table.first[length];
        if (code < table.first[length] || index >= table.count[length])
            continue;
        const Jbig2HuffmanLine& line = table.lines.data[table.ordered.data[table.start[length] + index]];
        if (line.kind == Jbig2LineKind_OutOfBand)
            return PrStatus_NotFound;
        const uint32_t offset = jbig2BitsRead(bits, line.rangeLength);
        if (bits.overrun)
            return PrStatus_Truncated;
        const int64_t decoded =
            line.kind == Jbig2LineKind_Lower ? int64_t(line.rangeLow) - offset : int64_t(line.rangeLow) + offset;
        if (decoded < INT32_MIN || decoded > INT32_MAX)
            return PrStatus_InvalidData;
        *value = int32_t(decoded);
        return PrStatus_Ok;
    }
    return PrStatus_InvalidData;
}

const Jbig2HuffmanTable& jbig2StandardTable(Jbig2Context& context, uint32_t number) {
    if (!context.built[number - 1]) {
        jbig2HuffmanTableStandard(number, &context.standard[number - 1]);
        context.built[number - 1] = true;
    }
    return context.standard[number - 1];
}

} // namespace pr_impl
