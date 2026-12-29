// Plays: their indexes, and their flattening into lists.

#include "draw/src/draw_play.h"

#include "pr/alloc.h"
#include "pr/draw_items.h"
#include "pr/memory.h"

#include "draw/src/draw_keyed.h"
#include "draw/src/draw_list.h"

namespace pr_impl {

namespace {

// Returns the depth that a play's list nests to, or zero for none.
uint32_t depthOf(const PrDrawPlay& play) {
    return play.list != nullptr ? prDrawListDepth(play.list) : 0;
}

// Indexes a play whose list nests within `depth`, and the plays that fill its slots that nest within what is left of
// it: a slot nests its fill one deeper than the scopes around it, which are at most as deep as its list nests. A fill
// that nests deeper is not indexed, and its slot draws nothing.
DrawPlayIndex* indexOf(DrawPlays& plays, const PrDrawPlay& play, uint32_t depth) {
    if (plays.used == plays.indexes.count)
        plays.indexes.push(allocZeroed<DrawPlayIndex>());
    DrawPlayIndex* index = plays.indexes.data[plays.used++];
    index->play = &play;
    index->values.clear();
    index->slots.clear();
    index->fills.clear();
    for (uint32_t i = 0; i < play.valueCount; ++i)
        index->values.insert(play.values[i].key, i);
    index->flags = play.list != nullptr ? prDrawListFacts(play.list).flags : 0;
    uint32_t used = depthOf(play) + 1;
    uint32_t left = depth > used ? depth - used : 0;
    for (uint32_t i = 0; i < play.slotCount; ++i) {
        index->slots.insert(play.slots[i].key, i);
        const PrDrawPlay& fill = play.slots[i].play;
        DrawPlayIndex* filled = depth >= used && depthOf(fill) <= left ? indexOf(plays, fill, left) : nullptr;
        index->fills.push(filled);
        if (filled != nullptr)
            index->flags |= filled->flags;
    }
    return index;
}

// Records the items of a play into `list`, flattened (prDrawPlayRecord).
void recordItems(PrDrawList* list, const DrawPlayIndex* play, PrDrawItems items);

void recordPlay(PrDrawList* list, const DrawPlayIndex* play) {
    const PrDrawList* played = play->play->list;
    if (played == nullptr)
        return;
    if ((prDrawListFacts(played).flags & (PrDrawListFlag_Keyed | PrDrawListFlag_Slots)) == 0) {
        prDrawEmbed(list, played, PrDVec2{0, 0});
        return;
    }
    recordItems(list, play, prDrawListItems(played));
    // What the list awaits, the recording awaits; its embedded lists add theirs as they are embedded.
    for (uint32_t i = 0; i < prDrawListAwaitedCount(played); ++i) {
        PrDrawAwaited awaited = prDrawListAwaited(played, i);
        prDrawAwait(list, awaited.source, awaited.ask);
    }
}

void recordItems(PrDrawList* list, const DrawPlayIndex* play, PrDrawItems items) {
    const PrDrawListFlags keyed = PrDrawListFlag_Keyed | PrDrawListFlag_Slots;
    for (PrDrawItem item : items) {
        switch (prDrawItemKind(item)) {
            case PrDrawItemKind_Slot: {
                const PrDrawItemSlotDraw& slot = *prDrawItemSlot(item);
                const DrawPlayIndex* fill = drawPlaySlot(play, slot.key);
                if (fill == nullptr)
                    break;
                prDrawPushClip(list, PrDrawClip{.geometry = prDrawGeometryRect(slot.bounds)});
                recordPlay(list, fill);
                prDrawPop(list);
                break;
            }
            case PrDrawItemKind_Embed: {
                const PrDrawItemEmbedDraw& embed = *prDrawItemEmbed(item);
                if ((prDrawListFacts(embed.list).flags & keyed) == 0) {
                    drawRecordItem(list, item);
                    break;
                }
                prDrawPushTransform(list, PrDrawTransform{
                    .affine = prDAffine2Translate(embed.offset.x, embed.offset.y),
                });
                recordItems(list, play, prDrawListItems(embed.list));
                prDrawPop(list);
                break;
            }
            case PrDrawItemKind_Scroll: {
                const PrDrawValue* value = drawPlayValue(play, prDrawItemScroll(item)->key);
                PrDVec2 scroll{0, 0};
                if (value != nullptr && (value->flags & PrDrawValueFlag_Scroll) != 0)
                    scroll = value->scroll;
                prDrawPushTransform(list, PrDrawTransform{.affine = prDAffine2Translate(-scroll.x, -scroll.y)});
                recordItems(list, play, prDrawItemChildren(item));
                prDrawPop(list);
                break;
            }
            case PrDrawItemKind_Layer: {
                const PrDrawLayer& layer = *prDrawItemLayer(item);
                if (layer.key == 0 && (prDrawItemFacts(item).flags & keyed) == 0) {
                    drawRecordItem(list, item);
                    break;
                }
                const PrDrawTransform* transform = nullptr;
                PrDrawLayer played = drawLayerPlayed(layer, drawPlayValue(play, layer.key), &transform);
                if (transform != nullptr)
                    prDrawPushTransform(list, *transform);
                prDrawPushLayer(list, &played);
                recordItems(list, play, prDrawItemChildren(item));
                prDrawPop(list);
                if (transform != nullptr)
                    prDrawPop(list);
                break;
            }
            default:
                if (!prDrawItemIsScope(item) || (prDrawItemFacts(item).flags & keyed) == 0) {
                    drawRecordItem(list, item);
                    break;
                }
                drawPushScope(list, item);
                recordItems(list, play, prDrawItemChildren(item));
                prDrawPop(list);
                break;
        }
    }
}

} // namespace

const DrawPlayIndex* drawPlaysBegin(DrawPlays* plays, const PrDrawPlay* play) {
    plays->used = 0;
    return indexOf(*plays, *play, kPrDrawMaxDepth);
}

void drawPlaysReset(DrawPlays* plays) {
    for (DrawPlayIndex* index : plays->indexes) {
        index->values.reset();
        index->slots.reset();
        index->fills.reset();
        prMemoryFree(index);
    }
    plays->indexes.reset();
    plays->used = 0;
}

const PrDrawValue* PR_NULLABLE drawPlayValue(const DrawPlayIndex* index, uint64_t key) {
    const PrDrawPlay& play = *index->play;
    if (play.valueCount == 0 || key == 0)
        return nullptr;
    uint32_t at = index->values.find(key, [&](uint32_t i) { return play.values[i].key; });
    return at != kHashMissing ? &play.values[at] : nullptr;
}

const DrawPlayIndex* PR_NULLABLE drawPlaySlot(const DrawPlayIndex* index, uint64_t key) {
    const PrDrawPlay& play = *index->play;
    if (play.slotCount == 0)
        return nullptr;
    uint32_t at = index->slots.find(key, [&](uint32_t i) { return play.slots[i].key; });
    return at != kHashMissing ? index->fills.data[at] : nullptr;
}

PrDrawListFlags drawPlayFlags(const PrDrawPlay& play) {
    DrawPlays plays{};
    PrDrawListFlags flags = drawPlaysBegin(&plays, &play)->flags;
    drawPlaysReset(&plays);
    return flags;
}

PrDrawLayer drawLayerPlayed(const PrDrawLayer& layer, const PrDrawValue* PR_NULLABLE value,
        const PrDrawTransform* PR_NULLABLE* PR_NONNULL transform) {
    PrDrawLayer played = layer;
    played.key = 0;
    *transform = nullptr;
    if (value == nullptr)
        return played;
    if ((value->flags & PrDrawValueFlag_Opacity) != 0)
        played.opacity = value->opacity;
    if ((value->flags & PrDrawValueFlag_Projection) != 0)
        played.projection = &value->projection;
    if ((value->flags & PrDrawValueFlag_Transform) != 0)
        *transform = &value->transform;
    return played;
}

} // namespace pr_impl

using namespace pr_impl;

void prDrawPlayRecord(PrDrawList* list, const PrDrawPlay* play) {
    DrawPlays plays{};
    recordPlay(list, drawPlaysBegin(&plays, play));
    drawPlaysReset(&plays);
}

const PrDrawList* PR_NULLABLE prDrawPlayList(const PrDrawPlay* play) {
    if (play->list == nullptr)
        return nullptr;
    if ((prDrawListFacts(play->list).flags & (PrDrawListFlag_Keyed | PrDrawListFlag_Slots)) == 0) {
        prDrawListRetain(play->list);
        return play->list;
    }
    PrDrawList* list = prDrawListCreate();
    prDrawPlayRecord(list, play);
    const PrDrawList* frozen = prDrawListFreeze(list);
    return frozen;
}

PrDrawListFacts prDrawPlayFacts(const PrDrawPlay* play) {
    if (play->list == nullptr)
        return PrDrawListFacts{};
    return drawKeyedPlayFacts(*play, play->list, nullptr);
}

PrDrawListFacts prDrawPlayItemFacts(const PrDrawPlay* play, const PrDrawList* list, PrDrawItem item) {
    return drawKeyedPlayFacts(*play, list, &item);
}
