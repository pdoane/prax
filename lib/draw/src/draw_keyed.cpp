// Keyed scopes: pictures' keyed indexes, and scopes' facts as plays draw them.

#include "draw/src/draw_keyed.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/search.h"
#include "pr/sort.h"

#include "draw/src/draw_picture.h"
#include "draw/src/draw_planner.h"
#include "draw/src/draw_play.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Keyed indexes

// Returns true if `value` places its keyed layer: gives it a transform or a projection.
bool places(const PrDrawValue* PR_NULLABLE value) {
    return value != nullptr && (value->flags & (PrDrawValueFlag_Transform | PrDrawValueFlag_Projection)) != 0;
}

uint32_t offsetOf(const PrDrawPicture* picture, PrDrawItem item) {
    return uint32_t(reinterpret_cast<const uint8_t*>(item.record) - reinterpret_cast<const uint8_t*>(picture));
}

PrDrawItem itemAt(const PrDrawPicture* picture, uint32_t offset) {
    return PrDrawItem{reinterpret_cast<const PrDrawRecord*>(reinterpret_cast<const uint8_t*>(picture) + offset)};
}

// Adds the entry of the scope `item` of `picture`, or of its root for null, and of the scopes inside it, to `index`.
// Returns the entry.
uint32_t addEntry(DrawKeyedIndex& index, const PrDrawPicture* picture, const PrDrawItem* PR_NULLABLE item) {
    uint32_t at = index.entries.count;
    index.entries.push(DrawKeyedEntry{.offset = item != nullptr ? offsetOf(picture, *item) : 0});
    if (item != nullptr && prDrawItemKind(*item) == PrDrawItemKind_Embed) {
        // What is inside an embed is the embedded picture's, whose own index knows it.
        const DrawKeyedEntry& root = drawKeyedIndex(prDrawItemEmbed(*item)->picture).entries.data[0];
        index.entries.data[at].held = root.held;
        index.entries.data[at].still = root.still;
        return at;
    }
    RawArray<uint32_t> children;
    PrDrawPictureFacts held{};
    PrDrawPictureFacts still{};
    for (PrDrawItem child : item != nullptr ? prDrawItemChildren(*item) : prDrawPictureItems(picture)) {
        PrDrawPictureFacts facts = prDrawItemFacts(child);
        drawFactsMerge(held, facts);
        if ((facts.flags & PrDrawPictureFlag_KeyedLayers) == 0)
            drawFactsMerge(still, facts);
        if ((facts.flags & PrDrawPictureFlag_Keyed) != 0 &&
                (prDrawItemKind(child) == PrDrawItemKind_Embed || prDrawItemIsScope(child)))
            children.push(addEntry(index, picture, &child));
    }
    DrawKeyedEntry& entry = index.entries.data[at];
    entry.children = index.children.count;
    entry.childCount = children.count;
    index.children.append(children.data, children.count);
    entry.held = held;
    entry.still = still;
    children.reset();
    return at;
}

// Returns the key that a play gives the scope `item` itself: a keyed layer's or a scroll scope's, or zero.
uint64_t ownKey(PrDrawItem item) {
    switch (prDrawItemKind(item)) {
        case PrDrawItemKind_Layer: return prDrawItemLayer(item)->key;
        case PrDrawItemKind_Scroll: return prDrawItemScroll(item)->key;
        default: return 0;
    }
}

// Returns the entry of the scope at `offset`, which holds keyed scopes.
uint32_t entryAt(const DrawKeyedIndex& index, uint32_t offset) {
    uint32_t at = partitionPoint(1, index.entries.count, [&](uint32_t i) {
        return index.entries.data[i].offset < offset;
    });
    PR_ASSERT(at < index.entries.count && index.entries.data[at].offset == offset);
    return at;
}

// What is inside a scope: the picture that holds its items, that picture's index, and the entry that describes them,
// which for an embed is the embedded picture's root.
struct Inside {
    const PrDrawPicture* picture;
    const DrawKeyedIndex* index;
    const DrawKeyedEntry* entry;
};

Inside insideOf(const PrDrawPicture* picture, PrDrawItem item, const DrawKeyedIndex& index, const DrawKeyedEntry& entry) {
    if (&entry == &index.entries.data[0] || prDrawItemKind(item) != PrDrawItemKind_Embed)
        return Inside{picture, &index, &entry};
    const PrDrawPicture* embedded = prDrawItemEmbed(item)->picture;
    const DrawKeyedIndex& inner = drawKeyedIndex(embedded);
    return Inside{embedded, &inner, &inner.entries.data[0]};
}

