// The planner's state between plans: the frame's plan storage, the textures and values that a plan read, the frame's
// Kept surfaces, and the retained contents of layers.

#include "draw/src/draw_planner.h"

#include "pr/draw_list.h"
#include "pr/hash.h"
#include "pr/memory.h"
#include "pr/texture.h"

#include "draw/src/draw_keyed.h"

namespace pr_impl {

namespace {

// The prepares of a frame for which a Kept surface stays kept without being read.
constexpr uint64_t kKeptIdlePrepares = 8;

// The plans of a renderer after which retained contents that no plan drew or read are forgotten.
constexpr uint64_t kRetainedIdlePlans = 16;

} // namespace

void drawTexturesRelease(RawArray<DrawTextureUse>& uses) {
    for (const DrawTextureUse& use : uses)
        prTextureRelease(use.texture);
    uses.reset();
}

void drawKeptRelease(DrawKeptSurface& surface) {
    drawTexturesRelease(surface.textures);
}

void drawPlanReleaseTextures(DrawPlanStorage& storage) {
    for (const DrawPlanTexture& t : storage.textures) {
        if (t.device != nullptr)
            prGpuTextureRelease(t.device, t.view.texture);
        prTextureRelease(t.texture);
    }
    storage.textures.clear();
    storage.textureIndex.clear();
    storage.uses.clear();
    storage.animatingUses = 0;
}

void drawPlanStorageReset(DrawPlanStorage* storage) {
    DrawPlanStorage& p = *storage;
    p.surfaces.reset();
    p.views.reset();
    p.passes.reset();
    p.reads.reset();
    p.slots.reset();
    p.steps.reset();
    p.stepData.reset();
    p.pages.reset();
    p.releases.reset();
    p.stream.reset();
    p.streamSurfaces.reset();
    p.streamOrder.reset();
    p.streamSteps.reset();
    p.streamSnapshots.reset();
    drawPlanReleaseTextures(p);
    p.textures.reset();
    p.textureIndex.reset();
    p.uses.reset();
}

bool drawTextureHolds(const PrTexture* texture, uint64_t changes) {
    PrTextureView view;
    prTextureView(texture, &view);
    return view.changes == changes;
}

DrawPlanTexture& drawTextureOf(DrawPlanStorage& storage, const PrTexture* texture) {
    DrawPlanStorage& p = storage;
    uint64_t key = uint64_t(reinterpret_cast<uintptr_t>(texture));
    uint32_t at = p.textureIndex.find(key, [&](uint32_t i) {
        return uint64_t(reinterpret_cast<uintptr_t>(p.textures.data[i].texture));
    });
    if (at == kHashMissing) {
        DrawPlanTexture read{.texture = texture};
        read.device = prTextureHold(texture, &read.view);
        read.changes = read.view.changes;
        read.animates = (prTextureFlags(texture) & PrTextureFlag_Animates) != 0;
        prTextureRetain(texture);
        at = p.textures.count;
        p.textureIndex.insert(key, at);
        p.textures.push(read);
    }
    return p.textures.data[at];
}

const DrawPlanTexture& drawTextureRead(DrawPlanStorage& storage, const PrTexture* texture) {
    const DrawPlanTexture& read = drawTextureOf(storage, texture);
    storage.uses.push(DrawTextureUse{.texture = texture, .changes = read.changes});
    storage.animatingUses += read.animates ? 1 : 0;
    return read;
}

uint64_t drawValueHash(const PrDrawValue* PR_NULLABLE value) {
    if (value == nullptr || value->flags == 0)
        return 0;
    uint64_t hash = prHashBytes(&value->flags, sizeof(value->flags), 0x7a1e);
    if ((value->flags & PrDrawValueFlag_Scroll) != 0)
        hash = prHashBytes(&value->scroll, sizeof(value->scroll), hash);
    if ((value->flags & PrDrawValueFlag_Opacity) != 0)
        hash = prHashBytes(&value->opacity, sizeof(value->opacity), hash);
    if ((value->flags & PrDrawValueFlag_Transform) != 0)
        hash = prHashBytes(&value->transform, sizeof(value->transform), hash);
    if ((value->flags & PrDrawValueFlag_Projection) != 0)
        hash = prHashBytes(&value->projection, sizeof(value->projection), hash);
    return hash | 1;
}

bool drawTexturesCurrent(DrawPlanStorage& storage, const DrawTextureUse* uses, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const DrawPlanTexture& read = drawTextureRead(storage, uses[i].texture);
        if (read.changes != uses[i].changes)
            return false;
    }
    // The pixels made from them serve, which show what they hold now.
    for (uint32_t i = 0; i < count; ++i)
        drawTextureOf(storage, uses[i].texture).kept = true;
    return true;
}

