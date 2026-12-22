// Reading lookup tables and state tables.

#include "text/backends/builtin/src/aat_table.h"

#include "pr/alloc.h"
#include "pr/search.h"

namespace pr_impl {

namespace {

// Returns the value at byte `at`, or kAatMissing if it is past the end.
uint32_t valueAt(OtTable table, uint64_t at, uint32_t valueSize) {
    if (at + valueSize > table.size)
        return kAatMissing;
    if (valueSize == 1)
        return table.uint8At(at);
    return valueSize == 4 ? table.uint32At(at) : table.uint16At(at);
}

// Returns the byte offset of the unit that holds a glyph in the sorted units of a lookup table, or zero for none. A
// unit starts with the last glyph that it holds, and then the first if `isSegment`.
uint64_t findUnit(OtTable lookup, uint16_t glyph, bool isSegment) {
    constexpr uint32_t kUnits = 12;
    uint32_t stride = lookup.uint16At(2);
    if (stride < (isSegment ? 6u : 4u))
        return 0;
    uint32_t count = lookup.recordsAt(kUnits, lookup.uint16At(4), stride);
    uint32_t unit = partitionPoint(0, count, [&](uint32_t i) { return lookup.uint16At(kUnits + i * stride) < glyph; });
    uint64_t at = kUnits + uint64_t(unit) * stride;
    return unit != count && lookup.uint16At(isSegment ? at + 2 : at) <= glyph ? at : 0;
}

} // namespace

uint32_t aatLookup(OtTable lookup, uint16_t glyph, uint32_t glyphCount, uint32_t valueSize) {
    // The last unit of a table may be one for no glyph.
    if (glyph == kAatDeletedGlyph)
        return kAatMissing;
    switch (lookup.size != 0 ? lookup.uint16At(0) : UINT16_MAX) {
        case 0:
            return glyph < glyphCount ? valueAt(lookup, 2 + uint64_t(glyph) * valueSize, valueSize) : kAatMissing;
        case 2: {
            uint64_t at = findUnit(lookup, glyph, true);
            return at != 0 ? valueAt(lookup, at + 4, valueSize) : kAatMissing;
        }
        case 4: {
            uint64_t at = findUnit(lookup, glyph, true);
            if (at == 0)
                return kAatMissing;
            uint32_t index = uint32_t(glyph) - lookup.uint16At(at + 2);
            return valueAt(lookup, lookup.uint16At(at + 4) + uint64_t(index) * valueSize, valueSize);
        }
        case 6: {
            uint64_t at = findUnit(lookup, glyph, false);
            return at != 0 ? valueAt(lookup, at + 2, valueSize) : kAatMissing;
        }
        case 8: {
            uint16_t first = lookup.uint16At(2);
            if (glyph < first || glyph - first >= lookup.uint16At(4))
                return kAatMissing;
            return valueAt(lookup, 6 + uint64_t(glyph - first) * valueSize, valueSize);
        }
        case 10: {
            // The table has a size of value of its own.
            uint32_t size = lookup.uint16At(2);
            uint16_t first = lookup.uint16At(4);
            if (glyph < first || glyph - first >= lookup.uint16At(6) || size == 0 || size > 4)
                return kAatMissing;
            uint32_t value = 0;
            for (uint32_t i = 0; i < size; ++i)
                value = value << 8 | lookup.uint8At(8 + uint64_t(glyph - first) * size + i);
            return value;
        }
        default:
            return kAatMissing;
    }
}

uint32_t aatClassTableValue(OtTable classes, uint16_t glyph, uint32_t valueSize) {
    uint16_t first = classes.uint16At(0);
    if (glyph < first || glyph - first >= classes.uint16At(2))
        return kAatMissing;
    return valueAt(classes, 4 + uint64_t(glyph - first) * valueSize, valueSize);
}

bool aatMachineOpen(OtTable table, bool isExtended, uint8_t valueCount, uint32_t glyphCount, AatMachine* out) {
    out->table = table;
    out->isExtended = isExtended;
    out->valueCount = valueCount;
    out->glyphCount = glyphCount;
    out->classCount = isExtended ? table.uint32At(0) : table.uint16At(0);
    out->classes = table.from(isExtended ? table.uint32At(4) : table.uint16At(2));
    out->states = isExtended ? table.uint32At(8) : table.uint16At(4);
    out->entries = isExtended ? table.uint32At(12) : table.uint16At(6);
    return out->classCount >= AatClass_Count && out->states != 0 && out->entries != 0;
}

void aatMachineReset(AatMachine* machine) {
    if (machine->cachedClasses != nullptr)
        prMemoryFree(machine->cachedClasses);
    machine->cachedClasses = nullptr;
}

uint32_t aatMachineFindClass(const AatMachine* machine, uint16_t glyph) {
    if (glyph == kAatDeletedGlyph)
        return AatClass_DeletedGlyph;
    uint32_t value = 0;
    if (machine->isExtended)
        value = aatLookup(machine->classes, glyph, machine->glyphCount, 2);
    else
        value = aatClassTableValue(machine->classes, glyph, 1);
    return value < machine->classCount ? value : AatClass_OutOfBounds;
}

uint32_t aatMachineClass(AatMachine* machine, uint16_t glyph) {
    if (glyph == kAatDeletedGlyph)
        return AatClass_DeletedGlyph;
    if (machine->cachedClasses == nullptr)
        machine->cachedClasses = allocZeroedArray<uint32_t>(kAatCachedClasses);
    uint32_t& cached = machine->cachedClasses[glyph % kAatCachedClasses];
    if (cached >> 16 != glyph + 1u)
        cached = (glyph + 1u) << 16 | aatMachineFindClass(machine, glyph);
    return cached & 0xffff;
}

AatEntry aatMachineEntry(const AatMachine* machine, uint64_t state, uint32_t classIndex) {
    const OtTable& table = machine->table;
    uint32_t index =
        machine->isExtended ? table.uint16At(state + uint64_t(classIndex) * 2) : table.uint8At(state + classIndex);
    uint64_t at = machine->entries + uint64_t(index) * (4 + machine->valueCount * 2u);
    AatEntry entry{.state = table.uint16At(at), .flags = table.uint16At(at + 2)};
    // The new state is the index of its row, or, in the old form, the byte offset of the row.
    if (machine->isExtended)
        entry.state = machine->states + entry.state * machine->classCount * 2;
    for (uint32_t i = 0; i < machine->valueCount; ++i)
        entry.values[i] = table.uint16At(at + 4 + i * 2);
    return entry;
}

bool aatMachineStartsAt(const AatMachine* machine, uint16_t glyph) {
    AatEntry entry = aatMachineEntry(machine, machine->states, aatMachineFindClass(machine, glyph));
    bool isIdle = entry.state == machine->states && entry.flags == 0;
    // An index of all ones is of nothing. An offset in the older form is of nothing if it is zero.
    uint16_t none = machine->isExtended ? 0xffff : 0;
    for (uint32_t i = 0; i < machine->valueCount; ++i)
        isIdle = isIdle && entry.values[i] == none;
    return !isIdle;
}

} // namespace pr_impl
