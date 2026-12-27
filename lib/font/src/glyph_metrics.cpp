// The advances and side bearings of glyphs.

#include "font/src/glyph_metrics.h"

#include "pr/search.h"

namespace pr_impl {

namespace {

constexpr uint32_t kHhea = 0x68686561;           // 'hhea'
constexpr uint32_t kHmtx = 0x686d7478;           // 'hmtx'
constexpr uint32_t kVhea = 0x76686561;           // 'vhea'
constexpr uint32_t kVmtx = 0x766d7478;           // 'vmtx'
constexpr uint32_t kHvar = 0x48564152;           // 'HVAR'
constexpr uint32_t kVvar = 0x56564152;           // 'VVAR'
constexpr uint32_t kVorg = 0x564f5247;           // 'VORG'
constexpr uint32_t kOs2 = 0x4f532f32;            // 'OS/2'

// The fields of HVAR and VVAR that hold the offsets of their delta-set index maps.
constexpr uint32_t kAdvanceMap = 8;
constexpr uint32_t kOriginMap = 20;

// Returns the delta that HVAR or VVAR gives the glyph by the map at byte `map`, rounded to whole units, or 0 at the
// default instance.
int32_t metricDelta(SfntTable table, uint32_t map, SfntCoords coords, uint32_t glyph) {
    if (table.size == 0 || coords.count == 0)
        return 0;
    SfntTable store = table.from(table.uint32At(4));
    uint32_t mapping = table.uint32At(map);
    uint16_t outer = 0;
    uint16_t inner = 0;
    sfntDeltaSetIndex(mapping != 0 ? table.from(mapping) : SfntTable{nullptr, 0}, glyph, &outer, &inner);
    float delta = sfntVariationDelta(store, outer, inner, coords);
    return int32_t(delta < 0 ? delta - 0.5f : delta + 0.5f);
}

} // namespace

void fontGlyphMetricsOpen(const Sfnt& sfnt, FontGlyphMetricTables* out) {
    *out = FontGlyphMetricTables{};
    SfntTable hhea = sfntTable(sfnt, kHhea);
    out->hmtx = sfntTable(sfnt, kHmtx);
    uint32_t horizontal = hhea.uint16At(34);
    out->horizontalCount = out->hmtx.size >= horizontal * 4 ? horizontal : out->hmtx.size / 4;
    SfntTable vhea = sfntTable(sfnt, kVhea);
    out->vmtx = sfntTable(sfnt, kVmtx);
    uint32_t vertical = vhea.size != 0 ? vhea.uint16At(34) : 0;
    out->verticalCount = out->vmtx.size >= vertical * 4 ? vertical : out->vmtx.size / 4;
    out->hvar = sfntTable(sfnt, kHvar);
    out->vvar = sfntTable(sfnt, kVvar);
    out->vorg = sfntTable(sfnt, kVorg);
    SfntTable os2 = sfntTable(sfnt, kOs2);
    if (os2.size >= 74) {
        out->ascender = os2.int16At(68);
        out->descender = os2.int16At(70);
    } else {
        out->ascender = hhea.int16At(4);
        out->descender = hhea.int16At(6);
    }
}

bool fontGlyphMetricsVariesHorizontal(const FontGlyphMetricTables& tables) {
    return tables.hvar.size != 0;
}

bool fontGlyphMetricsVariesVertical(const FontGlyphMetricTables& tables) {
    return tables.vvar.size != 0;
}

void fontGlyphMetricsHorizontal(const FontGlyphMetricTables& tables, SfntCoords coords, uint32_t glyph,
        int32_t* advance, int32_t* lsb) {
    uint32_t count = tables.horizontalCount;
    if (count == 0) {
        *advance = 0;
        *lsb = 0;
        return;
    }
    // Past the long metrics, the advance of the last repeats, and a short array of left side bearings follows.
    if (glyph < count) {
        *advance = tables.hmtx.uint16At(glyph * 4);
        *lsb = tables.hmtx.int16At(glyph * 4 + 2);
    } else {
        *advance = tables.hmtx.uint16At((count - 1) * 4);
        *lsb = tables.hmtx.int16At(count * 4 + (glyph - count) * 2);
    }
    *advance += metricDelta(tables.hvar, kAdvanceMap, coords, glyph);
}

void fontGlyphMetricsVertical(const FontGlyphMetricTables& tables, SfntCoords coords, uint32_t glyph, int32_t yMax,
        int32_t* advance, int32_t* tsb) {
    uint32_t count = tables.verticalCount;
    if (count == 0) {
        *tsb = tables.ascender - yMax;
        int32_t extent = int32_t(tables.ascender) - tables.descender;
        *advance = extent < 0 ? -extent : extent;
        return;
    }
    if (glyph < count) {
        *advance = tables.vmtx.uint16At(glyph * 4);
        *tsb = tables.vmtx.int16At(glyph * 4 + 2);
    } else {
        *advance = tables.vmtx.uint16At((count - 1) * 4);
        *tsb = tables.vmtx.int16At(count * 4 + (glyph - count) * 2);
    }
    *advance += metricDelta(tables.vvar, kAdvanceMap, coords, glyph);
}

bool fontGlyphMetricsOrigin(const FontGlyphMetricTables& tables, SfntCoords coords, uint32_t glyph, int32_t* y) {
    if (tables.vorg.uint16At(0) != 1)
        return false;
    // A default, then the glyphs with an origin of their own, sorted.
    constexpr uint32_t kRecords = 8;
    *y = tables.vorg.int16At(4);
    uint32_t count = tables.vorg.uint16At(6);
    // A record past the end of the table reads as zero, and ends the search below it.
    uint32_t found = partitionPoint(0, count, [&](uint32_t i) {
        uint32_t record = kRecords + i * 4;
        return tables.vorg.uint16At(record) < glyph && record + 4 <= tables.vorg.size;
    });
    if (found < count && tables.vorg.uint16At(kRecords + found * 4) == glyph)
        *y = tables.vorg.int16At(kRecords + found * 4 + 2);
    // Without a map, VVAR has no deltas of the origins.
    if (tables.vvar.uint32At(kOriginMap) != 0)
        *y += metricDelta(tables.vvar, kOriginMap, coords, glyph);
    return true;
}

} // namespace pr_impl
