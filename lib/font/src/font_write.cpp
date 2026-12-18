// Writing font files: the structures of sfnt and CFF that subsets and conversions build.

#include "font/src/font_write.h"

#include "pr/align.h"
#include "pr/float.h"
#include "pr/font.h"

namespace pr_impl {

namespace {

constexpr uint32_t kTagHead = PR_FONT_TAG('h', 'e', 'a', 'd');

uint32_t checksum(const uint8_t* PR_NULLABLE data, uint32_t size) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < size; i += 4) {
        uint32_t word = 0;
        for (uint32_t k = 0; k < 4; ++k)
            word = (word << 8) | (i + k < size ? data[i + k] : 0);
        sum += word;
    }
    return sum;
}

// The operators of Type 2 charstrings that a charstring is written with.
enum {
    CharOp_Rlineto = 5,
    CharOp_Rrcurveto = 8,
    CharOp_Endchar = 14,
    CharOp_Rmoveto = 21,
};
typedef uint8_t CharOp;

// Appends an integer of a Type 2 charstring (Adobe Technical Note #5177, 3.2), clamped to the range of a short.
void putCharInteger(RawArray<uint8_t>& out, int32_t value) {
    if (value >= -107 && value <= 107) {
        out.push(uint8_t(value + 139));
    } else if (value >= 108 && value <= 1131) {
        uint32_t v = uint32_t(value - 108);
        out.push(uint8_t((v >> 8) + 247));
        out.push(uint8_t(v));
    } else if (value >= -1131 && value <= -108) {
        uint32_t v = uint32_t(-value - 108);
        out.push(uint8_t((v >> 8) + 251));
        out.push(uint8_t(v));
    } else {
        int32_t clamped = value < -32768 ? -32768 : value > 32767 ? 32767 : value;
        out.push(28);
        fontPut16(out, uint32_t(clamped) & 0xffff);
    }
}

// Appends a number of a Type 2 charstring in sixteenths of 65536ths: an integer if it is one, and otherwise a 16.16
// fixed number.
void putCharFixed(RawArray<uint8_t>& out, int64_t fixed) {
    if ((fixed & 0xffff) == 0 && fixed >= -32768 * 65536ll && fixed <= 32767 * 65536ll) {
        putCharInteger(out, int32_t(fixed / 65536));
        return;
    }
    int64_t clamped = fixed < -0x7fffffffll ? -0x7fffffffll : fixed > 0x7fffffffll ? 0x7fffffffll : fixed;
    out.push(255);
    fontPut32(out, uint32_t(int32_t(clamped)));
}

} // namespace

void fontPut16(RawArray<uint8_t>& out, uint32_t value) {
    out.push(uint8_t(value >> 8));
    out.push(uint8_t(value));
}

void fontPut32(RawArray<uint8_t>& out, uint32_t value) {
    fontPut16(out, value >> 16);
    fontPut16(out, value & 0xffff);
}

void fontSet16(uint8_t* at, uint32_t value) {
    at[0] = uint8_t(value >> 8);
    at[1] = uint8_t(value);
}

void fontSet32(uint8_t* at, uint32_t value) {
    fontSet16(at, value >> 16);
    fontSet16(at + 2, value & 0xffff);
}

void fontWriteSfnt(RawArray<FontWriteTable>& tables, uint32_t version, RawArray<uint8_t>& out) {
    for (uint32_t i = 1; i < tables.count; ++i) {
        for (uint32_t k = i; k > 0 && tables.data[k - 1].tag > tables.data[k].tag; --k) {
            FontWriteTable swap = tables.data[k];
            tables.data[k] = tables.data[k - 1];
            tables.data[k - 1] = swap;
        }
    }
    uint32_t count = tables.count;
    uint32_t power = 1;
    uint32_t log = 0;
    while (power * 2 <= count) {
        power *= 2;
        ++log;
    }
    uint32_t start = out.count;
    fontPut32(out, version);
    fontPut16(out, count);
    fontPut16(out, power * 16);
    fontPut16(out, log);
    fontPut16(out, count * 16 - power * 16);
    uint32_t offset = 12 + count * 16;
    uint32_t head = ~0u;
    for (uint32_t i = 0; i < count; ++i) {
        const FontWriteTable& t = tables.data[i];
        fontPut32(out, t.tag);
        fontPut32(out, checksum(t.bytes.data, t.bytes.count));
        fontPut32(out, offset);
        fontPut32(out, t.bytes.count);
        if (t.tag == kTagHead && t.bytes.count >= 12)
            head = offset;
        offset += alignUp(t.bytes.count, 4);
    }
    for (uint32_t i = 0; i < count; ++i) {
        FontWriteTable& t = tables.data[i];
        out.append(t.bytes.data, t.bytes.count);
        while (((out.count - start) & 3) != 0)
            out.push(0);
        t.bytes.reset();
    }
    if (head != ~0u)
        fontSet32(out.data + start + head + 8, 0xB1B0AFBAu - checksum(out.data + start, out.count - start));
}