void drawTexturesKeep(const DrawPlanStorage& storage, uint32_t first, uint32_t end, RawArray<DrawTextureUse>* out) {
    const RawArray<DrawTextureUse>& uses = storage.uses;
    uint32_t start = out->count;
    for (uint32_t i = first; i < end; ++i) {
        const DrawTextureUse& use = uses.data[i];
        bool known = false;
        for (uint32_t k = start; k < out->count && !known; ++k)
            known = out->data[k].texture == use.texture;
        if (known)
            continue;
        prTextureRetain(use.texture);
        out->push(use);
    }
}

uint32_t drawKeptFind(DrawKeptTable& kept, DrawPlanStorage& storage, uint64_t key) {
    DrawKeptTable& k = kept;
    uint32_t found = k.index.find(key, [&](uint32_t at) { return k.surfaces.data[at].key; });
    if (found == kHashMissing)
        return kArrayMissing;
    DrawKeptSurface& surface = k.surfaces.data[found];
    surface.read = surface.read || surface.used != k.prepare;
    surface.used = k.prepare;
    // A surface whose textures changed is drawn again under its key (drawKeptAdd).
    if (!drawTexturesCurrent(storage, surface.textures.data, surface.textures.count))
        return kArrayMissing;
    return found;
}

uint64_t drawSourceKey(const PrDrawList* list, PrRect area, PrUVec2 extent, PrDrawSurfaceFormat format, bool mipmapped) {
    struct {
        uint64_t list;
        PrRect area;
        PrUVec2 extent;
        uint32_t format;
        uint32_t mipmapped;
    } key{prDrawListId(list), area, extent, format, mipmapped ? 1u : 0u};
    return prHashBytes(&key, sizeof(key), 0x5eed);
}

uint64_t drawSpacedKey(const PrDrawImageFill& image, PrVec2 period, PrUVec2 extent, PrDrawSurfaceFormat format) {
    struct {
        uint64_t source;
        PrRect rect;
        PrRect tile;
        PrVec2 period;
        PrUVec2 extent;
        float limit;
        uint32_t kinds;
    } key{
        .source = uint64_t(reinterpret_cast<uintptr_t>(image.source.texture)), .rect = image.source.rect,
            .tile = image.tiles.tile, .period = period, .extent = extent, .limit = image.limit,
            .kinds = uint32_t(image.source.kind) | uint32_t(image.source.orientation) << 8 |
            uint32_t(image.sampling) << 16 | uint32_t(format) << 24,
    };
    if (image.source.kind == PrDrawSourceKind_List)
        key.source = prDrawListId(image.source.list);
    return prHashBytes(&key, sizeof(key), 0x59ace);
}

void drawKeptAdd(DrawKeptTable& kept, const DrawPlanStorage& storage, uint64_t key, uint64_t texels, uint32_t first,
        uint32_t end, const DrawKeptPlace& place) {
    DrawKeptTable& k = kept;
    uint32_t found = k.index.find(key, [&](uint32_t at) { return k.surfaces.data[at].key; });
    if (found == kHashMissing) {
        found = k.surfaces.count;
        k.index.insert(key, found);
        k.surfaces.push(DrawKeptSurface{.key = key});
    }
    DrawKeptSurface& surface = k.surfaces.data[found];
    k.texels += texels - surface.texels;
    surface.texels = texels;
    surface.used = k.prepare;
    surface.place = place;
    surface.read = false;
    surface.drawn = true;
    drawTexturesRelease(surface.textures);
    drawTexturesKeep(storage, first, end, &surface.textures);
}

// A surface is idle once kKeptIdlePrepares prepares pass without reading it.
void drawKeptEvict(DrawKeptTable& kept, DrawPlanStorage& storage, uint64_t budget) {
    DrawKeptTable& k = kept;
    DrawPlanStorage& p = storage;
    p.releases.append(k.released.data, k.released.count);
    k.released.clear();
    for (;;) {
        uint32_t victim = kArrayMissing;
        for (uint32_t i = 0; i < k.surfaces.count; ++i) {
            const DrawKeptSurface& s = k.surfaces.data[i];
            if (s.used == k.prepare)
                continue;
            bool idle = s.used + (s.read ? kKeptIdlePrepares : 1) <= k.prepare;
            if (idle || (k.texels > budget && (victim == kArrayMissing || s.used < k.surfaces.data[victim].used)))
                victim = i;
            if (idle)
                break;
        }
        if (victim == kArrayMissing)
            break;
        p.releases.push(k.surfaces.data[victim].key);
        k.texels -= k.surfaces.data[victim].texels;
        drawKeptRelease(k.surfaces.data[victim]);
        k.surfaces.erase(victim);
        k.index.rebuild(k.surfaces.count, [&](uint32_t at) { return k.surfaces.data[at].key; });
    }
}

