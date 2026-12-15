#include "pr/font_glyph_name.h"

#include "font/src/cff_tables.h"
#include "font/src/font_glyph_list.h"

namespace pr_impl {

namespace {

// Returns the value of the uppercase hexadecimal digit, or -1 for another byte. The specification reads uppercase
// digits alone.
int32_t hexDigit(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// Returns the value of the uppercase hexadecimal digits, or -1 if one is not a digit.
int64_t hexValue(const char* text, size_t size) {
    int64_t value = 0;
    for (size_t i = 0; i < size; ++i) {
        int32_t digit = hexDigit(text[i]);
        if (digit < 0)
            return -1;
        value = value * 16 + digit;
    }
    return value;
}

bool isSurrogate(int64_t value) {
    return value >= 0xd800 && value <= 0xdfff;
}

// Writes the code points of one component of a name, and returns how many: those of the list, then of the Adobe Glyph
// List, or of the uniXXXX or uXXXX[XX] forms.
uint32_t componentCodePoints(PrStringView component, FontGlyphList list, uint32_t* out) {
    uint32_t found = fontGlyphListCodePoints(list, component, out);
    if (found == 0 && list != FontGlyphList_Agl)
        found = fontGlyphListCodePoints(FontGlyphList_Agl, component, out);
    if (found != 0)
        return found;
    const char* text = component.data;
    size_t size = component.size;
    if (size >= 7 && (size - 3) % 4 == 0 && text[0] == 'u' && text[1] == 'n' && text[2] == 'i') {
        uint32_t count = 0;
        for (size_t at = 3; at < size; at += 4) {
            int64_t value = hexValue(text + at, 4);
            if (value < 0 || isSurrogate(value))
                return 0;
            if (count < kFontGlyphListMaxCodePoints)
                out[count++] = uint32_t(value);
        }
        return count;
    }
    if (size >= 5 && size <= 7 && text[0] == 'u') {
        int64_t value = hexValue(text + 1, size - 1);
        if (value < 0 || isSurrogate(value) || value > 0x10ffff)
            return 0;
        out[0] = uint32_t(value);
        return 1;
    }
    return 0;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

uint32_t prFontGlyphNameCodePoints(PrStringView name, PrFontGlyphNames names, uint32_t* PR_NULLABLE out,
        uint32_t capacity) {
    FontGlyphList list = names == PrFontGlyphNames_ZapfDingbats ? FontGlyphList_ZapfDingbats : FontGlyphList_Agl;
    // The name up to its first period, in components separated by underscores.
    size_t size = 0;
    while (size < name.size && name.data[size] != '.')
        ++size;
    uint32_t total = 0;
    size_t start = 0;
    while (start <= size && size != 0) {
        size_t end = start;
        while (end < size && name.data[end] != '_')
            ++end;
        if (end > start) {
            uint32_t values[kFontGlyphListMaxCodePoints];
            uint32_t count = componentCodePoints(PrStringView{name.data + start, end - start}, list, values);
            for (uint32_t i = 0; i < count; ++i) {
                if (out != nullptr && total < capacity)
                    out[total] = values[i];
                ++total;
            }
        }
        start = end + 1;
    }
    return total;
}

PrStringView prFontMacGlyphName(uint32_t index) {
    return index < kMacGlyphNameCount ? PrStringView{kMacGlyphNames[index]} : PrStringView{};
}
