// The state of a frame that its decoding stages share.

#include "av1/src/av1_frame_state.h"

#include "pr/align.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/min_max.h"

namespace pr_impl {

namespace {

// The alignment of each array within the state's storage, in bytes.
constexpr uint64_t kArrayAlignment = 64;

// Where each array of the state of a frame lies in its storage.
struct Layout {
    uint32_t cdefCols;
    uint32_t cdefRows;
    uint32_t restorationCols[3];
    uint32_t restorationRows[3];
    uint32_t lfRows[3];
    uint64_t deltaLfsOffset;
    uint64_t blockCopyMvsOffset;
    uint64_t lfOffsets[3];
    uint64_t restorationOffsets[3];
    uint64_t cdefOffset;
    uint64_t total;                 // the bytes of the storage
};

Layout layoutOf(const Av1FrameHeader& header, const Av1ColorConfig& color) {
    const uint32_t miCols = header.miCols;
    const uint32_t miRows = header.miRows;
    // A 128x128 superblock clears the presets of its four 64x64 blocks, even past the frame's edge (AV1 5.11.55).
    Layout layout = {.cdefCols = ((miCols + 31) >> 5) * 2, .cdefRows = ((miRows + 31) >> 5) * 2};
    uint64_t total = alignUp(uint64_t(miCols) * miRows * sizeof(Av1ModeInfo), kArrayAlignment);
    layout.deltaLfsOffset = total;
    if (header.delta.lfPresent)
        total += alignUp(uint64_t(miCols) * miRows * kAv1FrameLfCount, kArrayAlignment);
    layout.blockCopyMvsOffset = total;
    total += alignUp(uint64_t(miCols) * miRows * sizeof(Av1Mv), kArrayAlignment);
    for (uint32_t plane = 0; plane < color.planeCount; ++plane) {
        const uint32_t subX = plane == 0 ? 0 : color.subsamplingX;
        const uint32_t subY = plane == 0 ? 0 : color.subsamplingY;
        layout.lfRows[plane] = (miRows + (1u << subY) - 1) >> subY;
        layout.lfOffsets[plane] = total;
        total += alignUp(uint64_t(miCols) * layout.lfRows[plane] * sizeof(Av1TxSize), kArrayAlignment);
        if (header.restoration.types[plane] != Av1RestorationType_None) {
            const uint32_t unitSize = header.restoration.unitSizes[plane];
            layout.restorationRows[plane] = av1RestorationUnitCount(unitSize, (header.frameHeight + subY) >> subY);
            layout.restorationCols[plane] = av1RestorationUnitCount(unitSize, (header.upscaledWidth + subX) >> subX);
        }
        layout.restorationOffsets[plane] = total;
        total += alignUp(uint64_t(layout.restorationCols[plane]) * layout.restorationRows[plane] *
            sizeof(Av1RestorationUnit), kArrayAlignment);
    }
    layout.cdefOffset = total;
    total += alignUp(uint64_t(layout.cdefCols) * layout.cdefRows, kArrayAlignment);
    layout.total = total;
    return layout;
}

} // namespace

uint32_t av1RestorationUnitCount(uint32_t unitSize, uint32_t frameSize) {
    return max((frameSize + (unitSize >> 1)) / unitSize, 1u);
}

uint64_t av1FrameStateBytes(const Av1FrameHeader& header, const Av1ColorConfig& color) {
    return layoutOf(header, color).total;
}

PrStatus av1FrameStateAllocate(Av1FrameState& state, const Av1FrameHeader& header, const Av1ColorConfig& color,
        Av1Budget& budget) {
    const uint32_t miCols = header.miCols;
    const uint32_t miRows = header.miRows;
    const Layout layout = layoutOf(header, color);
    const uint64_t total = layout.total;
    if (total > state.capacity) {
        av1FrameStateFree(state, budget);
        if (total > SIZE_MAX || !av1BudgetTake(budget, total))
            return PrStatus_Limit;
        state.storage = prMemoryAlloc(size_t(total));
        state.capacity = total;
    }
    uint8_t* storage = static_cast<uint8_t*>(state.storage);
    state.miCols = miCols;
    state.miRows = miRows;
    state.modeInfo = reinterpret_cast<Av1ModeInfo*>(storage);
    state.deltaLfs = nullptr;
    if (header.delta.lfPresent)
        state.deltaLfs = reinterpret_cast<int8_t (*)[kAv1FrameLfCount]>(storage + layout.deltaLfsOffset);
    state.blockCopyMvs = reinterpret_cast<Av1Mv*>(storage + layout.blockCopyMvsOffset);
    state.cdefCols = layout.cdefCols;
    state.cdefRows = layout.cdefRows;
    state.cdefIndices = reinterpret_cast<int8_t*>(storage + layout.cdefOffset);
    prMemFill(state.cdefIndices, 0xFF, size_t(layout.cdefCols) * layout.cdefRows);
    for (uint32_t plane = 0; plane < 3; ++plane) {
        state.loopFilterTxSizes[plane] = nullptr;
        state.restorationUnits[plane] = nullptr;
        state.restorationCols[plane] = layout.restorationCols[plane];
        state.restorationRows[plane] = layout.restorationRows[plane];
        if (plane >= color.planeCount)
            continue;
        state.loopFilterTxSizes[plane] = reinterpret_cast<Av1TxSize*>(storage + layout.lfOffsets[plane]);
        prMemZero(state.loopFilterTxSizes[plane], size_t(miCols) * layout.lfRows[plane] * sizeof(Av1TxSize));
        Av1RestorationUnit* units = reinterpret_cast<Av1RestorationUnit*>(storage + layout.restorationOffsets[plane]);
        state.restorationUnits[plane] = units;
        prMemZero(units,
            size_t(layout.restorationCols[plane]) * layout.restorationRows[plane] * sizeof(Av1RestorationUnit));
    }
    return PrStatus_Ok;
}

void av1FrameStateFree(Av1FrameState& state, Av1Budget& budget) {
    prMemoryFree(state.storage);
    av1BudgetGive(budget, state.capacity);
    state = {};
}

} // namespace pr_impl
