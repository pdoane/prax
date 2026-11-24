// The render features' terrain as a kind of content: its frame's patches and levels, each view's selection of them, and
// its draws into a renderer's passes (pr/render_content_backend.h).

#include "examples/render_features/features_terrain.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/memory.h"
#include "pr/render_content_backend.h"
#include "pr/render_frame.h"
#include "pr/render_records.h"
#include "pr/render_shaders.h"

#include "examples/render_features/features_terrain_shape.h"

namespace render_features {

// The selections that a terrain counts the triangles of (terrainSelections).
constexpr uint32_t kMaxSelections = 64;

struct Terrain : PrRenderContent {
    PrRender* render;
    PrRenderMaterial material;
    uint32_t kind;              // the shader set's kind of geometry of the terrain
    uint32_t geometry;          // and its geometry

    // The triangles of the views' selections since the terrain was last prepared for a frame, the first kMaxSelections.
    TerrainSelection selections[kMaxSelections];
    uint32_t selectionCount;
};

namespace {

constexpr uint32_t kPatchCount = kFeaturesTerrainPatches * kFeaturesTerrainPatches;
constexpr float kPatchSide = float(kFeaturesTerrainSize) / float(kFeaturesTerrainPatches);

// A patch that no area of the frame sees.
constexpr uint8_t kAbsent = 0xff;

// The pixels that one quad of a patch spans at most, where its level allows: the finer a view's pixels at a patch, the
// finer its level.
constexpr float kQuadPixels = 12;

// The highest and lowest that the terrain's height reaches (terrainHeight).
constexpr float kLow = -0.65f;
constexpr float kHigh = 1.05f;

// The terrain in one frame: the finest level that an area of the frame asks of each patch, or kAbsent.
struct TerrainFrame : PrRenderContentFrame {
    Terrain* terrain;
    uint8_t finest[kPatchCount];
};

// A view's patches: whether it draws each, and each one's levels, packed as the geometry reads them.
struct TerrainView : PrRenderContentView {
    const TerrainFrame* frame;
    bool drawn[kPatchCount];
    uint32_t levels[kPatchCount];
};

// Returns the center of a patch, at the middle of the terrain's heights, and the radius of a sphere that holds it.
PrVec3 patchCenter(uint32_t patch) {
    float x = (float(patch % kFeaturesTerrainPatches) + 0.5f) * kPatchSide - 0.5f * float(kFeaturesTerrainSize);
    float z = (float(patch / kFeaturesTerrainPatches) + 0.5f) * kPatchSide - 0.5f * float(kFeaturesTerrainSize);
    return PrVec3{x, 0.5f * (kLow + kHigh), z};
}

float patchRadius() {
    float half = 0.5f * kPatchSide;
    float height = 0.5f * (kHigh - kLow);
    return prF32Sqrt(2 * half * half + height * height);
}

// Returns the level of a patch that an area's pixels ask for: the coarsest whose quads span at most kQuadPixels of the
// area's pixels at the patch's nearest point.
uint8_t areaLevel(const PrRenderArea& area, uint32_t patch) {
    PrVec3 center = patchCenter(patch);
    float distance = prF32Max(prVec3Length(center - area.eye) - patchRadius(), 0);
    float pixel = prF32Max(area.pixelSize, distance * area.pixelSpread);
    if (pixel <= 0)
        return kFeaturesTerrainLevels - 1;
    float level = prF32Ceil(prF32Log2(kPatchSide / (kQuadPixels * pixel)));
    return uint8_t(prF32Clamp(level, 0, float(kFeaturesTerrainLevels - 1)));
}

// Returns a patch's level and its neighbors' in -x, +x, -z and +z, 3 bits each (features_terrain.slang). A neighbor
// past the square's edge has the patch's own level.
uint32_t pack(const uint8_t* levels, uint32_t patch) {
    uint32_t x = patch % kFeaturesTerrainPatches;
    uint32_t z = patch / kFeaturesTerrainPatches;
    uint32_t own = levels[patch];
    uint32_t west = x > 0 ? levels[patch - 1] : own;
    uint32_t east = x + 1 < kFeaturesTerrainPatches ? levels[patch + 1] : own;
    uint32_t north = z > 0 ? levels[patch - kFeaturesTerrainPatches] : own;
    uint32_t south = z + 1 < kFeaturesTerrainPatches ? levels[patch + kFeaturesTerrainPatches] : own;
    return own | west << 3 | east << 6 | north << 9 | south << 12;
}

void terrainDraw(PrRenderContentView* view, const PrRenderDrawPass* pass) {
    const TerrainView& v = *static_cast<const TerrainView*>(view);
    const Terrain& t = *v.frame->terrain;
    if (pass->category != PrRenderDrawCategory_Opaque)
        return;
    const PrRenderMaterialRecord* materials = prRenderMaterialRecords(t.render);
    PrRenderPipelineRequest request{
        .kind = t.kind,
        .geometry = t.geometry,
        .variant = materials[t.material.id].variant,
    };
    PrRenderPassPipeline pipeline{};
    bool requested = false;
    PrGpuCommands* commands = prGpuPassCommands(pass->pass);
    for (uint32_t patch = 0; patch < kPatchCount; ++patch) {
        if (!v.drawn[patch])
            continue;
        if (!requested) {
            pipeline = pass->pipeline(pass->context, &request);
            requested = true;
            if (pipeline.pipeline.id == 0)
                return;
            // A device without bindless reads the material's textures through the slots of the pass's pipeline.
            prRenderMaterialSlotsBind(t.render, commands, pipeline.slots, t.material, pass->behind,
                pass->behindSampler);
        }
        uint32_t level = v.levels[patch] & 7;
        PrRenderDrawPush push{.draw = patch, .data0 = v.levels[patch], .data1 = t.material.id};
        prGpuCommandsSetPush(commands, &push, sizeof(push));
        prGpuPassDraw(pass->pass, 6u << (2 * level), 1, 0, 0);
    }
    prRenderMaterialSlotsUnbind(commands, pipeline.slots);
}

PrRenderContentView* terrainSelect(PrRenderContentFrame* content, PrGpuGraph* graph,
        const PrRenderContentViewDesc* desc, PrRenderContentViewInfo* info) {
    TerrainFrame* frame = static_cast<TerrainFrame*>(content);
    TerrainView* v = static_cast<TerrainView*>(prGpuGraphAlloc(graph, sizeof(TerrainView)));
    *v = TerrainView{};
    v->drawFn = terrainDraw;
    v->frame = frame;
    // Each patch that the frame prepared has the view's level, no finer than the frame's, so that a neighbor that the
    // view does not draw still sets the edges of one that it does.
    uint8_t levels[kPatchCount];
    for (uint32_t patch = 0; patch < kPatchCount; ++patch) {
        uint8_t finest = frame->finest[patch];
        uint8_t level = areaLevel(desc->area, patch);
        levels[patch] = finest == kAbsent ? 0 : (level < finest ? level : finest);
    }
    TerrainSelection selection{};
    for (uint32_t patch = 0; patch < kPatchCount; ++patch) {
        if (frame->finest[patch] == kAbsent || !prRenderAreaSeesSphere(&desc->area, patchCenter(patch), patchRadius()))
            continue;
        v->drawn[patch] = true;
        v->levels[patch] = pack(levels, patch);
        ++selection.patches;
        selection.triangles += 2u << (2 * levels[patch]);
    }
    Terrain* terrain = frame->terrain;
    if (terrain->selectionCount < kMaxSelections)
        terrain->selections[terrain->selectionCount++] = selection;
    info->kind = frame->terrain->kind;
    info->words[0] = frame->terrain->material.id;
    return v;
}

// The terrain casts shadows from every patch that the frame prepared.
void terrainBounds(PrRenderContentFrame* content, const PrMatrix4* toLight, PrRenderShadowBounds* bounds) {
    const TerrainFrame& frame = *static_cast<const TerrainFrame*>(content);
    for (uint32_t patch = 0; patch < kPatchCount; ++patch) {
        if (frame.finest[patch] != kAbsent)
            prRenderShadowBoundsAddSphere(bounds, toLight, patchCenter(patch), patchRadius());
    }
}

// Prepares the terrain for a frame that looks at it from `areas`: each patch's finest level is the finest that an area
// that sees it asks for.
PrRenderContentFrame* terrainPrepare(PrRenderContent* content, PrGpuGraph* graph, const PrRenderArea* PR_NULLABLE areas,
        uint32_t areaCount) {
    Terrain* terrain = static_cast<Terrain*>(content);
    TerrainFrame* frame = static_cast<TerrainFrame*>(prGpuGraphAlloc(graph, sizeof(TerrainFrame)));
    *frame = TerrainFrame{};
    frame->selectFn = terrainSelect;
    frame->boundsFn = terrainBounds;
    frame->terrain = terrain;
    terrain->selectionCount = 0;
    for (uint32_t patch = 0; patch < kPatchCount; ++patch) {
        uint8_t finest = kAbsent;
        for (uint32_t i = 0; i < areaCount; ++i) {
            const PrRenderArea& area = areas[i];
            if (!prRenderAreaSeesSphere(&area, patchCenter(patch), patchRadius()))
                continue;
            uint8_t level = areaLevel(area, patch);
            if (finest == kAbsent || level > finest)
                finest = level;
        }
        frame->finest[patch] = finest;
    }
    return frame;
}

void terrainDestroy(PrRenderContent* content) {
    prMemoryFree(static_cast<Terrain*>(content));
}

} // namespace

Terrain* terrainCreate(PrRender* render, PrRenderMaterial material) {
    Terrain* terrain = allocZeroed<Terrain>();
    terrain->prepareFn = terrainPrepare;
    terrain->destroyFn = terrainDestroy;
    terrain->render = render;
    terrain->material = material;
    const PrRenderShaderSet* set = prRenderShaderSet(render);
    terrain->kind = prRenderGeometryKindFromName(set, "Terrain");
    PR_ASSERT(terrain->kind != kPrRenderNoGeometryKind);
    terrain->geometry = set->geometryKinds[terrain->kind].firstGeometry;
    return terrain;
}

PrRenderContent* terrainContent(Terrain* terrain) {
    return terrain;
}

float terrainHeight(PrVec2 point) {
    PrVec2 p = point;
    return 0.6f * prF32Sin(0.45f * p.x) * prF32Cos(0.35f * p.y) + 0.25f * prF32Sin(0.9f * p.x + 0.7f * p.y) + 0.2f;
}

Span<const TerrainSelection> terrainSelections(const Terrain* terrain) {
    return Span<const TerrainSelection>(terrain->selections, terrain->selectionCount);
}

} // namespace render_features
