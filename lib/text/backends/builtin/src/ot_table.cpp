// Coverage tables and class definitions.

#include "text/backends/builtin/src/ot_table.h"

#include "pr/search.h"

namespace pr_impl {

namespace {

uint16_t load16(const uint8_t* at) {
    return uint16_t(at[0] << 8 | at[1]);
}

// Returns the record that holds `glyph`, or null, of those that the table has from byte 4 on, whose count is before
// them. A record is a first glyph, a last glyph and a value, and they are sorted.
const uint8_t* PR_NULLABLE rangeOf(OtTable table, uint16_t glyph) {
    uint32_t count = table.recordsAt(4, table.uint16At(2), 6);
    const uint8_t* records = table.data + 4;
    uint32_t at = partitionPoint(0, count, [&](uint32_t i) { return load16(records + i * 6 + 2) < glyph; });
    return at != count && load16(records + at * 6) <= glyph ? records + at * 6 : nullptr;
}

} // namespace

uint32_t otCoverageIndex(OtTable coverage, uint16_t glyph) {
    uint16_t format = coverage.uint16At(0);
    if (format == 1) {
        const uint8_t* glyphs = coverage.data + 4;
        uint32_t count = coverage.recordsAt(4, coverage.uint16At(2), 2);
        uint32_t at = partitionPoint(0, count, [&](uint32_t i) { return load16(glyphs + i * 2) < glyph; });
        return at != count && load16(glyphs + at * 2) == glyph ? at : kOtCoverageMissing;
    }
    if (format == 2) {
        const uint8_t* record = rangeOf(coverage, glyph);
        if (record != nullptr)
            return uint32_t(load16(record + 4)) + (glyph - load16(record));
    }
    return kOtCoverageMissing;
}

uint16_t otClass(OtTable classes, uint16_t glyph) {
    uint16_t format = classes.uint16At(0);
    if (format == 1) {
        uint16_t first = classes.uint16At(2);
        if (glyph < first || glyph - first >= classes.uint16At(4))
            return 0;
        return classes.uint16At(6 + uint64_t(glyph - first) * 2);
    }
    if (format == 2) {
        const uint8_t* record = rangeOf(classes, glyph);
        if (record != nullptr)
            return load16(record + 4);
    }
    return 0;
}

} // namespace pr_impl
