#include "text/backends/builtin/src/ot_mark.h"

#include "pr/float.h"
#include "pr/unicode.h"

#include "text/backends/builtin/src/ot_lookup.h"

namespace pr_impl {

namespace {

// The space between a glyph and a mark that does not touch it, as a fraction of an em.
constexpr int32_t kGapDivisor = 16;

// Where the combining classes from 200 on put a mark (table 4-12 of the Unicode Standard).
enum {
    Class_AttachedBelowLeft = 200,
    Class_AttachedBelow = 202,
    Class_AttachedAbove = 214,
    Class_AttachedAboveRight = 216,
    Class_BelowLeft = 218,
    Class_Below = 220,
    Class_BelowRight = 222,
    Class_AboveLeft = 228,
    Class_Above = 230,
    Class_AboveRight = 232,
    Class_DoubleBelow = 233,
    Class_DoubleAbove = 234,
};
typedef uint8_t Class;

// Returns the class of one of those that a mark belongs in. The marks of several scripts have classes of their own,
// which fix their order and not their place, or none. Returns the class unchanged for a mark whose place is in its
// base, and zero for one with a place of its own on the line.
Class placeOf(uint32_t codePoint) {
    uint8_t combining = prUnicodeCombiningClass(codePoint);
    switch (combining) {
        case 0:
            break;
        // Hebrew: the points are below, but for the holam, the rafe, the dots of shin and the varika. The dagesh is in
        // the letter.
        case 10: case 11: case 12: case 13: case 14: case 15: case 16: case 17: case 18: case 20: case 22:
            return Class_Below;
        case 19: case 25:
            return Class_AboveLeft;
        case 23:
            return Class_AttachedAbove;
        case 24:
            return Class_AboveRight;
        case 26:
            return Class_Above;
        // Arabic and Syriac: the signs are above, but for kasratan and kasra.
        case 27: case 28: case 30: case 31: case 33: case 34: case 35: case 36:
            return Class_Above;
        case 29: case 32:
            return Class_Below;
        // Thai and Lao: the vowels below, and the tone marks above.
        case 103:
            return Class_BelowRight;
        case 107:
            return Class_AboveRight;
        case 118:
            return Class_Below;
        case 122:
            return Class_Above;
        // Tibetan.
        case 129: case 132:
            return Class_Below;
        case 130:
            return Class_Above;
        default:
            // The virama of Thai.
            return codePoint == 0xe3a ? Class(Class_BelowRight) : combining;
    }
    // The other signs of Thai and Lao have no class.
    switch (codePoint) {
        case 0xe31: case 0xe34: case 0xe35: case 0xe36: case 0xe37: case 0xe47: case 0xe4c: case 0xe4d: case 0xe4e:
            return Class_AboveRight;
        case 0xeb1: case 0xeb4: case 0xeb5: case 0xeb6: case 0xeb7: case 0xebb: case 0xecc: case 0xecd:
            return Class_Above;
        case 0xebc:
            return Class_Below;
        default:
            return 0;
    }
}

// The bounds of a glyph, or of it with its marks, in font units with y up.
struct Box {
    int32_t left;
    int32_t right;
    int32_t bottom;
    int32_t top;
};

// Finds the bounds of the ink of a glyph. Returns false for a glyph with none.
bool boxOf(const OtShape* shape, uint16_t glyph, Box* out) {
    PrRect bounds = prFontGlyphInkBounds(shape->font->font, glyph);
    float scale = shape->font->advanceScale;
    *out = Box{
        .left = int32_t(prF32Round(bounds.left * scale)),
        .right = int32_t(prF32Round(bounds.right * scale)),
        .bottom = -int32_t(prF32Round(bounds.bottom * scale)),
        .top = -int32_t(prF32Round(bounds.top * scale)),
    };
    return bounds.right > bounds.left && bounds.bottom > bounds.top;
}

// Sets the offset of a mark from the origin of its base, given the bounds of the base with the marks of the same place
// so far, which it adds the mark to.
void placeMark(const OtShape* shape, const OtGlyph& mark, Class place, Box* base, OtPosition* position) {
    Box own;
    if (!boxOf(shape, mark.id, &own))
        return;
    int32_t width = own.right - own.left;
    int32_t height = own.top - own.bottom;
    int32_t gap = int32_t(shape->face->unitsPerEm) / kGapDivisor;
    bool isBackward = shape->direction == PrTextDirection_Rtl;
    switch (place) {
        case Class_DoubleBelow:
        case Class_DoubleAbove:
            // Between the base and the next.
            position->xOffset = (isBackward ? base->left : base->right) - width / 2 - own.left;
            break;
        case Class_AttachedBelowLeft:
        case Class_BelowLeft:
        case Class_AboveLeft:
            position->xOffset = base->left - own.left;
            break;
        case Class_AttachedAboveRight:
        case Class_BelowRight:
        case Class_AboveRight:
            position->xOffset = base->right - width - own.left;
            break;
        default:
            position->xOffset = base->left + (base->right - base->left - width) / 2 - own.left;
            break;
    }
    position->yOffset = 0;
    switch (place) {
        case Class_DoubleBelow:
        case Class_BelowLeft:
        case Class_Below:
        case Class_BelowRight:
            base->bottom -= gap;
            [[fallthrough]];
        case Class_AttachedBelowLeft:
        case Class_AttachedBelow:
            // A mark that is drawn low enough stays where it is.
            position->yOffset = base->bottom - own.top;
            if (position->yOffset > 0) {
                base->bottom -= position->yOffset;
                position->yOffset = 0;
            }
            base->bottom -= height;
            break;
        case Class_DoubleAbove:
        case Class_AboveLeft:
        case Class_Above:
        case Class_AboveRight:
            base->top += gap;
            [[fallthrough]];
        case Class_AttachedAbove:
        case Class_AttachedAboveRight:
            // A mark that is drawn for taller bases comes down half of the way.
            position->yOffset = base->top - own.bottom;
            if (position->yOffset <= 0) {
                int32_t correction = -(position->yOffset / 2);
                base->top += correction;
                position->yOffset += correction;
            }
            base->top += height;
            break;
        default:
            break;
    }
}

// Places the marks (base, end) on the glyph `base`.
void placeAround(OtShape* shape, uint32_t base, uint32_t end) {
    const OtGlyph* data = shape->glyphs.storage.data;
    OtPosition* positions = shape->positions.data;
    bool isForward = shape->isVertical || shape->direction == PrTextDirection_Ltr;
    Box whole;
    if (!boxOf(shape, data[base].id, &whole))
        whole = Box{};
    // The advance is a better guide than the ink to the middle of a glyph, and a space has only that.
    whole.left = 0;
    float advance = prFontGlyphAdvance(shape->font->font, data[base].id, 0);
    whole.right = int32_t(prF32Round(advance * shape->font->advanceScale));
    whole.bottom += positions[base].yOffset;
    whole.top += positions[base].yOffset;

    // The pen is past the base when it comes to a mark, or has yet to pass it right to left.
    int32_t xPen = isForward ? -positions[base].xAdvance : 0;
    int32_t yPen = isForward ? -positions[base].yAdvance : 0;
    uint32_t componentCount = otLigatureCount(data[base]);
    uint32_t lastComponent = UINT32_MAX;
    Class lastPlace = 0;
    Box component = whole;
    Box marked = whole;
    for (uint32_t i = base + 1; i < end; ++i) {
        Class place = (data[i].traits & OtTrait_NonspacingMark) != 0 ? placeOf(data[i].codePoint) : Class(0);
        OtPosition& position = positions[i];
        if (place == 0) {
            xPen += isForward ? -position.xAdvance : position.xAdvance;
            yPen += isForward ? -position.yAdvance : position.yAdvance;
            continue;
        }
        // A mark on a ligature goes on the part of it that its letter became.
        uint32_t own = otLigatureComponent(data[i]);
        bool isOnBase = otLigatureNumber(data[base]) != 0 && otLigatureNumber(data[i]) == otLigatureNumber(data[base]);
        own = isOnBase && own != 0 && own <= componentCount ? own - 1 : componentCount - 1;
        if (componentCount > 1 && own != lastComponent) {
            lastComponent = own;
            lastPlace = 0;
            uint32_t part = shape->direction == PrTextDirection_Ltr ? own : componentCount - 1 - own;
            component = whole;
            component.left = int32_t(int64_t(whole.right) * part / componentCount);
            component.right = component.left + whole.right / int32_t(componentCount);
        }
        if (place != lastPlace) {
            lastPlace = place;
            marked = component;
        }
        placeMark(shape, data[i], place, &marked, &position);
        position.xAdvance = 0;
        position.yAdvance = 0;
        position.xOffset += xPen;
        position.yOffset += yPen;
    }
}

} // namespace

void otShapePlaceMarks(OtShape* shape) {
    const OtGlyph* data = shape->glyphs.storage.data;
    uint32_t count = shape->glyphs.end;
    for (uint32_t base = 0; base < count;) {
        uint32_t end = base + 1;
        while (end < count && (data[end].traits & (OtTrait_Mark | OtTrait_Ignorable)) != 0)
            ++end;
        if (end - base > 1 && (data[base].traits & OtTrait_Mark) == 0)
            placeAround(shape, base, end);
        base = end;
    }
}

} // namespace pr_impl
