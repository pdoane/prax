#include "text/backends/builtin/src/aat_kern.h"

#include "pr/alloc.h"
#include "pr/float.h"

#include "text/backends/builtin/src/ot_lookup.h"

namespace pr_impl {

namespace {

// The size at which text that gives none is tracked.
constexpr float kDefaultSize = 12;

// Calls `apply(left, right)` for each pair of glyphs that are beside each other on the line and are kerned, which marks
// are not, nor glyphs that kerning is off for. The places of deleted glyphs are not between their neighbors.
template <typename Apply>
void forEachPair(const OtShape* shape, Apply apply) {
    const OtGlyph* data = shape->glyphs.storage.data;
    uint32_t mask = shape->plan->kernMask;
    bool isBackward = shape->direction == PrTextDirection_Rtl;
    uint32_t before = UINT32_MAX;
    for (uint32_t i = 0; i < shape->glyphs.end; ++i) {
        if (data[i].id == kAatDeletedGlyph || otIsMark(data[i]) || otPassesOver(data[i], 0))
            continue;
        if (before != UINT32_MAX && (data[before].mask & mask) != 0 && (data[i].mask & mask) != 0)
            apply(isBackward ? i : before, isBackward ? before : i);
        before = i;
    }
}

// Applies every subtable that kerns pairs along the line. Their sum for a pair is cached.
void applyPairs(OtShape* shape) {
    const OtPlan* plan = shape->plan;
    const AatFace& face = shape->face->apple;
    const OtGlyph* data = shape->glyphs.storage.data;
    OtPairCache* pairs = otPairCache(&shape->plan->kernPairs);
    auto read = [&](uint16_t left, uint16_t right) {
        OtPairValue sum{.pair = uint32_t(left) << 16 | right, .isFound = 1};
        for (const AatKern& kern : *plan->kerns) {
            if (aatKernIsOfPairs(kern) && !kern.isVertical && !kern.isCrossStream && !kern.isBackward)
                sum.advance += aatKernPair(&face, kern, left, right);
        }
        return sum;
    };
    forEachPair(shape, [&](uint32_t left, uint32_t right) {
        int32_t value = otPairFind(pairs, data[left].id, data[right].id, read).advance;
        if (value == 0)
            return;
        // Each glyph takes half of the space, so that a mark between them stays by its base.
        int32_t half = value >> 1;
        OtPosition* positions = shape->positions.data;
        positions[left].xAdvance += half;
        positions[right].xAdvance += value - half;
        positions[right].xOffset += value - half;
    });
}

// Moves a glyph across the line, which the glyphs after it on the line follow until one is back on it.
void moveAcross(OtShape* shape, uint32_t glyph, int32_t value) {
    // The value that brings a glyph back to the line.
    constexpr int32_t kBack = -0x8000;
    OtPosition& position = shape->positions.data[glyph];
    int32_t& offset = shape->isVertical ? position.xOffset : position.yOffset;
    if (value == kBack) {
        position.attachment = OtAttachment_None;
        position.parent = 0;
        offset = 0;
    } else if (position.attachment != OtAttachment_None) {
        offset += value;
        shape->hasAttachments = true;
    }
}

// Attaches every glyph to the one before it on the line, so that they move across it together.
void joinAll(OtShape* shape) {
    bool isForward = shape->isVertical || shape->direction == PrTextDirection_Ltr;
    uint32_t first = isForward ? 0 : shape->glyphs.end - 1;
    for (uint32_t i = 0; i < shape->glyphs.end; ++i) {
        shape->positions.data[i].attachment = OtAttachment_Cursive;
        shape->positions.data[i].parent = i == first ? 0 : (isForward ? -1 : 1);
    }
}

// Runs the machine of a subtable over the glyphs, which stay in their places. `transition` is called with each entry
// and the glyph that it is for, or the count of glyphs at the end of the text.
template <typename Transition>
void runMachine(OtShape* shape, AatKern& kern, uint64_t bit, Transition transition) {
    const OtGlyph* data = shape->glyphs.storage.data;
    AatMachine& machine = kern.machine;
    uint32_t count = shape->glyphs.end;
    bool isReversed = kern.isBackward != (shape->direction == PrTextDirection_Rtl);
    auto glyphAt = [&](uint32_t i) { return isReversed ? count - 1 - i : i; };
    uint64_t state = machine.states;
    for (uint32_t i = 0;;) {
        while (state == machine.states && i < count && (data[glyphAt(i)].lookups & bit) == 0)
            ++i;
        uint32_t glyph = i < count ? glyphAt(i) : count;
        uint32_t classIndex = i < count ? aatMachineClass(&machine, data[glyph].id) : uint32_t(AatClass_EndOfText);
        AatEntry entry = aatMachineEntry(&machine, state, classIndex);
        transition(entry, glyph);
        state = entry.state;
        if (i == count)
            break;
        // The states of a font may stay at a glyph without end.
        if ((entry.flags & kAatDontAdvance) == 0 || shape->budget-- <= 0)
            ++i;
    }
}

// Applies a machine that puts glyphs on a stack, and kerns those on it.
void applyMachine(OtShape* shape, AatKern& kern, uint64_t bit) {
    constexpr uint16_t kReset = 0x2000;         // in the flags of an entry of kerx
    constexpr uint16_t kValueOffset = 0x3fff;   // in those of kern, whose values are at an offset
    constexpr uint32_t kMaxDepth = 8;
    OtTable table = kern.machine.table;
    OtTable values = kern.isExtended ? table.follow32(16) : table;
    uint32_t stride = (kern.tupleCount != 0 ? kern.tupleCount : 1) * 2;
    uint32_t mask = shape->plan->kernMask;
    uint32_t stack[kMaxDepth];
    uint32_t depth = 0;
    runMachine(shape, kern, bit, [&](const AatEntry& entry, uint32_t glyph) {
        if (kern.isExtended && (entry.flags & kReset) != 0)
            depth = 0;
        if ((entry.flags & kAatMark) != 0) {
            if (depth < kMaxDepth)
                stack[depth++] = glyph;
            else
                depth = 0;
        }
        uint64_t at = kern.isExtended ? uint64_t(entry.values[0]) * 2 : entry.flags & kValueOffset;
        if (kern.isExtended ? entry.values[0] == 0xffff : at == 0)
            return;
        // Each value is for the glyph on top of the stack, and an odd one is the last.
        for (bool isLast = false; !isLast && depth != 0; at += stride) {
            if (at + 2 > values.size) {
                depth = 0;
                return;
            }
            uint32_t target = stack[--depth];
            int32_t value = values.int16At(at);
            if (target == shape->glyphs.end)
                continue;
            isLast = (value & 1) != 0;
            value &= ~1;
            if (kern.isCrossStream) {
                moveAcross(shape, target, value);
            } else if ((shape->glyphs.storage.data[target].mask & mask) != 0) {
                OtPosition& position = shape->positions.data[target];
                (shape->isVertical ? position.yAdvance : position.xAdvance) += value;
                (shape->isVertical ? position.yOffset : position.xOffset) += value;
            }
        }
    });
}

// Returns an anchor of a glyph, from ankr.
PrIVec2 anchorOf(const AatFace& face, uint16_t glyph, uint32_t index) {
    uint32_t offset = aatLookup(face.anchors.follow32(4), glyph, face.glyphCount, 2);
    if (offset == kAatMissing)
        return PrIVec2{0, 0};
    OtTable anchors = face.anchors.follow32(8).from(offset);
    if (index >= anchors.uint32At(0))
        return PrIVec2{0, 0};
    uint64_t at = 4 + uint64_t(index) * 4;
    return PrIVec2{anchors.int16At(at), anchors.int16At(at + 2)};
}

// Applies a machine that attaches the current glyph to the marked one, a point of each at the same place.
void applyAttach(OtShape* shape, AatKern& kern, uint64_t bit) {
    // How the points are given, in the high bits of the subtable's flags. The first kind is points of the outlines.
    constexpr uint32_t kAnchors = 1;
    constexpr uint32_t kCoordinates = 2;
    const AatFace& face = shape->face->apple;
    const OtGlyph* data = shape->glyphs.storage.data;
    OtTable table = kern.machine.table;
    uint32_t flags = table.uint32At(16);
    uint32_t kind = flags >> 30;
    OtTable actions = table.from(flags & 0xffffff);
    uint32_t mark = UINT32_MAX;
    runMachine(shape, kern, bit, [&](const AatEntry& entry, uint32_t glyph) {
        uint32_t index = entry.values[0];
        if (mark != UINT32_MAX && index != 0xffff && glyph != shape->glyphs.end) {
            PrIVec2 to{0, 0};
            PrIVec2 from{0, 0};
            if (kind == kAnchors) {
                to = anchorOf(face, data[mark].id, actions.uint16At(uint64_t(index) * 4));
                from = anchorOf(face, data[glyph].id, actions.uint16At(uint64_t(index) * 4 + 2));
            } else if (kind == kCoordinates) {
                to = PrIVec2{actions.int16At(uint64_t(index) * 8), actions.int16At(uint64_t(index) * 8 + 2)};
                from = PrIVec2{actions.int16At(uint64_t(index) * 8 + 4), actions.int16At(uint64_t(index) * 8 + 6)};
            }
            OtPosition& position = shape->positions.data[glyph];
            position.xOffset = to.x - from.x;
            position.yOffset = to.y - from.y;
            position.attachment = OtAttachment_Mark;
            position.parent = int32_t(mark) - int32_t(glyph);
            shape->hasAttachments = true;
        }
        if ((entry.flags & kAatMark) != 0)
            mark = glyph != shape->glyphs.end ? glyph : UINT32_MAX;
    });
}

// Returns the value of a track at a size, between those of the sizes that the table has.
float trackValue(OtTable tracking, uint64_t track, OtTable sizes, uint32_t sizeCount, float size) {
    OtTable values = tracking.follow16(track + 6);
    auto sizeAt = [&](uint32_t i) { return float(int32_t(sizes.uint32At(uint64_t(i) * 4))) / 65536; };
    uint32_t next = 0;
    while (next < sizeCount && sizeAt(next) < size)
        ++next;
    if (next == 0 || next == sizeCount)
        return sizeCount != 0 ? values.int16At(uint64_t(next == 0 ? 0 : sizeCount - 1) * 2) : 0;
    float before = sizeAt(next - 1);
    float t = (size - before) / (sizeAt(next) - before);
    float from = values.int16At(uint64_t(next - 1) * 2);
    return from + t * (values.int16At(uint64_t(next) * 2) - from);
}

} // namespace

void aatShapeKern(OtShape* shape) {
    const OtPlan* plan = shape->plan;
    bool hasPairs = false;
    bool isJoined = false;
    for (uint32_t i = 0; i < plan->kerns->count && shape->glyphs.end != 0; ++i) {
        AatKern& kern = plan->kerns->data[i];
        uint64_t bit = otLookupBit(plan->lookups[OtLayout_Positioning].count + i);
        if (kern.isVertical != shape->isVertical || (shape->lookups & bit) == 0)
            continue;
        if (kern.isCrossStream && !isJoined) {
            isJoined = true;
            joinAll(shape);
        }
        if (kern.kind == AatKernKind_Attach) {
            applyAttach(shape, kern, bit);
        } else if (kern.kind == AatKernKind_Machine) {
            if (kern.isCrossStream || plan->kernMask != 0)
                applyMachine(shape, kern, bit);
        } else if (kern.isBackward || plan->kernMask == 0) {
            continue;
        } else if (kern.isCrossStream) {
            forEachPair(shape, [&](uint32_t left, uint32_t right) {
                const OtGlyph* data = shape->glyphs.storage.data;
                int32_t value = aatKernPair(&shape->face->apple, kern, data[left].id, data[right].id);
                if (value == 0)
                    return;
                OtPosition& position = shape->positions.data[right];
                (shape->isVertical ? position.xOffset : position.yOffset) = value;
                shape->hasAttachments = true;
            });
        } else {
            hasPairs = !shape->isVertical;
        }
    }
    if (hasPairs)
        applyPairs(shape);
}

void aatShapeTrack(OtShape* shape) {
    OtTable tracking = shape->face->apple.tracking;
    OtTable direction = tracking.follow16(shape->isVertical ? 8 : 6);
    uint32_t trackCount = direction.recordsAt(8, direction.uint16At(0), 8);
    uint32_t sizeCount = direction.uint16At(2);
    if (trackCount == 0)
        return;
    OtTable sizes = tracking.follow32(uint64_t(direction.data - tracking.data) + 4);
    float size = shape->run->size > 0 ? shape->run->size : kDefaultSize;
    // The tracks are from the tightest to the loosest. Track zero is that of plain text.
    auto trackAt = [&](uint32_t i) { return float(int32_t(direction.uint32At(8 + uint64_t(i) * 8))) / 65536; };
    auto valueAt = [&](uint32_t i) {
        uint64_t record = uint64_t(direction.data - tracking.data) + 8 + uint64_t(i) * 8;
        return trackValue(tracking, record, sizes, sizeCount, size);
    };
    uint32_t next = 0;
    while (next + 1 < trackCount && trackAt(next) < 0)
        ++next;
    float value = valueAt(next);
    if (trackAt(next) > 0 && next != 0) {
        float before = trackAt(next - 1);
        float from = valueAt(next - 1);
        value = from + (value - from) * -before / (trackAt(next) - before);
    }
    int32_t space = int32_t(prF32Round(value));
    if (space == 0)
        return;
    const OtGlyph* data = shape->glyphs.storage.data;
    for (uint32_t i = 0; i < shape->glyphs.end; ++i) {
        // The marks of a character are not spaced from it.
        if ((data[i].traits & (OtTrait_Mark | OtTrait_Ignorable)) != 0)
            continue;
        if (shape->isVertical)
            shape->positions.data[i].yAdvance += space;
        else
            shape->positions.data[i].xAdvance += space;
    }
}

} // namespace pr_impl
