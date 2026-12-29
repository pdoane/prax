// What the GPU executor derives from a pass of a stream: its instances and records in one buffer of the device, and its
// runs. The stream lays out its instances and records as the shaders read them (draw_stream.h); the encoder adds what
// the device holds: its paths' coverage textures, its ramps' places in the buffer of ramps, and its images' textures.

#include "draw/backends/gpu/src/draw_gpu_segment.h"

#include "pr/align.h"
#include "pr/color.h"
#include "pr/float.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

// Returns the place of a ramp's table in the encoder's buffer of ramps, which a segment then holds: the place of its
// key, or a free one that its table and cells are written into, in a larger buffer if the buffer has none. Returns
// kArrayMissing if the device has no memory for a larger buffer.
uint32_t rampPlace(DrawGpuEncoder& e, const PrDrawRampTable& table) {
    DrawGpuRamps& ramps = e.ramps;
    uint32_t at = ramps.keys.find(table.key, [&](uint32_t i) { return ramps.places.data[i].key; });
    if (at != kHashMissing) {
        ++ramps.places.data[at].references;
        return at;
    }
    at = 0;
    while (at < ramps.places.count && ramps.places.data[at].references != 0)
        ++at;
    if (at == ramps.places.count) {
        ramps.places.push(DrawGpuRamp{});
        uint32_t from = ramps.bytes.count;
        ramps.bytes.resize(ramps.places.count * kDrawGpuRampBytes);
        prMemZero(ramps.bytes.data + from, ramps.bytes.count - from);
    }
    static_assert(kPrDrawPlanRampSteps == kDrawGpuRampResolution, "the shaders read the plan's cells");
    static_assert(sizeof(table.cells) == kDrawGpuRampBytes);
    uint8_t* place = ramps.bytes.data + size_t(at) * kDrawGpuRampBytes;
    prMemCopy(place, table.cells, kDrawGpuRampBytes);
    if (ramps.places.count > ramps.capacity) {
        uint32_t capacity = ramps.capacity * 2 > ramps.places.count ? ramps.capacity * 2 : ramps.places.count;
        capacity = capacity < 16 ? 16 : capacity;
        PrGpuBufferDesc desc{
            .size = uint64_t(capacity) * kDrawGpuRampBytes,
            .usage = e.slots ? PrGpuBufferUsageFlags(PrGpuBufferUsageFlag_Storage) : PrGpuBufferUsageFlags(0),
            .memory = PrGpuMemory_Device,
            .name = "draw ramps",
        };
        PrGpuBuffer buffer{};
        if (prGpuBufferCreate(e.device, &desc, &buffer) != PrStatus_Ok)
            return kArrayMissing;
        prGpuBufferRelease(e.device, ramps.buffer);
        ramps.buffer = buffer;
        ramps.capacity = capacity;
        prGpuBufferUpload(e.device, buffer, 0, ramps.bytes.data, ramps.bytes.count);
    } else {
        prGpuBufferUpload(e.device, ramps.buffer, uint64_t(at) * kDrawGpuRampBytes, place, kDrawGpuRampBytes);
    }
    ramps.places.data[at] = DrawGpuRamp{.key = table.key, .references = 1};
    ramps.keys.insert(table.key, at);
    return at;
}