// Returns the facts of what is inside, as `played` gives each scope among them that holds keyed layers, from the
// picture that holds it, the picture's index and the scope's entry.
template <typename Played>
PrDrawPictureFacts insideFacts(const Inside& inside, Played played) {
    PrDrawPictureFacts facts = inside.entry->still;
    for (uint32_t i = 0; i < inside.entry->childCount; ++i) {
        uint32_t at = inside.index->children.data[inside.entry->children + i];
        PrDrawItem child = itemAt(inside.picture, inside.index->entries.data[at].offset);
        if ((prDrawItemFacts(child).flags & PrDrawPictureFlag_KeyedLayers) != 0)
            drawFactsMerge(facts, played(inside.picture, *inside.index, at));
    }
    return facts;
}

// ---------------------------------------------------------------------------------------------------------------------
// Facts as played

// Returns `layer`, whose children's facts are `held` as recorded and `children` as the play draws them, with the bounds
// that its children draw in as the play draws them: theirs, if the layer took its bounds from them, and otherwise the
// bounds that it was recorded with and theirs. A layer whose children the play moves past what is known draws within
// none, unless it is projected, which draws its plane.
PrDrawLayer reached(const PrDrawLayer& layer, const PrDrawPictureFacts& held, const PrDrawPictureFacts& children) {
    PrDrawLayer reach = layer;
    if (prRectIsEmpty(layer.bounds) || (prRectIsEmpty(children.bounds) && !children.unbounded))
        return reach;
    if (children.unbounded || children.reach > 0 || !prRectIsFinite(children.bounds)) {
        if (layer.projection == nullptr)
            reach.bounds = PrRect{};
        return reach;
    }
    bool taken = prMemEquals(&layer.bounds, &held.bounds, sizeof(PrRect));
    reach.bounds = taken ? children.bounds : prRectUnion(layer.bounds, children.bounds);
    return reach;
}

// Returns the facts of the scope `item`, whose children's facts are `held` as recorded and `inside` as a play draws
// them, and whose own value, for a keyed layer, is `own`. Values place what the scope covers, and change nothing of
// what it reads: it keeps the flags that it was recorded with, its keys' among them.
PrDrawPictureFacts scopeFacts(PrDrawItem item, const PrDrawPictureFacts& held, const PrDrawPictureFacts& inside,
        const PrDrawValue* PR_NULLABLE own) {
    PrDrawPictureFacts recorded = prDrawItemFacts(item);
    PrDrawPictureFacts facts = inside;
    switch (prDrawItemKind(item)) {
        case PrDrawItemKind_Transform:
            facts = drawTransformFacts(*prDrawItemTransform(item), inside);
            break;
        case PrDrawItemKind_Clip:
            facts = drawClipFacts(prDrawItemClip(item), inside);
            break;
        case PrDrawItemKind_Scroll:
            facts = drawScrollFacts(prDrawItemScroll(item)->range, inside);
            break;
        case PrDrawItemKind_Layer: {
            const PrDrawLayer& layer = *prDrawItemLayer(item);
            const PrDrawTransform* transform = nullptr;
            PrDrawLayer played = layer.key != 0 ? drawLayerPlayed(layer, own, &transform) : layer;
            facts = drawLayerFacts(reached(played, held, inside), inside);
            if (transform != nullptr)
                facts = drawTransformFacts(*transform, facts);
            break;
        }
        case PrDrawItemKind_Embed: {
            const PrDrawItemEmbedDraw* embed = prDrawItemEmbed(item);
            if (!prRectIsEmpty(facts.bounds))
                facts.bounds = prRectOffset(facts.bounds, PrVec2{float(embed->offset.x), float(embed->offset.y)});
            break;
        }
        case PrDrawItemKind_Mark:
            break;
        default:
            return recorded;
    }
    facts.flags |= recorded.flags;
    return facts;
}

// A scope's facts as a play that is not planned draws them, and whether its values move them.
struct PlayedScope {
    uint64_t key;
    PrDrawPictureFacts facts;
    bool moved;
};

// The values of a play that is not planned, by key, and the facts of the scopes found so far, each of which is found
// once however many places embed its picture.
struct PlayValues {
    const PrDrawPlay* play;
    KeyIndex index;
    KeyIndex foundIndex;
    RawArray<PlayedScope> found;

