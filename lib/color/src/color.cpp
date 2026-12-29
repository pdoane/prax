#include "pr/color.h"

#include "pr/float.h"

PrColor prColorFromColor8(PrColor8 color) {
    return PrColor{color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f};
}

PrColor8 prColor8FromColor(PrColor color) {
    auto channel = [](float value) { return value > 0 ? uint8_t(prF32Round(prF32Min(value, 1) * 255)) : uint8_t(0); };
    return PrColor8{channel(color.r), channel(color.g), channel(color.b), channel(color.a)};
}

bool prColorFromHexText(PrStringView text, PrColor* out) {
    if (text.size == 0 || text.data[0] != '#')
        return false;
    size_t count = text.size - 1;
    if (count != 3 && count != 4 && count != 6 && count != 8)
        return false;
    uint32_t digits[8] = {};
    for (size_t i = 0; i < count; ++i) {
        char c = text.data[i + 1];
        if (c >= '0' && c <= '9')
            digits[i] = uint32_t(c - '0');
        else if (c >= 'a' && c <= 'f')
            digits[i] = uint32_t(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digits[i] = uint32_t(c - 'A' + 10);
        else
            return false;
    }
    // A short form doubles each digit, as #abc is #aabbcc.
    bool shortForm = count <= 4;
    uint32_t channels[4] = {0, 0, 0, 255};
    for (size_t i = 0; i < (shortForm ? count : count / 2); ++i)
        channels[i] = shortForm ? digits[i] * 17 : digits[2 * i] * 16 + digits[2 * i + 1];
    *out = PrColor{channels[0] / 255.0f, channels[1] / 255.0f, channels[2] / 255.0f, channels[3] / 255.0f};
    return true;
}