void cffWriteIndex(RawArray<uint8_t>& out, const RawArray<uint8_t>& data, const RawArray<uint32_t>& ends) {
    uint32_t count = ends.count;
    fontPut16(out, count);
    if (count == 0)
        return;
    uint32_t last = data.count + 1;
    uint32_t offsetSize = 4;
    if (last <= 0xff)
        offsetSize = 1;
    else if (last <= 0xffff)
        offsetSize = 2;
    else if (last <= 0xffffff)
        offsetSize = 3;
    out.push(uint8_t(offsetSize));
    auto offset = [&](uint32_t value) {
        for (uint32_t k = offsetSize; k-- > 0;)
            out.push(uint8_t(value >> (k * 8)));
    };
    offset(1);
    for (uint32_t i = 0; i < count; ++i)
        offset(ends.data[i] + 1);
    out.append(data.data, data.count);
}

void cffWriteOffset(RawArray<uint8_t>& out, int32_t value) {
    out.push(29);
    fontPut32(out, uint32_t(value));
}

void cffWriteNumber(RawArray<uint8_t>& out, double value) {
    if (value == prF64Floor(value) && value >= -2147483647.0 && value <= 2147483647.0) {
        int32_t integer = int32_t(value);
        if (integer >= -107 && integer <= 107) {
            out.push(uint8_t(integer + 139));
        } else if (integer >= 108 && integer <= 1131) {
            out.push(uint8_t(((integer - 108) >> 8) + 247));
            out.push(uint8_t(integer - 108));
        } else if (integer >= -1131 && integer <= -108) {
            out.push(uint8_t(((-integer - 108) >> 8) + 251));
            out.push(uint8_t(-integer - 108));
        } else if (integer >= -32768 && integer <= 32767) {
            out.push(28);
            fontPut16(out, uint32_t(integer) & 0xffff);
        } else {
            cffWriteOffset(out, integer);
        }
        return;
    }
    // A real is its decimal text as nibbles: digits, a point (a), an exponent (b, or c for a negative one), a minus
    // sign (e), and an end (f).
    char text[kPrF64TextMaxBytes];
    size_t size = prF64Format(value, text);
    uint8_t nibbles[2 * kPrF64TextMaxBytes + 2];
    uint32_t count = 0;
    for (size_t i = 0; i < size; ++i) {
        char c = text[i];
        if (c >= '0' && c <= '9') {
            nibbles[count++] = uint8_t(c - '0');
        } else if (c == '.') {
            nibbles[count++] = 0xa;
        } else if (c == '-') {
            nibbles[count++] = 0xe;
        } else if (c == 'e' || c == 'E') {
            if (i + 1 < size && text[i + 1] == '-') {
                nibbles[count++] = 0xc;
                ++i;
            } else {
                nibbles[count++] = 0xb;
                if (i + 1 < size && text[i + 1] == '+')
                    ++i;
            }
        }
    }
    nibbles[count++] = 0xf;
    if (count % 2 != 0)
        nibbles[count++] = 0xf;
    out.push(30);
    for (uint32_t i = 0; i < count; i += 2)
        out.push(uint8_t(nibbles[i] << 4 | nibbles[i + 1]));
}

void cffWriteOperator(RawArray<uint8_t>& out, CffDictOp op) {
    if (op >= 1200) {
        out.push(12);
        out.push(uint8_t(op - 1200));
    } else {
        out.push(uint8_t(op));
    }
}

void cffWriteCharString(RawArray<uint8_t>& out, const PrPath* path, const float* PR_NULLABLE width,
        CffCoordinates coordinates) {
    // Each point is written in 65536ths of a unit, and each operand moves from the point written before it, so that
    // rounding does not accumulate.
    double scale = coordinates == CffCoordinates_Whole ? 1 : 65536;
    auto quantize = [&](float value) {
        return int64_t(prF64Round(double(value) * scale));
    };
    auto put = [&](int64_t value) {
        if (coordinates == CffCoordinates_Whole)
            putCharInteger(out, int32_t(value));
        else
            putCharFixed(out, value);
    };
    if (width != nullptr)
        put(quantize(*width));
    const PrPathVerb* verbs = prPathVerbs(path);
    const PrVec2* points = prPathPoints(path);
    int64_t x = 0;
    int64_t y = 0;
    PrVec2 last{0, 0};
    auto to = [&](PrVec2 p) {
        int64_t px = quantize(p.x);
        int64_t py = quantize(p.y);
        put(px - x);
        put(py - y);
        x = px;
        y = py;
    };
    uint32_t at = 0;
    for (uint32_t i = 0; i < prPathVerbCount(path); ++i) {
        switch (verbs[i]) {
            case PrPathVerb_Move:
                to(points[at]);
                out.push(CharOp_Rmoveto);
                last = points[at++];
                break;
            case PrPathVerb_Line:
                to(points[at]);
                out.push(CharOp_Rlineto);
                last = points[at++];
                break;
            case PrPathVerb_Quad: {
                PrVec2 control = points[at];
                PrVec2 end = points[at + 1];
                to(last + (control - last) * (2.0f / 3));
                to(end + (control - end) * (2.0f / 3));
                to(end);
                out.push(CharOp_Rrcurveto);
                last = end;
                at += 2;
                break;
            }
            case PrPathVerb_Cubic:
                to(points[at]);
                to(points[at + 1]);
                to(points[at + 2]);
                out.push(CharOp_Rrcurveto);
                last = points[at + 2];
                at += 3;
                break;
            default:
                break;
        }
    }
    out.push(CharOp_Endchar);
}

} // namespace pr_impl