    const PrDrawValue* PR_NULLABLE value(uint64_t key) const {
        if (key == 0)
            return nullptr;
        uint32_t at = index.find(key, [&](uint32_t i) { return play->values[i].key; });
        return at != kHashMissing ? &play->values[at] : nullptr;
    }
};

// Returns the facts of what is inside a scope, or a picture's root, as the play of `values` draws them, and sets
// `moved` if its values place a keyed layer among them. Reads only the scopes on the way to keyed layers.
PrDrawPictureFacts playedInside(PlayValues& values, const Inside& inside, bool& moved);

// Returns the facts of the scope at the entry `at` of `picture`, which holds keyed layers, as the play of `values`
// draws it, and sets `moved` if its values place it or a keyed layer inside it.
PrDrawPictureFacts playedFacts(PlayValues& values, const PrDrawPicture* picture, const DrawKeyedIndex& index,
        uint32_t at, bool& moved) {
    const DrawKeyedEntry& entry = index.entries.data[at];
    uint64_t key = prHashMixKeys(prDrawPictureId(picture), entry.offset);
    uint32_t known = values.foundIndex.find(key, [&](uint32_t i) { return values.found.data[i].key; });
    if (known != kHashMissing) {
        moved = moved || values.found.data[known].moved;
        return values.found.data[known].facts;
    }
    PrDrawItem item = itemAt(picture, entry.offset);
    uint64_t own = prDrawItemKind(item) == PrDrawItemKind_Layer ? prDrawItemLayer(item)->key : 0;
    bool moves = places(values.value(own));
    PrDrawPictureFacts inside = playedInside(values, insideOf(picture, item, index, entry), moves);
    PrDrawPictureFacts facts = moves ? scopeFacts(item, entry.held, inside, values.value(own)) : prDrawItemFacts(item);
    values.foundIndex.insert(key, values.found.count);
    values.found.push(PlayedScope{.key = key, .facts = facts, .moved = moves});
    moved = moved || moves;
    return facts;
}

