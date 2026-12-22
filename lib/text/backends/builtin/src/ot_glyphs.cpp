// Passes over the glyphs of a run.

#include "text/backends/builtin/src/ot_glyphs.h"

#include "pr/integer.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

// The room that a pass makes when its output catches up with its input: some glyphs, and a fraction of the input, so
// that a pass that splits every glyph moves the input few times.
constexpr uint32_t kGapGrowth = 32;
constexpr uint32_t kGapGrowthDivisor = 2;

// Gives the glyphs [start, end) the least of their clusters, along with the glyphs around them, within [first, last),
// that share a cluster with those at the ends. Returns that cluster.
uint32_t mergeClusters(OtGlyph* glyphs, uint32_t first, uint32_t last, uint32_t start, uint32_t end) {
    uint32_t cluster = glyphs[start].cluster;
    for (uint32_t i = start + 1; i < end; ++i)
        cluster = glyphs[i].cluster < cluster ? glyphs[i].cluster : cluster;
    uint32_t firstCluster = glyphs[start].cluster;
    uint32_t lastCluster = glyphs[end - 1].cluster;
    while (start > first && glyphs[start - 1].cluster == firstCluster)
        --start;
    while (end < last && glyphs[end].cluster == lastCluster)
        ++end;
    for (uint32_t i = start; i < end; ++i)
        glyphs[i].cluster = cluster;
    return cluster;
}

} // namespace

void otGlyphsBegin(OtGlyphs* glyphs) {
    glyphs->done = 0;
    glyphs->next = 0;
}

void otGlyphsFinish(OtGlyphs* glyphs) {
    otGlyphsKeep(glyphs, glyphs->remaining());
    glyphs->end = glyphs->done;
    otGlyphsBegin(glyphs);
}

void otGlyphsKeep(OtGlyphs* glyphs, uint32_t count) {
    if (glyphs->done != glyphs->next) {
        OtGlyph* data = glyphs->storage.data;
        prMemMove(data + glyphs->done, data + glyphs->next, size_t(count) * sizeof(OtGlyph));
    }
    glyphs->done += count;
    glyphs->next += count;
}

void otGlyphsMoveTo(OtGlyphs* glyphs, uint32_t count) {
    if (count >= glyphs->done) {
        uint32_t forward = count - glyphs->done;
        otGlyphsKeep(glyphs, forward < glyphs->remaining() ? forward : glyphs->remaining());
        return;
    }
    uint32_t back = glyphs->done - count;
    OtGlyph* data = glyphs->storage.data;
    if (glyphs->done != glyphs->next)
        prMemMove(data + glyphs->next - back, data + count, size_t(back) * sizeof(OtGlyph));
    glyphs->done = count;
    glyphs->next -= back;
}

void otGlyphsReserve(OtGlyphs* glyphs, uint32_t count) {
    uint32_t gap = glyphs->next - glyphs->done;
    if (gap >= count)
        return;
    uint32_t growth = count - gap + kGapGrowth + glyphs->remaining() / kGapGrowthDivisor;
    glyphs->storage.resize(glyphs->end + growth);
    OtGlyph* data = glyphs->storage.data;
    prMemMove(data + glyphs->next + growth, data + glyphs->next, size_t(glyphs->remaining()) * sizeof(OtGlyph));
    glyphs->next += growth;
    glyphs->end += growth;
}

void otGlyphsDrop(OtGlyphs* glyphs) {
    OtGlyph* data = glyphs->storage.data;
    uint32_t cluster = data[glyphs->next].cluster;
    bool survives = (glyphs->remaining() > 1 && data[glyphs->next + 1].cluster == cluster) ||
        (glyphs->done != 0 && data[glyphs->done - 1].cluster == cluster);
    if (!survives && glyphs->done != 0) {
        uint32_t before = data[glyphs->done - 1].cluster;
        for (uint32_t i = glyphs->done; cluster < before && i > 0 && data[i - 1].cluster == before; --i)
            data[i - 1].cluster = cluster;
    } else if (!survives && glyphs->remaining() > 1) {
        otGlyphsMergeInput(glyphs, glyphs->next, glyphs->next + 2);
    }
    ++glyphs->next;
}

void otGlyphsMergeInput(OtGlyphs* glyphs, uint32_t start, uint32_t end) {
    if (end - start < 2)
        return;
    OtGlyph* data = glyphs->storage.data;
    uint32_t before = data[start].cluster;
    uint32_t cluster = mergeClusters(data, glyphs->next, glyphs->end, start, end);
    // The glyphs that the first shares its cluster with may already be output.
    if (cluster == before || data[glyphs->next].cluster != cluster)
        return;
    for (uint32_t i = glyphs->done; i > 0 && data[i - 1].cluster == before; --i)
        data[i - 1].cluster = cluster;
}

void otGlyphsMergeOutput(OtGlyphs* glyphs, uint32_t start, uint32_t end) {
    if (end - start < 2)
        return;
    OtGlyph* data = glyphs->storage.data;
    uint32_t after = data[end - 1].cluster;
    uint32_t cluster = mergeClusters(data, 0, glyphs->done, start, end);
    if (data[glyphs->done - 1].cluster != cluster)
        return;
    for (uint32_t i = glyphs->next; i < glyphs->end && data[i].cluster == after; ++i)
        data[i].cluster = cluster;
}

void otStartsOpen(OtStarts* starts, const OtGlyph* glyphs, uint32_t count, uint64_t kinds) {
    starts->words = (count + 63) / 64;
    starts->rows = 0;
    starts->isValid = true;
    starts->sets.reserve(kOtLookupBits * starts->words);
    for (uint32_t i = 0; i < count; ++i)
        otStartsAdd(starts, i, glyphs[i].lookups & kinds);
}

void otStartsAdd(OtStarts* starts, uint32_t glyph, uint64_t lookups) {
    for (uint64_t bits = lookups; bits != 0; bits &= bits - 1) {
        uint32_t row = prU64LowestBit(bits);
        uint64_t* set = starts->sets.data + size_t(row) * starts->words;
        if ((starts->rows >> row & 1) == 0) {
            for (uint32_t i = 0; i < starts->words; ++i)
                set[i] = 0;
            starts->rows |= uint64_t(1) << row;
        }
        set[glyph / 64] |= uint64_t(1) << glyph % 64;
    }
}

void otGlyphSetCharacter(OtGlyph* glyph, OtFace* face, uint32_t codePoint) {
    OtCharacter character = otFaceCharacter(face, codePoint);
    glyph->codePoint = codePoint;
    glyph->id = character.glyph;
    glyph->traits = character.traits;
}

} // namespace pr_impl
