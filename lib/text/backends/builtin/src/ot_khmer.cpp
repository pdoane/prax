// The order of Khmer syllables (https://learn.microsoft.com/typography/script-development/khmer).

#include "text/backends/builtin/src/ot_khmer.h"

#include "text/backends/builtin/src/ot_syllable.h"

namespace pr_impl {

void otKhmerReorder(OtShape* shape, uint32_t start, uint32_t end) {
    const OtPlanPart* parts = shape->plan->parts;
    OtGlyph* data = shape->glyphs.storage.data;
    uint32_t afterBase = parts[OtPart_Below].mask | parts[OtPart_Above].mask | parts[OtPart_Post].mask;
    for (uint32_t i = start + 1; i < end; ++i)
        data[i].mask |= afterBase;

    // The subscripts so far. A ro ends them, because the subscripts are at most two, and it is the last.
    uint32_t subscripts = 0;
    for (uint32_t i = start + 1; i < end; ++i) {
        if (data[i].category == OtAksara_H && subscripts <= 2 && i + 1 < end) {
            ++subscripts;
            if (data[i + 1].category != OtAksara_Ra)
                continue;
            // The subscript of ro is drawn before the base, and changes the forms of what follows it.
            data[i].mask |= parts[OtPart_Prebase].mask;
            data[i + 1].mask |= parts[OtPart_Prebase].mask;
            otGlyphsMergeInput(&shape->glyphs, start, i + 2);
            otMoveGlyph(data, i, start);
            otMoveGlyph(data, i + 1, start + 1);
            for (uint32_t k = i + 2; k < end; ++k)
                data[k].mask |= parts[OtPart_AfterPrebase].mask;
            subscripts = 2;
        } else if (data[i].category == OtAksara_VPre) {
            otGlyphsMergeInput(&shape->glyphs, start, i + 1);
            otMoveGlyph(data, i, start);
        }
    }
}

} // namespace pr_impl