PrDrawPictureFacts playedInside(PlayValues& values, const Inside& inside, bool& moved) {
    return insideFacts(inside, [&](const PrDrawPicture* in, const DrawKeyedIndex& index, uint32_t at) {
        return playedFacts(values, in, index, at, moved);
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// Planners' scopes

// The plans after which a scope that no plan read is forgotten.
constexpr uint64_t kKeyedIdlePlans = 16;

uint64_t scopeKey(uint64_t picture, uint32_t offset, const DrawPlayIndex* PR_NULLABLE play) {
    return prHashMixKeys(prHashMixKeys(picture, offset), uint64_t(reinterpret_cast<uintptr_t>(play)));
}

uint64_t scopeKey(const DrawKeyedScope& scope) {
    return scopeKey(prDrawPictureId(scope.picture), scope.offset, scope.play);
}

// Returns the scope at `offset` of the picture of id `id` as `play` draws it, or null if no plan read it lately.
DrawKeyedScope* PR_NULLABLE scopeFound(DrawKeyedScopes& scopes, uint64_t id, uint32_t offset,
        const DrawPlayIndex* PR_NULLABLE play) {
    uint32_t at = scopes.index.find(scopeKey(id, offset, play), [&](uint32_t i) {
        return scopeKey(*scopes.scopes.data[i]);
    });
    if (at == kHashMissing)
        return nullptr;
    // Keys of two scopes that collide find the first; the second is not kept, and found again at each read.
    const DrawKeyedScope* found = scopes.scopes.data[at];
    bool same = prDrawPictureId(found->picture) == id && found->offset == offset && found->play == play;
    return same ? scopes.scopes.data[at] : nullptr;
}

// Returns the reader's play's value of `key`, and notes the use.
const PrDrawValue* PR_NULLABLE valueRead(const DrawKeyedReader& r, uint64_t key) {
    return r.play != nullptr ? drawPlayValue(r.play, key) : nullptr;
}

// Returns the scope of entry `entry` of `picture` as the reader's play draws it, found the first time a plan reads it,
// and marks it as read by the plan in progress.
DrawKeyedScope& scopeAt(const DrawKeyedReader& r, const PrDrawPicture* picture, uint32_t entry) {
    DrawKeyedScopes& scopes = *r.scopes;
    uint32_t offset = drawKeyedIndex(picture).entries.data[entry].offset;
    DrawKeyedScope* scope = scopeFound(scopes, prDrawPictureId(picture), offset, r.play);
    if (scope == nullptr) {
        scope = allocZeroed<DrawKeyedScope>();
        prDrawPictureRetain(picture);
        *scope = DrawKeyedScope{.picture = picture, .play = r.play, .offset = offset, .entry = entry};
        uint64_t key = scopeKey(*scope);
        if (scopes.index.find(key, [&](uint32_t i) { return scopeKey(*scopes.scopes.data[i]); }) == kHashMissing)
            scopes.index.insert(key, scopes.scopes.count);
        scopes.scopes.push(scope);
    }
    scope->used = scopes.plans;
    return *scope;
}

DrawKeyedScope& scopeOf(const DrawKeyedReader& r, const PrDrawPicture* picture, PrDrawItem item) {
    return scopeAt(r, picture, entryAt(drawKeyedIndex(picture), offsetOf(picture, item)));
}

// What is inside the scope.
Inside insideOf(const DrawKeyedScope& scope) {
    const DrawKeyedIndex& index = drawKeyedIndex(scope.picture);
    const DrawKeyedEntry& entry = index.entries.data[scope.entry];
    return insideOf(scope.picture, itemAt(scope.picture, entry.offset), index, entry);
}

// Reads the values that the walk's play gives the keyed scopes inside the scope, once a plan: from each child's own key
// and the values inside it, which each child reads once a plan too.
void readInside(const DrawKeyedReader& r, DrawKeyedScope& scope) {
    DrawKeyedScopes& scopes = *r.scopes;
    if (scope.read == scopes.plans)
        return;
    Inside inside = insideOf(scope);
    uint64_t layers = 0x3e7a;
    uint64_t values = 0x7a1e;
    bool moves = false;
    for (uint32_t i = 0; i < inside.entry->childCount; ++i) {
        uint32_t at = inside.index->children.data[inside.entry->children + i];
        PrDrawItem child = itemAt(inside.picture, inside.index->entries.data[at].offset);
        uint64_t own = ownKey(child);
        if (own != 0) {
            const PrDrawValue* value = r.play != nullptr ? drawPlayValue(r.play, own) : nullptr;
            uint64_t hash = drawValueHash(value);
            values = prHashMixKeys(values, hash);
            if (prDrawItemKind(child) == PrDrawItemKind_Layer) {
                layers = prHashMixKeys(layers, hash);
                moves = moves || places(value);
            }
        }
        DrawKeyedScope& inner = scopeAt(r, inside.picture, at);
        readInside(r, inner);
        layers = prHashMixKeys(layers, inner.layers);
        values = prHashMixKeys(values, inner.values);
        moves = moves || inner.moves;
    }
    scope.read = scopes.plans;
    scope.layers = layers;
    scope.values = values;
    scope.moves = moves;
}

// Brings the facts of the scope `item` of `picture`, whose scope is `scope`, up to date with the walk's play: reads the
// values of its own key, for a keyed layer, and of the keyed layers inside it, and finds its facts again if they differ
// from those that its facts were found with.
void play(const DrawKeyedReader& r, const PrDrawPicture* picture, PrDrawItem item, DrawKeyedScope& scope) {
    uint64_t own = prDrawItemKind(item) == PrDrawItemKind_Layer ? prDrawItemLayer(item)->key : 0;
    const PrDrawValue* value = own != 0 ? valueRead(r, own) : nullptr;
    readInside(r, scope);
    uint64_t moved = prHashMixKeys(drawValueHash(value), scope.layers);
    if (scope.played && scope.moved == moved)
        return;
    const DrawKeyedEntry& entry = drawKeyedIndex(picture).entries.data[scope.entry];
    scope.played = true;
    scope.moved = moved;
    if (!places(value) && !scope.moves) {
        scope.facts = prDrawItemFacts(item);
        scope.inside = entry.held;
        return;
    }
    scope.inside = insideFacts(insideOf(scope), [&](const PrDrawPicture* in, const DrawKeyedIndex& inIndex, uint32_t at) {
        return drawPlayedFacts(r, in, itemAt(in, inIndex.entries.data[at].offset));
    });
    scope.facts = scopeFacts(item, entry.held, scope.inside, value);
}

} // namespace

const DrawKeyedIndex& drawKeyedIndex(const PrDrawPicture* picture) {
    DrawKeyedIndex* index = picture->keyed.load();
    if (index != nullptr)
        return *index;
    DrawKeyedIndex* made = allocZeroed<DrawKeyedIndex>();
    addEntry(*made, picture, nullptr);
    // Readers that ask at once each find it, and the first to finish gives it to the picture.
    if (picture->keyed.cas(index, made))
        return *made;
    drawKeyedIndexDestroy(made);
    return *index;
}

void drawKeyedIndexDestroy(DrawKeyedIndex* PR_NULLABLE index) {
    if (index == nullptr)
        return;
    index->entries.reset();
    index->children.reset();
    prMemoryFree(index);
}

void drawKeyedScopesBegin(DrawKeyedScopes& scopes) {
    ++scopes.plans;
    uint32_t kept = 0;
    for (DrawKeyedScope* scope : scopes.scopes) {
        if (scope->used + kKeyedIdlePlans >= scopes.plans) {
            scopes.scopes.data[kept++] = scope;
            continue;
        }
        prDrawPictureRelease(scope->picture);
        prMemoryFree(scope);
    }
    if (kept != scopes.scopes.count) {
        scopes.scopes.count = kept;
        scopes.index.rebuild(kept, [&](uint32_t at) { return scopeKey(*scopes.scopes.data[at]); });
    }
}

void drawKeyedScopesReset(DrawKeyedScopes& scopes) {
    for (DrawKeyedScope* scope : scopes.scopes) {
        prDrawPictureRelease(scope->picture);
        prMemoryFree(scope);
    }
    scopes.scopes.reset();
    scopes.index.reset();
}

PrDrawPictureFacts drawPlayedFacts(const DrawKeyedReader& r, const PrDrawPicture* picture, PrDrawItem item) {
    PrDrawPictureFacts recorded = prDrawItemFacts(item);
    if ((recorded.flags & PrDrawPictureFlag_KeyedLayers) == 0 || r.play == nullptr)
        return recorded;
    DrawKeyedScope& scope = scopeOf(r, picture, item);
    play(r, picture, item, scope);
    return scope.facts;
}

PrDrawLayer drawLayerReach(const DrawKeyedReader& r, const PrDrawPicture* picture, PrDrawItem item,
        const PrDrawTransform* PR_NULLABLE* PR_NONNULL transform) {
    const PrDrawLayer& layer = *prDrawItemLayer(item);
    *transform = nullptr;
    PrDrawLayer played = layer.key != 0 ? drawLayerPlayed(layer, valueRead(r, layer.key), transform) : layer;
    PrDrawPictureFlags inside = 0;
    for (PrDrawItem child : prDrawItemChildren(item))
        inside |= prDrawItemFacts(child).flags;
    if ((inside & PrDrawPictureFlag_KeyedLayers) == 0 || r.play == nullptr)
        return played;
    DrawKeyedScope& scope = scopeOf(r, picture, item);
    play(r, picture, item, scope);
    return reached(played, drawKeyedIndex(picture).entries.data[scope.entry].held, scope.inside);
}

uint64_t drawPlayedValues(const DrawKeyedReader& r, const PrDrawPicture* picture, PrDrawItem item) {
    DrawKeyedScope& scope = scopeOf(r, picture, item);
    readInside(r, scope);
    return scope.values;
}

PrDrawPictureFacts drawKeyedPlayFacts(const PrDrawPlay& play, const PrDrawPicture* picture,
        const PrDrawItem* PR_NULLABLE item) {
    PrDrawPictureFacts recorded = item != nullptr ? prDrawItemFacts(*item) : prDrawPictureFacts(picture);
    if ((recorded.flags & PrDrawPictureFlag_KeyedLayers) == 0 || play.valueCount == 0)
        return recorded;
    PlayValues values{.play = &play};
    for (uint32_t i = 0; i < play.valueCount; ++i)
        values.index.insert(play.values[i].key, i);
    const DrawKeyedIndex& index = drawKeyedIndex(picture);
    bool moved = false;
    PrDrawPictureFacts facts{};
    if (item != nullptr)
        facts = playedFacts(values, picture, index, entryAt(index, offsetOf(picture, *item)), moved);
    else
        facts = playedInside(values, Inside{picture, &index, &index.entries.data[0]}, moved);
    values.index.reset();
    values.foundIndex.reset();
    values.found.reset();
    return moved ? facts : recorded;
}

} // namespace pr_impl