// Takes the texture that the paints of a stream's image sample, and writes where they sample it to `place`: the texture
// that holds the image, at the image's texels in it, wherever its paints may read it there, and otherwise a flat
// texture made of it (pr/texture_flat.h) that holds what they read alone. A copy is made only for what the paints
// cannot read in place: part of a texture that they would read past (PrDrawStreamImageFlags), straight alpha that a
// filter reads, or a limit that the texels may pass; and a picture of Y'CbCr is resolved into RGB. A copy keeps levels
// where the paints read them. Counts how the image is read in `reads`. An image whose texture cannot be taken samples a
// texture of none. Returns false if the texture is not held.
bool streamImage(DrawGpuEncoder& e, const PrDrawStreamImage& image, PrGpuTexture* out, PrDrawStreamImagePlace* place,
        PrDrawImageStats& reads) {
    const PrDrawPlanImage& plan = image.image;
    *out = PrGpuTexture{};
    *place = PrDrawStreamImagePlace{.rect = PrRect{0, 0, 1, 1}};
    if (plan.texture.id == 0)
        return false;
    const PrRect& t = image.texels;
    const PrVec2 size{float(plan.extent.x), float(plan.extent.y)};
    const bool whole = t.left == 0 && t.top == 0 && t.right == size.x && t.bottom == size.y;
    const bool planar = prGpuFormatFamily(plan.format) == PrGpuFormatFamily_Planar;
    // Within its rect, its paints' taps reach no further than half a texel of the source past a point at an edge
    // texel's center, which a version of at least the source's texels holds to its own edge texels.
    const bool covers = prRectWidth(t) >= prRectWidth(image.rect) - 1e-3f && prRectHeight(t) >= prRectHeight(image.rect) - 1e-3f;
    const bool within = (image.flags & PrDrawStreamImageFlag_Oversample) != 0 ||
        ((image.flags & PrDrawStreamImageFlag_Within) != 0 && covers);
    const bool extract = !whole && (planar || (image.flags & PrDrawStreamImageFlag_Whole) != 0 || !within);
    const bool nearest = image.sampling == PrDrawSampling_Nearest;
    const bool straight = plan.alpha == PrTextureAlpha_Straight;
    const bool limited = prTextureFlatLimits(plan.format, image.limit);
    PrTextureFlatAsk ask{.limit = image.limit, .straight = nearest};
    if (extract) {
        ask.region = t;
        ask.extent = PrUVec2{
            uint32_t(prF32Max(prF32Round(prRectWidth(t)), 1)),
            uint32_t(prF32Max(prF32Round(prRectHeight(t)), 1)),
        };
    }
    ask.levels = plan.levelCount > 1 && image.sampling == PrDrawSampling_Mipmap;
    const bool copied = extract || limited || (straight && !nearest);
    if (extract)
        ++reads.extracted;
    else if (limited)
        ++reads.limited;
    else if (straight && !nearest)
        ++reads.premultiplied;
    else if (planar)
        ++reads.resolved;
    else
        ++reads.inPlace;
    if (!copied) {
        place->rect = PrRect{t.left / size.x, t.top / size.y, t.right / size.x, t.bottom / size.y};
        place->straight = straight;
    }
    const PrTextureView view{
        .texture = plan.texture,
        .format = plan.format,
        .alpha = plan.alpha,
        .ycbcr = plan.ycbcr,
        .extent = plan.extent,
        .layer = plan.layer,
        .levelCount = plan.levelCount,
        .rect = PrRect{0, 0, size.x, size.y},
        .changes = plan.changes,
    };
    return prTextureFlatsTake(e.flats, &view, &ask, out) == PrStatus_Ok;
}

// Each program's vertex and fragment entry points (draw_gpu_programs.slang). Read's vertices are Generic's.
struct ProgramEntries {
    const char* vertex;
    const char* fragment;
};
constexpr ProgramEntries kProgramEntries[PrDrawStreamProgram_Count] = {
    {"vertexSolid", "drawSolid"},
    {"vertexGlyph", "drawGlyph"},
    {"vertexImage", "drawImage"},
    {"vertexGeneric", "drawGeneric"},
    {"vertexGeneric", "drawRead"},
};

} // namespace

const char* drawGpuProgramVertex(PrDrawStreamProgram p) {
    return kProgramEntries[p].vertex;
}

const char* drawGpuProgramFragment(PrDrawStreamProgram p) {
    return kProgramEntries[p].fragment;
}

PrGpuSpecialization drawGpuProgramSpecialization(uint32_t variant, bool single) {
    // Whether its attachment holds alpha alone as word 0 (draw_gpu_programs.slang's alphaTarget), and what it draws as
    // word 1 (programVariant).
    return PrGpuSpecialization{.words = {single ? 1u : 0u, variant}, .count = 2};
}

void drawGpuEncoderInit(DrawGpuEncoder& e, PrGpuDevice* device) {
    e = DrawGpuEncoder{.device = device, .flats = prTextureFlatsCreate(device)};
    // The neutral ramp, which no segment releases: every cell holds its one piece alone.
    e.ramps.places.push(DrawGpuRamp{.references = ~0u});
    e.ramps.bytes.resize(kDrawGpuRampBytes);
    prMemZero(e.ramps.bytes.data, kDrawGpuRampBytes);
}

void drawGpuEncoderReset(DrawGpuEncoder& e) {
    prGpuBufferRelease(e.device, e.ramps.buffer);
    e.ramps.places.reset();
    e.ramps.keys.reset();
    e.ramps.bytes.reset();
    prTextureFlatsDestroy(e.flats);
    e.flats = nullptr;
    e.textures.reset();
    e.rampPlaces.reset();
    e.imagePlaces.reset();
    e.firsts.reset();
}

