// The Universal Shaping Engine (https://learn.microsoft.com/typography/script-development/use).

#include "text/backends/builtin/src/ot_universal.h"

#include "text/backends/builtin/src/ot_syllable.h"

namespace pr_impl {

namespace {

constexpr uint64_t kHalants = otClassBit(OtUniversal_H) | otClassBit(OtUniversal_HVM) | otClassBit(OtUniversal_IS);

constexpr uint64_t kPrebases = otClassBit(OtUniversal_VPre) | otClassBit(OtUniversal_VMPre);

// The classes of what is around a base, which a repha goes before.
constexpr uint64_t kAroundBase = kPrebases |
    otClassBit(OtUniversal_FAbv) | otClassBit(OtUniversal_FBlw) | otClassBit(OtUniversal_FPst) |
    otClassBit(OtUniversal_FMAbv) | otClassBit(OtUniversal_FMBlw) | otClassBit(OtUniversal_FMPst) |
    otClassBit(OtUniversal_MAbv) | otClassBit(OtUniversal_MBlw) | otClassBit(OtUniversal_MPst) |
    otClassBit(OtUniversal_MPre) | otClassBit(OtUniversal_VAbv) | otClassBit(OtUniversal_VBlw) |
    otClassBit(OtUniversal_VPst) | otClassBit(OtUniversal_VMAbv) | otClassBit(OtUniversal_VMBlw) |
    otClassBit(OtUniversal_VMPst);

// Gives each syllable the form of its place in its word. Syllables that follow each other are of one word.
void selectPlaces(OtShape* shape) {
    // By whether another syllable comes before, and then after.
    static const OtForm kForms[2][2] = {{OtForm_Isolated, OtForm_Initial}, {OtForm_Final, OtForm_Medial}};
    const uint32_t* masks = shape->plan->formMasks;
    uint32_t all = 0;
    for (uint32_t i = 0; i < 4; ++i) {
        uint32_t mask = masks[kForms[i / 2][i % 2]];
        all |= mask == kOtMaskAll ? 0 : mask;
    }
    if (all == 0)
        return;
    OtGlyph* data = shape->glyphs.storage.data;
    auto joins = [&](uint32_t at) {
        return at < shape->glyphs.end && otSyllableKind(data[at]) != OtSyllable_Other;
    };
    bool followsAnother = false;
    for (uint32_t start = 0; start < shape->glyphs.end;) {
        uint32_t end = otSyllableEnd(shape->glyphs, start);
        bool isJoining = joins(start);
        uint32_t mask = isJoining ? masks[kForms[followsAnother][joins(end)]] & all : 0;
        for (; start < end; ++start)
            data[start].mask |= mask;
        followsAnother = isJoining;
    }
}

} // namespace

void otUniversalSelectForms(OtShape* shape) {
    const OtPlan* plan = shape->plan;
    OtGlyph* data = shape->glyphs.storage.data;
    uint32_t mask = plan->parts[OtPart_Repha].mask;
    for (uint32_t start = 0; mask != 0 && start < shape->glyphs.end;) {
        uint32_t end = otSyllableEnd(shape->glyphs, start);
        uint32_t most = data[start].category == OtUniversal_R ? 1 : 3;
        for (uint32_t i = start; i < end && i < start + most; ++i)
            data[i].mask |= mask;
        start = end;
    }
    if (!plan->isCursive)
        selectPlaces(shape);
}

void otUniversalFindRephas(OtShape* shape) {
    OtGlyph* data = shape->glyphs.storage.data;
    uint32_t mask = shape->plan->parts[OtPart_Repha].mask;
    for (uint32_t start = 0; mask != 0 && start < shape->glyphs.end;) {
        uint32_t end = otSyllableEnd(shape->glyphs, start);
        for (uint32_t i = start; i < end && (data[i].mask & mask) != 0; ++i) {
            if ((data[i].flags & OtGlyphFlag_Substituted) == 0)
                continue;
            data[i].category = OtUniversal_R;
            break;
        }
        start = end;
    }
}

void otUniversalFindPrebases(OtShape* shape) {
    OtGlyph* data = shape->glyphs.storage.data;
    for (uint32_t start = 0; start < shape->glyphs.end;) {
        uint32_t end = otSyllableEnd(shape->glyphs, start);
        for (uint32_t i = start; i < end; ++i) {
            if ((data[i].flags & OtGlyphFlag_Substituted) == 0)
                continue;
            data[i].category = OtUniversal_VPre;
            break;
        }
        start = end;
    }
}

void otUniversalReorder(OtShape* shape, uint32_t start, uint32_t end) {
    OtGlyph* data = shape->glyphs.storage.data;
    auto isHalant = [&](uint32_t at) { return otIsWholly(data[at], kHalants); };

    // A repha goes after the base, before what is around it.
    if (data[start].category == OtUniversal_R && end - start > 1) {
        uint32_t to = start + 1;
        while (to < end && !otIsOf(data[to], kAroundBase) && !isHalant(to))
            ++to;
        --to;
        otGlyphsMergeInput(&shape->glyphs, start, to + 1);
        otMoveGlyph(data, start, to);
    }

    // What goes before the base goes to the start of the syllable, or after the last halant before it.
    uint32_t to = start;
    for (uint32_t i = start; i < end; ++i) {
        if (isHalant(i)) {
            to = i + 1;
        } else if (to < i && otIsOf(data[i], kPrebases) &&
                ((data[i].ligature & kOtLigatureSelf) != 0 || (data[i].ligature & 0xf) == 0)) {
            // Of the glyphs that one was split into, only the first moves.
            otGlyphsMergeInput(&shape->glyphs, to, i + 1);
            otMoveGlyph(data, i, to);
        }
    }
}

} // namespace pr_impl