void drawPlannerReset(DrawPlanner* planner) {
    DrawPlanner& p = *planner;
    p.kernels.reset();
    p.renewed.reset();
    p.resolved.reset();
    p.kernel.reset();
    p.keptDrawn.reset();
    p.streamTargets.reset();
    drawPlaysReset(&p.plays);
    for (DrawRetained& r : p.retained)
        drawTexturesRelease(r.textures);
    p.retained.reset();
    p.retainedIndex.reset();
    drawKeyedScopesReset(p.keyed);
    prPathDestroy(p.path);
    p.path = nullptr;
    prPathPolylineReset(&p.polyline);
}

uint32_t drawBoxSubtract(PrIRect a, PrIRect b, PrIRect* out) {
    PrIRect cut = prIRectIntersect(a, b);
    if (prIRectIsEmpty(cut)) {
        out[0] = a;
        return 1;
    }
    uint32_t count = 0;
    if (cut.top > a.top)
        out[count++] = PrIRect{a.left, a.top, a.right, cut.top};
    if (cut.bottom < a.bottom)
        out[count++] = PrIRect{a.left, cut.bottom, a.right, a.bottom};
    if (cut.left > a.left)
        out[count++] = PrIRect{a.left, cut.top, cut.left, cut.bottom};
    if (cut.right < a.right)
        out[count++] = PrIRect{cut.right, cut.top, a.right, cut.bottom};
    return count;
}

DrawRetain drawRetain(DrawPlanner& planner, DrawPlanStorage& storage, DrawKeptTable& kept, uint64_t key, bool valued,
        PrIRect need, DrawKeptPlace* place, bool* unsettled) {
    DrawPlanner& p = planner;
    if ((p.reference & (PrDrawPlanReferenceFlag_Replan | PrDrawPlanReferenceFlag_Redraw)) != 0)
        return DrawRetain_Transient;
    uint32_t at = p.retainedIndex.find(key, [&](uint32_t i) { return p.retained.data[i].key; });
    if (at == kHashMissing) {
        p.retainedIndex.insert(key, p.retained.count);
        p.retained.push(DrawRetained{.key = key, .used = p.plans});
        *unsettled = true;
        return valued ? DrawRetain_Transient : DrawRetain_Draw;
    }
    DrawRetained& r = p.retained.data[at];
    r.used = p.plans;
    // Contents that show a texture that animates are drawn for each plan alone, and contents whose textures changed
    // since they were drawn for this plan alone, until they hold still.
    if (r.animates)
        return DrawRetain_Transient;
    if (!drawTexturesCurrent(storage, r.textures.data, r.textures.count)) {
        *unsettled = true;
        return DrawRetain_Transient;
    }
    uint32_t found = drawKeptFind(kept, storage, key);
    if (found != kArrayMissing) {
        *place = kept.surfaces.data[found].place;
        if (prIRectContains(place->covered, need))
            return DrawRetain_Read;
    }
    *unsettled = true;
    return DrawRetain_Draw;
}

void drawRetainDrawn(DrawPlanner& planner, const DrawPlanStorage& storage, uint64_t key, DrawUsesMark from) {
    DrawPlanner& p = planner;
    uint32_t at = p.retainedIndex.find(key, [&](uint32_t i) { return p.retained.data[i].key; });
    if (at == kHashMissing)
        return;
    DrawRetained& r = p.retained.data[at];
    drawTexturesRelease(r.textures);
    drawTexturesKeep(storage, from.use, storage.uses.count, &r.textures);
    r.animates = drawUsesAnimate(storage, from);
}

void drawRetainedBegin(DrawPlanner& planner) {
    DrawPlanner& p = planner;
    ++p.plans;
    uint32_t kept = 0;
    for (DrawRetained& r : p.retained) {
        if (r.used + kRetainedIdlePlans >= p.plans)
            p.retained.data[kept++] = r;
        else
            drawTexturesRelease(r.textures);
    }
    if (kept != p.retained.count) {
        p.retained.count = kept;
        p.retainedIndex.rebuild(kept, [&](uint32_t at) { return p.retained.data[at].key; });
    }
}

} // namespace pr_impl