bool drawGpuSegmentFromStream(DrawGpuEncoder& e, const PrDrawPlan& plan, const PrDrawPlanPass& p, DrawGpuSegment& out) {
    const PrDrawStream* stream = plan.stream;
    const uint32_t pass = p.stream;
    PrDrawStreamPassData data;
    prDrawStreamPass(stream, pass, &data);
    out.id = p.id;
    out.recordBase = data.recordBase;
    // Its paths' coverage textures, the first of its images, each of kPrDrawStreamTextureCells of the pass's cells.
    RawArray<uint32_t>& textures = e.textures;
    textures.clear();
    for (uint32_t first = 0; first < data.cellCount; first += kPrDrawStreamTextureCells) {
        const uint32_t left = data.cellCount - first;
        const uint32_t cells = left < kPrDrawStreamTextureCells ? left : kPrDrawStreamTextureCells;
        const uint32_t across = cells < kPrDrawStreamCellsAcross ? cells : kPrDrawStreamCellsAcross;
        const PrUVec2 extent{across * kPrDrawStreamTileSide, (cells + across - 1) / across * kPrDrawStreamTileSide};
        PrGpuTextureDesc desc = prGpuTextureDesc2d(kDrawGpuTileFormat, extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        desc.name = "draw coverage cells";
        DrawGpuCoverageTexture t{.cells = cells};
        if (prGpuTextureCreate(e.device, &desc, &t.texture) != PrStatus_Ok)
            return false;
        out.coverages.push(t);
        out.images.push(t.texture);
        out.heldImages.push(false);
        textures.push(t.texture.id);
    }
    // Its ramps' places in the buffer of ramps, which it holds.
    RawArray<uint32_t>& places = e.rampPlaces;
    places.clear();
    for (uint32_t k = 0; k < data.rampCount; ++k) {
        const uint32_t place = rampPlace(e, *prDrawStreamRampTable(stream, data.ramps[k]));
        if (place == kArrayMissing)
            return false;
        out.ramps.push(place);
        places.push(place);
    }
    // Its images' flat textures, which it holds, after its coverage textures; its records name their handles.
    RawArray<PrDrawStreamImagePlace>& placed = e.imagePlaces;
    placed.resize(data.imageCount);
    const uint32_t coverageCount = out.images.count;
    for (uint32_t k = 0; k < data.imageCount; ++k) {
        PrGpuTexture texture{};
        const bool held =
            streamImage(e, *prDrawStreamImage(stream, data.images[k]), &texture, &placed.data[k], out.imageReads);
        out.images.push(texture);
        out.heldImages.push(held);
        placed.data[k].texture = texture.id;
    }
    // The parts: its instances in the order of their runs, its ramps' pieces and colors, its paths' tiles and cells,
    // and its records.
    static_assert(sizeof(DrawGpuRampPiece) == sizeof(PrDrawRampPiece), "the shaders read the stream's pieces");
    const uint32_t instances = data.instanceBytes;
    const uint32_t pieces = data.rampPieceCount * uint32_t(sizeof(PrDrawRampPiece));
    const uint32_t colors = alignUp(data.rampColorCount * uint32_t(sizeof(PrColor16)), 16u);
    const uint32_t tiles = alignUp(data.tileCount * uint32_t(sizeof(float)), 16u);
    const uint32_t cells = data.cellCount * uint32_t(sizeof(PrDrawStreamTileCell));
    const uint32_t records = data.recordBytes;
    prMemZero(out.parts, sizeof(out.parts));
    out.parts[DrawGpuSegmentPart_RampPieces] = instances;
    out.parts[DrawGpuSegmentPart_RampColors] = instances + pieces;
    out.parts[DrawGpuSegmentPart_Tiles] = instances + pieces + colors;
    out.parts[DrawGpuSegmentPart_Cells] = instances + pieces + colors + tiles;
    out.parts[DrawGpuSegmentPart_Shapes] = instances + pieces + colors + tiles + cells;
    out.bytes = out.parts[DrawGpuSegmentPart_Shapes] + alignUp(uint64_t(records), uint64_t(16));
    out.held.resize(uint32_t(out.bytes));
    prMemZero(out.held.data, uint32_t(out.bytes));
    uint8_t* base = out.held.data;
    RawArray<uint32_t>& firsts = e.firsts;
    firsts.resize(data.runCount);
    prDrawStreamWriteInstances(stream, pass, e.white, textures.data, base, firsts.data);
    prDrawStreamWriteRamps(stream, pass, reinterpret_cast<PrDrawRampPiece*>(base + instances),
        reinterpret_cast<PrColor16*>(base + out.parts[DrawGpuSegmentPart_RampColors]));
    prMemCopy(base + out.parts[DrawGpuSegmentPart_Tiles], data.tiles, data.tileCount * sizeof(float));
    prMemCopy(base + out.parts[DrawGpuSegmentPart_Cells], data.cells, cells);
    prDrawStreamWriteRecords(stream, pass, placed.data, places.data, base + out.parts[DrawGpuSegmentPart_Shapes]);
    // Its runs, whose keys name its images where it holds them.
    out.runs.resize(data.runCount);
    for (uint32_t k = 0; k < data.runCount; ++k) {
        const PrDrawStreamRun& run = data.runs[k];
        PrDrawStreamKeys keys = run.keys;
        if (keys.paint != 0 && (keys.paint & kPrDrawStreamKeySlot) == 0)
            keys.paint += coverageCount;
        out.runs.data[k] = DrawGpuRun{
            .first = firsts.data[k],
            .count = run.count,
            .mode = run.mode,
            .program = run.program,
            .variant = run.variant,
            .keys = keys,
            .pixels = run.pixels,
        };
    }
    return true;
}

bool drawGpuSegmentValid(const DrawGpuSegment& s, const uint8_t* bytes, uint32_t pages) {
    // The bytes of each part, and the records that it holds.
    auto partBytes = [&](uint32_t part) {
        uint64_t end = part + 1 < DrawGpuSegmentPart_Count ? s.parts[part + 1] : s.bytes;
        return end - s.parts[part];
    };
    auto records = [&](uint32_t part, uint64_t size) { return partBytes(part) / size; };
    const uint64_t rampPieces = records(DrawGpuSegmentPart_RampPieces, sizeof(DrawGpuRampPiece));
    const uint64_t shapes = partBytes(DrawGpuSegmentPart_Shapes);
    for (const DrawGpuRun& run : s.runs) {
        const uint32_t bytesEach = run.program < PrDrawStreamProgram_Count ? prDrawStreamInstanceBytes(run.program) : 0;
        if (run.program >= PrDrawStreamProgram_Count || uint64_t(run.first) + uint64_t(run.count) * bytesEach >
                partBytes(DrawGpuSegmentPart_Instances))
            return false;
        for (uint32_t k = 0; k < run.count; ++k) {
            const uint64_t at = s.parts[DrawGpuSegmentPart_Instances] + run.first + k * uint64_t(bytesEach);
            PrDrawStreamInstanceQuad q;
            prDrawStreamInstanceRead(run.program, bytes + at, &q);
            // Its paint's record in the records, and what that record names.
            const uint32_t paintBytes = prDrawStreamPaintBytes(q.paint);
            if (paintBytes != 0 && (q.paintAt < s.recordBase || uint64_t(q.paintAt - s.recordBase) + paintBytes > shapes))
                return false;
            const uint8_t* record = bytes + s.parts[DrawGpuSegmentPart_Shapes] + (q.paintAt - s.recordBase);
            if (q.paint == PrDrawStreamPaintForm_Ramp) {
                PrDrawStreamRampRecord g;
                prMemCopy(&g, record, sizeof(g));
                const uint32_t forms = uint32_t(PrDrawStreamGradient_Count) * PrDrawStreamGradientExtend_Count;
                if (g.form >= forms || g.pieces >= rampPieces)
                    return false;
            }
            // Each cover's record, a shape's frame and what follows it; the frame's pages, the blank one first.
            for (const PrDrawStreamCoverRef& c : q.covers) {
                const uint32_t kind = c.kind & kPrDrawStreamCoverKind;
                const uint32_t coverBytes = prDrawStreamCoverBytes(c);
                const bool outside = c.source < s.recordBase || uint64_t(c.source - s.recordBase) + coverBytes > shapes;
                if ((coverBytes != 0 && outside) ||
                        (kind == PrDrawStreamCover_Page && c.source > pages) || kind > PrDrawStreamCover_View)
                    return false;
            }
        }
    }
    return true;
}

void drawGpuSegmentPlace(const DrawGpuSegment& s, uint64_t base, PrDrawStreamUint4* parts) {
    for (uint32_t k = 0; k < DrawGpuSegmentPart_Count; ++k) {
        // The shaders' offsets wrap as the records' do, so the records' place may precede the buffer's start.
        const uint32_t from = k == DrawGpuSegmentPart_Shapes ? s.recordBase : 0;
        parts[k / 4].lanes[k % 4] = uint32_t(base) + s.parts[k] - from;
    }
}

void drawGpuSegmentRelease(DrawGpuEncoder& e, DrawGpuSegment& s) {
    for (uint32_t place : s.ramps) {
        DrawGpuRamp& ramp = e.ramps.places.data[place];
        if (--ramp.references == 0) {
            e.ramps.keys.index.erase(KeyIndex::hashOf(ramp.key), place);
            ramp = DrawGpuRamp{};
        }
    }
    s.ramps.reset();
    s.runs.reset();
    s.sampledSlots.reset();
    for (uint32_t i = 0; i < s.images.count; ++i) {
        if (s.heldImages.data[i])
            prTextureFlatsReturn(e.flats, s.images.data[i]);
    }
    s.images.reset();
    s.heldImages.reset();
    for (const DrawGpuCoverageTexture& t : s.coverages) {
        prGpuTextureRelease(e.device, t.texture);
    }
    s.coverages.reset();
    s.held.reset();
    s = DrawGpuSegment{};
}

} // namespace pr_impl
