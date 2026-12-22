// The order of Myanmar syllables (https://learn.microsoft.com/typography/script-development/myanmar).

#include "text/backends/builtin/src/ot_myanmar.h"

#include "text/backends/builtin/src/ot_syllable.h"

namespace pr_impl {

namespace {

constexpr uint64_t kConsonants = otClassBit(OtAksara_C) | otClassBit(OtAksara_CS) | otClassBit(OtAksara_Ra) |
    otClassBit(OtAksara_V) | otClassBit(OtAksara_Placeholder) | otClassBit(OtAksara_DottedCircle);

// Gives each glyph after the base its place.
void placeAfterBase(OtGlyph* data, uint32_t start, uint32_t end) {
    OtPlace place = OtPlace_AfterMain;
    for (uint32_t i = start; i < end; ++i) {
        switch (data[i].category) {
            case OtAksara_MR:
                data[i].place = OtPlace_PreConsonant;
                continue;
            case OtAksara_VPre:
                data[i].place = OtPlace_PreMatra;
                continue;
            case OtAksara_VS:
                data[i].place = data[i - 1].place;
                continue;
            case OtAksara_VBlw:
                if (place == OtPlace_AfterMain)
                    place = OtPlace_Below;
                break;
            case OtAksara_A:
                // An anusvara goes before the vowel signs below that it follows.
                if (place == OtPlace_Below) {
                    data[i].place = OtPlace_BeforeSub;
                    continue;
                }
                break;
            default:
                if (place == OtPlace_Below)
                    place = OtPlace_AfterSub;
                break;
        }
        data[i].place = place;
    }
}

} // namespace

void otMyanmarReorder(OtShape* shape, uint32_t start, uint32_t end) {
    OtGlyph* data = shape->glyphs.storage.data;
    bool hasKinzi = end - start >= 3 && data[start].category == OtAksara_Ra &&
        data[start + 1].category == OtAksara_As && data[start + 2].category == OtAksara_H;
    uint32_t first = hasKinzi ? start + 3 : start;
    uint32_t base = first;
    while (base < end && !otIsWholly(data[base], kConsonants))
        ++base;
    if (base == end)
        base = start;

    for (uint32_t i = start; i < first; ++i)
        data[i].place = OtPlace_AfterMain;
    for (uint32_t i = first; i < base; ++i)
        data[i].place = OtPlace_PreConsonant;
    uint32_t after = base > first ? base : first;
    if (after < end)
        data[after++].place = OtPlace_Base;
    placeAfterBase(data, after, end);

    for (uint32_t i = start + 1; i < end; ++i) {
        uint32_t to = i;
        while (to > start && data[to - 1].place > data[i].place)
            --to;
        if (to == i)
            continue;
        otGlyphsMergeInput(&shape->glyphs, to, i + 1);
        otMoveGlyph(data, i, to);
    }

    // The vowel signs before the base are drawn in the opposite order.
    uint32_t signs = start;
    while (signs < end && data[signs].place != OtPlace_PreMatra)
        ++signs;
    uint32_t signsEnd = signs;
    while (signsEnd < end && data[signsEnd].place == OtPlace_PreMatra)
        ++signsEnd;
    if (signsEnd - signs > 1)
        otReverseSigns(data, signs, signsEnd, otClassBit(OtAksara_VPre));
}

} // namespace pr_impl
