// Layout compositors: presenting scenes, and running the animations of the effects of their layers independently of the
// client.

#include "pr/layout_compositor.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/draw_list.h"
#include "pr/layout_scroller.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/thread.h"
#include "pr/time.h"

#include "layout/src/layout_box.h"
#include "layout/src/layout_scene.h"

namespace pr_impl {

namespace {

// What was committed for the presented scene, or for an embedded content.
struct CompositorContent {
    uint64_t embed;                 // zero for the presented scene
    const PrLayoutScene* scene;
    PrAffine2 transform;
    RawArray<PrLayoutTrack> tracks;    // each naming a run of `keyframes`
    RawArray<PrLayoutKeyframe> keyframes;
    PrLayoutScrollbarActivity* activity;   // of the scene's scroll containers, across the scenes committed for it

    // Whether something of it changed since a frame last showed it, and whether a frame shows it: the presented scene
    // reaches it through the slots of the scenes it embeds (`reached`), or a host plays it on its own (`played`,
    // prLayoutCompositorPlay). A change of a content that no frame shows, as a hidden tab's, wants no frame.
    bool unshown;
    bool reached;
    bool played;
};

// Returns true if a frame shows `content` (CompositorContent::reached and played).
bool shows(const CompositorContent& content) {
    return content.embed == 0 || content.reached || content.played;
}

// The offset of a scroll container, which frames show. It is either the client's offset or the compositor's own, set by
// a user's scroll.
struct CompositorScroll {
    uint64_t embed;
    PrLayoutNode node;
    PrLayoutVec offset;
    uint32_t sequence;              // of the compositor's last scroll of it, or zero if the client set it last
    bool taken;                     // the client took the compositor's last scroll of it
};

// What a frame plays of one content: its scene, to which the frame holds a reference, its transform, and its runs of
// the frame's effects and offsets.
struct FramePart {
    uint64_t embed;
    const PrLayoutScene* scene;
    PrAffine2 transform;
    uint32_t effectStart;
    uint32_t effectCount;
    uint32_t scrollStart;
    uint32_t scrollCount;
    uint32_t barStart;              // its run of the frame's scrollbar states
    uint32_t barCount;
    float barOpacity;               // of the scrollbars that have no state in the run
};

// The greatest number of embedded contents, nested one inside another, that a frame plays. A slot nested deeper shows
// nothing.
constexpr uint32_t kMaxEmbedDepth = 16;

// A compositor. The fields after `mutex` are guarded by it. A frame takes what it needs of them under the mutex, then
// plays and presents outside it.
struct LayoutCompositor {
    PrLayoutCompositorDesc desc;
    PrThread thread;
    bool threaded;
    PrDrawList* list;                      // the list each frame records into, used by one frame at a time
    RawArray<FramePart> parts;             // scratch: the parts a frame plays
    RawArray<PrLayoutSceneEffect> effects; // scratch: the values the tracks give a frame, by part
    RawArray<PrLayoutSceneScroll> offsets; // scratch: the offsets a frame plays, by part
    RawArray<PrLayoutScrollbarState> bars; // scratch: the scrollbar states a frame plays, by part
    uint32_t depth;                        // scratch: how many embedded contents the frame is playing inside
    mutable PrMutex mutex;
    RawArray<CompositorContent> contents;
    RawArray<CompositorScroll> scrolls;
    uint32_t sequence;              // incremented by each scroll
    PrLayoutCompositorStats stats;
    PrTimePerf lastStart;           // when the last frame started, or zero ticks before the first
    PrLayoutVec shown;              // the viewport offset that the last frame showed
    PrTimePerf lastMoved;           // when a frame last showed the viewport moved, or zero ticks before any did
    bool unshown;                   // something was committed, removed or scrolled since the last frame
    double fadeAt;                  // when a scrollbar's state next changes without a note, on the clock, or zero

    // The current wheel sequence, on the clock of the description, whether its wheels wait for the client, and whether
    // they wait whatever the client releases, as over a covered point (LayoutScrollHit::covered).
    PrLayoutWheelSequence wheels;
    bool wheelWaits;
    bool wheelCovered;

    // What scrolls the contents' containers for a user's wheels (pr/layout_scroller.h), whose links are containers of
    // the contents by their embeds, and the chain of a wheel. The scroller's callbacks run with the mutex held.
    PrLayoutScroller* scroller;
    RawArray<PrLayoutScrollLink> chain;

    bool moving;                    // a track of the last frame's scenes changes as the clock advances
    bool ending;
};

// Returns what was committed for `embed`, or null.
const CompositorContent* PR_NULLABLE contentOf(const LayoutCompositor* c, uint64_t embed) {
    for (uint32_t i = 0; i < c->contents.count; ++i) {
        if (c->contents.data[i].embed == embed)
            return &c->contents.data[i];
    }
    return nullptr;
}

CompositorContent* PR_NULLABLE contentOf(LayoutCompositor* c, uint64_t embed) {
    return const_cast<CompositorContent*>(contentOf(static_cast<const LayoutCompositor*>(c), embed));
}

// Returns the offset of `node` of `embed`, or null if it has none. A node with no offset shows unscrolled.
CompositorScroll* PR_NULLABLE scrollOf(LayoutCompositor* c, uint64_t embed, PrLayoutNode node) {
    for (uint32_t i = 0; i < c->scrolls.count; ++i) {
        if (c->scrolls.data[i].embed == embed && c->scrolls.data[i].node == node)
            return &c->scrolls.data[i];
    }
    return nullptr;
}

// Appends the offsets of `embed` to `out`.
void addScrolls(const LayoutCompositor* c, uint64_t embed, RawArray<PrLayoutSceneScroll>& out) {
    for (uint32_t i = 0; i < c->scrolls.count; ++i) {
        if (c->scrolls.data[i].embed == embed)
            out.push(PrLayoutSceneScroll{c->scrolls.data[i].node, c->scrolls.data[i].offset});
    }
}

// Sets the client's offsets of `embed`, except for containers that the compositor scrolled since `applied`. Drops the
// offsets of containers that `scene` does not have. Returns true if an offset that a frame shows changed. The mutex is
// held.
bool setScrolls(LayoutCompositor* c, uint64_t embed, const LayoutScene* PR_NULLABLE scene,
        const PrLayoutSceneScroll* PR_NULLABLE scrolls, uint32_t count, uint32_t applied) {
    bool changed = false;
    for (uint32_t i = 0; i < count; ++i) {
        CompositorScroll* own = scrollOf(c, embed, scrolls[i].node);
        if (own != nullptr && own->sequence > applied)
            continue;
        if (own == nullptr) {
            own = &c->scrolls.emplace();
            *own = CompositorScroll{.embed = embed, .node = scrolls[i].node, .offset = kLayoutVecZero};
            changed = true;
        }
        changed = changed || own->offset != scrolls[i].offset;
        own->offset = scrolls[i].offset;
        own->sequence = 0;
    }
    for (uint32_t i = c->scrolls.count; i-- != 0;) {
        const CompositorScroll& own = c->scrolls.data[i];
        if (own.embed == embed && (scene == nullptr || layoutSceneNodeScroll(scene, own.node) == kPaintScrollNone)) {
            c->scrolls.erase(i);
            changed = true;
        }
    }
    return changed;
}

uint32_t containerOfNode(const LayoutScene* scene, PrLayoutNode node);

// Describes a scroll container of a content for the scroller (PrLayoutScrollerHost::describe), at the compositor's
// offset for it. The mutex is held.
bool describeLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollLinkInfo* out) {
    LayoutCompositor* c = static_cast<LayoutCompositor*>(context);
    const CompositorContent* content = contentOf(c, link.owner);
    uint32_t scroll = content != nullptr ? containerOfNode(content->scene, link.node) : kPaintScrollNone;
    if (scroll == kPaintScrollNone)
        return false;
    const LayoutSceneContainer& s = content->scene->scrolls.data[scroll];
    const CompositorScroll* own = scrollOf(c, link.owner, link.node);
    *out = PrLayoutScrollLinkInfo{
        .kind = PrLayoutScrollLinkKind_Container,
        .userAxes = s.userAxes,
        .chainAxes = s.chainAxes,
        .offset = own != nullptr ? layoutScrollClamp(own->offset, s.range) : kLayoutVecZero,
        .range = s.range,
        .port = s.portExtent,
    };
    return true;
}

// Moves a scroll container of a content as the compositor's own scroll, which its client takes. The mutex is held.
void moveLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutVec offset) {
    LayoutCompositor* c = static_cast<LayoutCompositor*>(context);
    CompositorScroll* own = scrollOf(c, link.owner, link.node);
    if (own == nullptr) {
        own = &c->scrolls.emplace();
        *own = CompositorScroll{.embed = link.owner, .node = link.node, .offset = kLayoutVecZero};
    }
    ++c->sequence;
    own->offset = offset;
    own->sequence = c->sequence;
    own->taken = false;
}

// Appends to the compositor's chain the scroll containers that a user's scroll at `point` in the scene of `content`
// passes through: those of the content embedded at the point first, then those of the scene from the point outward. The
// mutex is held.
void chainAt(LayoutCompositor* c, const CompositorContent& content, PrLayoutVec point, uint32_t depth) {
    const LayoutScene* scene = content.scene;
    RawArray<PrLayoutSceneScroll> scrolls;
    addScrolls(c, content.embed, scrolls);
    RawArray<PrLayoutVec> offsets;
    layoutSceneScrollOffsets(scene, scrolls.data, scrolls.count, 0, offsets);
    LayoutScrollHit hit = layoutSceneScrollAt(scene, point, nullptr, 0, offsets.data);
    offsets.reset();
    scrolls.reset();
    if (hit.slot != kPaintScrollNone && depth < kMaxEmbedDepth) {
        uint64_t embed = scene->slots.data[hit.slot].embed;
        const CompositorContent* inner = contentOf(c, embed);
        PrDAffine2 inverse{};
        if (inner != nullptr && embed != content.embed && prDAffine2Invert(prDAffine2FromAffine2(inner->transform), &inverse))
            chainAt(c, *inner, layoutVecMapped(inverse, hit.point), depth + 1);
    }
    for (uint32_t scroll = hit.scroll; scroll != kPaintScrollNone; scroll = layoutSceneScrollNext(scene, scroll))
        c->chain.push(PrLayoutScrollLink{.owner = content.embed, .node = scene->scrolls.data[scroll].node});
}

// Returns the scroll container of `scene` whose box is `node`, the viewport's for kPrLayoutNodeNone, or
// kPaintScrollNone if it has none.
uint32_t containerOfNode(const LayoutScene* scene, PrLayoutNode node) {
    for (uint32_t i = 0; i < scene->scrolls.count; ++i) {
        const LayoutSceneContainer& s = scene->scrolls.data[i];
        if (s.node == node && s.kind == LayoutContainerKind_Scroll)
            return i;
    }
    return kPaintScrollNone;
}

// Returns true if `point` in the scene of `content` is in its wheel region, or in the region of the content embedded at
// the point, and sets `covered` if the point is covered there (LayoutScrollHit::covered). The mutex is held.
bool regionHolds(LayoutCompositor* c, const CompositorContent& content, PrLayoutVec point, uint32_t depth, bool* covered) {
    const LayoutScene* scene = content.scene;
    RawArray<PrLayoutSceneScroll> scrolls;
    addScrolls(c, content.embed, scrolls);
    RawArray<PrLayoutVec> offsets;
    layoutSceneScrollOffsets(scene, scrolls.data, scrolls.count, 0, offsets);
    LayoutScrollHit hit = layoutSceneScrollAt(scene, point, nullptr, 0, offsets.data);
    offsets.reset();
    scrolls.reset();
    if (hit.covered) {
        *covered = true;
        return true;
    }
    if (hit.blocks)
        return true;
    if (hit.slot == kPaintScrollNone || depth == kMaxEmbedDepth)
        return false;
    uint64_t embed = scene->slots.data[hit.slot].embed;
    const CompositorContent* inner = contentOf(c, embed);
    PrDAffine2 inverse{};
    return inner != nullptr && embed != content.embed &&
        prDAffine2Invert(prDAffine2FromAffine2(inner->transform), &inverse) &&
        regionHolds(c, *inner, layoutVecMapped(inverse, hit.point), depth + 1, covered);
}

// Plays the content that fills a slot, in the same way that the scene of a frame plays.
void playEmbedded(void* PR_NULLABLE context, uint64_t embed, PrLayoutVec, PrDrawList* list);

// Plays a part of the frame into `list`, without a fill for its canvas if `canvasFilled` is true.
void playPart(LayoutCompositor* c, const FramePart& part, PrDrawList* list, bool canvasFilled) {
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.canvasFilled = canvasFilled;
    options.effects = c->effects.data + part.effectStart;
    options.effectCount = part.effectCount;
    options.scrolls = c->offsets.data + part.scrollStart;
    options.scrollCount = part.scrollCount;
    options.scrollbars = c->bars.data + part.barStart;
    options.scrollbarCount = part.barCount;
    options.scrollbarOpacity = part.barOpacity;
    options.embed = playEmbedded;
    options.embedContext = c;
    prDrawListPushTransformAffine2(list, part.transform);
    prLayoutScenePlay(part.scene, list, &options);
    prDrawListPopTransform(list);
}

void playEmbedded(void* PR_NULLABLE context, uint64_t embed, PrLayoutVec, PrDrawList* list) {
    LayoutCompositor* c = static_cast<LayoutCompositor*>(context);
    if (c->depth == kMaxEmbedDepth)
        return;
    for (uint32_t i = 0; i < c->parts.count; ++i) {
        if (c->parts.data[i].embed != embed || embed == 0)
            continue;
        ++c->depth;
        playPart(c, c->parts.data[i], list, false);
        --c->depth;
        return;
    }
}

// A pause in scrolling longer than this is a pause by the user, not a stall.
constexpr double kScrollIdleMillis = 2000;

// Returns the transform to the target of the frames that the compositor presents, or the identity for one that presents
// none.
PrAffine2 presentTarget(const LayoutCompositor* c) {
    return c->desc.present != nullptr ? c->desc.target(c->desc.context) : prAffine2Identity();
}

// Makes a frame at the clock's time of the content committed for `start`, which `target` maps from the scene's px to
// the space of the list. Records it into `into` if it is not null, and otherwise into the compositor's list, which it
// presents. Returns the frame's canvas color, or transparent while nothing is committed for `start`.
PrColor16 frame(LayoutCompositor* c, PrDrawList* PR_NULLABLE into, uint64_t start, PrAffine2 target) {
    PrTimePerf started = prTimePerfNow();
    double time = c->desc.now(c->desc.context);
    prMutexLock(&c->mutex);
    // The smooth scrolls move to where they are at the frame's time.
    prLayoutScrollerStep(c->scroller, time, nullptr, nullptr);
    if (contentOf(c, start) == nullptr) {
        prMutexUnlock(&c->mutex);
        return PrColor16{};
    }
    // Gathers, for each content, its scene, its transform, the values of its tracks at the time of the frame, and its
    // scroll offsets.
    c->parts.clear();
    c->effects.clear();
    c->offsets.clear();
    c->bars.clear();
    uint32_t sampled = 0;
    // The presented scene's frame shows every change. A frame of another content shows that content's, and makes it a
    // content that frames show.
    if (start == 0) {
        c->unshown = false;
        for (uint32_t k = 0; k < c->contents.count; ++k)
            c->contents.data[k].unshown = false;
    } else if (CompositorContent* played = contentOf(c, start)) {
        played->unshown = false;
        played->played = true;
    }
    c->moving = false;
    c->fadeAt = 0;
    for (uint32_t k = 0; k < c->contents.count; ++k) {
        const CompositorContent& content = c->contents.data[k];
        // A track moves while its playback moves and its effect has not reached the end it plays toward. One whose
        // delay has not passed moves once it starts. A track of a content that no frame shows moves nothing shown.
        for (uint32_t i = 0; i < content.tracks.count && !c->moving && shows(content); ++i) {
            const PrLayoutTrack& track = content.tracks.data[i];
            if (!prLayoutPlaybackMoves(&track.playback))
                continue;
            double local = prLayoutPlaybackCurrentTime(&track.playback, time);
            PrLayoutComputedTiming computed = prLayoutEffectTimingCompute(&track.timing, local, track.playback.rate);
            c->moving = track.playback.rate > 0 ? local < computed.endTime : local > 0;
        }
        uint32_t effectStart = c->effects.count;
        sampled += layoutSceneSampleTracks(content.scene, content.tracks.data, content.tracks.count, time, c->effects);
        uint32_t scrollStart = c->offsets.count;
        addScrolls(c, content.embed, c->offsets);
        // The scrollbars show as the offsets that the frame plays make their containers active, on the clock in
        // seconds.
        uint32_t scrollCount = c->offsets.count - scrollStart;
        prLayoutScrollbarActivityNoteScrolls(content.activity, c->offsets.data + scrollStart, scrollCount, time / 1000);
        uint32_t barStart = c->bars.count;
        float barOpacity = 1;
        double next = 0;
        uint32_t barCount = prLayoutScrollbarActivityStates(content.activity, time / 1000, nullptr, 0, &barOpacity, &next);
        c->bars.resize(barStart + barCount);
        prLayoutScrollbarActivityStates(content.activity, time / 1000, c->bars.data + barStart, barCount, &barOpacity, &next);
        if (next != 0 && (c->fadeAt == 0 || next * 1000 < c->fadeAt))
            c->fadeAt = next * 1000;
        prLayoutSceneRetain(content.scene);
        c->parts.push(FramePart{
            .embed = content.embed,
            .scene = content.scene,
            .transform = content.transform,
            .effectStart = effectStart,
            .effectCount = c->effects.count - effectStart,
            .scrollStart = scrollStart,
            .scrollCount = scrollCount,
            .barStart = barStart,
            .barCount = barCount,
            .barOpacity = barOpacity,
        });
    }
    uint32_t scrolled = 0;
    for (uint32_t i = 0; i < c->scrolls.count; ++i)
        scrolled += c->scrolls.data[i].sequence != 0 ? 1 : 0;
    prMutexUnlock(&c->mutex);
    const FramePart* root = nullptr;
    for (uint32_t i = 0; i < c->parts.count; ++i) {
        if (c->parts.data[i].embed == start)
            root = &c->parts.data[i];
    }
    // The offset of the viewport, clamped to the range of the first container of the scene, which is the viewport.
    const LayoutScene* data = root->scene;
    PrLayoutVec shown = kLayoutVecZero;
    for (uint32_t i = 0; i < root->scrollCount && data->scrolls.count != 0; ++i) {
        const PrLayoutSceneScroll& scroll = c->offsets.data[root->scrollStart + i];
        if (scroll.node == kPrLayoutNodeNone)
            shown = layoutScrollClamp(scroll.offset, data->scrolls.data[0].range);
    }
    PrDrawList* list = into != nullptr ? into : c->list;
    if (into == nullptr)
        prDrawListClear(c->list);
    c->depth = 0;
    prDrawListPushTransformAffine2(list, target);
    playPart(c, *root, list, c->desc.canvasFilled);
    prDrawListPopTransform(list);
    PrColor16 canvas = prLayoutSceneCanvasColor(root->scene);
    for (uint32_t i = 0; i < c->parts.count; ++i)
        prLayoutSceneRelease(c->parts.data[i].scene);
    PrTimePerf played = prTimePerfNow();
    if (into == nullptr && c->desc.present != nullptr)
        c->desc.present(c->desc.context, c->list, canvas);
    PrTimePerf ended = prTimePerfNow();
    prMutexLock(&c->mutex);
    ++c->stats.frames;
    c->stats.sampled = sampled;
    c->stats.scrolled = scrolled;
    c->stats.frameMillis = prTimePerfMilliseconds(started, ended);
    double gap = c->lastStart.ticks != 0 ? prTimePerfMilliseconds(c->lastStart, started) : 0;
    if (gap > c->stats.longestGapMillis) {
        c->stats.longestGapMillis = gap;
        c->stats.longestGapFrame = c->stats.frames;
    }
    c->lastStart = started;
    // A frame that shows the viewport moved ends a gap. The gap counts only if an earlier frame also moved the
    // viewport.
    if (shown.x != c->shown.x || shown.y != c->shown.y) {
        double scrollGap = c->lastMoved.ticks != 0 ? prTimePerfMilliseconds(c->lastMoved, started) : 0;
        if (scrollGap > c->stats.longestScrollGapMillis && scrollGap < kScrollIdleMillis) {
            c->stats.longestScrollGapMillis = scrollGap;
            c->stats.longestScrollGapFrame = c->stats.frames;
        }
        c->lastMoved = started;
        c->shown = shown;
    }
    if (c->stats.frameMillis > c->stats.longestMillis) {
        c->stats.longestMillis = c->stats.frameMillis;
        c->stats.longestFrame = c->stats.frames;
        c->stats.longestPlayMillis = prTimePerfMilliseconds(started, played);
    }
    prMutexUnlock(&c->mutex);
    return canvas;
}

void serve(void* PR_NULLABLE context) {
    LayoutCompositor* c = static_cast<LayoutCompositor*>(context);
    for (;;) {
        prMutexLock(&c->mutex);
        bool ending = c->ending;
        prMutexUnlock(&c->mutex);
        if (ending)
            break;
        frame(c, nullptr, 0, presentTarget(c));
        prThreadSleep(c->desc.interval);
    }
}

// Frees what a content holds.
void resetContent(CompositorContent& content) {
    prLayoutSceneRelease(content.scene);
    content.tracks.reset();
    content.keyframes.reset();
    prLayoutScrollbarActivityDestroy(content.activity);
}

} // namespace

// Returns true if the compositor wants a frame: a frame would show something that the last one did not, of the
// presented scene or of a content that a frame shows. The caller holds the mutex.
bool wantsFrame(const LayoutCompositor* c) {
    if (contentOf(c, 0) == nullptr)
        return false;
    if (c->unshown || c->moving || prLayoutScrollerRunning(c->scroller))
        return true;
    for (uint32_t i = 0; i < c->contents.count; ++i) {
        if (c->contents.data[i].unshown && shows(c->contents.data[i]))
            return true;
    }
    return false;
}

// Marks that a frame would show what the last frame did not, if `changed`: a change of what the presented scene shows,
// whichever content it is in, as a user's scroll from the presented scene is. Returns true if the compositor did not
// want a frame and now does, in which case the caller calls notifyWanted once it releases the mutex. The caller holds
// the mutex.
bool markUnshown(LayoutCompositor* c, bool changed) {
    bool wanted = wantsFrame(c);
    c->unshown = c->unshown || changed;
    return !wanted && wantsFrame(c);
}

// Marks that the content committed for `embed` changed, if `changed`, as markUnshown does. Its change wants a frame
// only while a frame shows it.
bool markContentUnshown(LayoutCompositor* c, uint64_t embed, bool changed) {
    bool wanted = wantsFrame(c);
    if (CompositorContent* content = contentOf(c, embed))
        content->unshown = content->unshown || changed;
    return !wanted && wantsFrame(c);
}

// Marks the contents that the presented scene reaches through its slots, and those that their scenes reach in turn. The
// caller holds the mutex.
void reach(LayoutCompositor* c, uint64_t embed, uint32_t depth) {
    CompositorContent* content = contentOf(c, embed);
    if (content == nullptr || content->reached || depth > kMaxEmbedDepth)
        return;
    content->reached = true;
    const LayoutScene* scene = content->scene;
    for (uint32_t i = 0; scene != nullptr && i < scene->slots.count; ++i) {
        const LayoutSceneSlot& slot = scene->slots.data[i];
        if (slot.kind == LayoutSlotKind_Embed && slot.embed != embed)
            reach(c, slot.embed, depth + 1);
    }
}

// Finds again which contents the presented scene reaches, as a commit or a removal may change them. The caller holds
// the mutex.
void updateReached(LayoutCompositor* c) {
    for (uint32_t i = 0; i < c->contents.count; ++i)
        c->contents.data[i].reached = false;
    reach(c, 0, 0);
}

// Tells the host that the compositor wants a frame, if `wanted`. The caller does not hold the mutex, so that the host
// may call the compositor.
void notifyWanted(const LayoutCompositor* c, bool wanted) {
    if (wanted && c->desc.wantFrame != nullptr)
        c->desc.wantFrame(c->desc.context);
}

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrLayoutCompositor : LayoutCompositor {};

PrLayoutCompositor* prLayoutCompositorCreate(const PrLayoutCompositorDesc* desc) {
    PR_ASSERT(desc->present == nullptr || desc->target != nullptr);
    PrLayoutCompositor* c = allocZeroed<PrLayoutCompositor>();
    c->desc = *desc;
    if (c->desc.now == nullptr)
        c->desc.now = [](void* PR_NULLABLE) { return prTimeMonotonicMilliseconds(); };
    PrLayoutScrollerHost host{.context = static_cast<LayoutCompositor*>(c), .describe = describeLink, .move = moveLink};
    c->scroller = prLayoutScrollerCreate(&host);
    c->list = prDrawListCreate();
    prMutexInit(&c->mutex);
    c->threaded = desc->interval > 0;
    if (c->threaded)
        prThreadStart(&c->thread, serve, c);
    return c;
}

void prLayoutCompositorDestroy(PrLayoutCompositor* PR_NULLABLE compositor) {
    if (compositor == nullptr)
        return;
    if (compositor->threaded) {
        prMutexLock(&compositor->mutex);
        compositor->ending = true;
        prMutexUnlock(&compositor->mutex);
        prThreadJoin(&compositor->thread);
    }
    for (uint32_t i = 0; i < compositor->contents.count; ++i)
        resetContent(compositor->contents.data[i]);
    compositor->contents.reset();
    compositor->parts.reset();
    compositor->effects.reset();
    compositor->offsets.reset();
    compositor->bars.reset();
    compositor->scrolls.reset();
    prLayoutScrollerDestroy(compositor->scroller);
    compositor->chain.reset();
    prDrawListRelease(compositor->list);
    prMutexReset(&compositor->mutex);
    prMemoryFree(compositor);
}

void prLayoutCompositorCommit(PrLayoutCompositor* compositor, const PrLayoutCommit* commit) {
    LayoutCompositor* c = compositor;
    prLayoutSceneRetain(commit->scene);
    PR_ASSERT(commit->embed != 0 || prAffine2IsIdentity(commit->transform));
    prMutexLock(&c->mutex);
    CompositorContent* content = contentOf(c, commit->embed);
    // A commit of what a frame shows already, as a client that commits each of its frames makes, wants no frame.
    bool changed = content == nullptr || content->scene != commit->scene || commit->trackCount != 0 ||
        content->tracks.count != 0 || !prMemEquals(&content->transform, &commit->transform, sizeof(PrAffine2));
    if (content == nullptr) {
        content = &c->contents.emplace();
        *content = CompositorContent{};
        content->embed = commit->embed;
        content->activity = prLayoutScrollbarActivityCreate();
    }
    prLayoutScrollbarActivitySetWhileActive(content->activity, commit->scene->scrollbarsWhileActive);
    const PrLayoutScene* last = content->scene;
    content->scene = commit->scene;
    content->transform = commit->transform;
    content->tracks.clear();
    content->keyframes.clear();
    for (uint32_t i = 0; i < commit->trackCount; ++i) {
        content->keyframes.append(commit->tracks[i].keyframes, commit->tracks[i].keyframeCount);
        content->tracks.push(commit->tracks[i]);
    }
    // The copied tracks point at the keyframes of the content, which no longer move.
    uint32_t at = 0;
    for (uint32_t i = 0; i < content->tracks.count; ++i) {
        content->tracks.data[i].keyframes = content->keyframes.data + at;
        at += content->tracks.data[i].keyframeCount;
    }
    if (setScrolls(c, commit->embed, commit->scene, commit->scrolls, commit->scrollCount, commit->scrollsApplied))
        changed = true;
    // A new scene's boxes are where scroll anchoring moved them. An offset that the compositor's own scroll set, which
    // the client's offset did not replace, moves with them, so the scene and its offset arrive in the same frame.
    if (commit->scene != last) {
        const RawArray<PrLayoutScrollAdjustment>& adjustments = commit->scene->adjustments;
        for (uint32_t i = 0; i < adjustments.count; ++i) {
            CompositorScroll* own = scrollOf(c, commit->embed, adjustments.data[i].node);
            if (own != nullptr && own->sequence > commit->scrollsApplied)
                own->offset = own->offset + adjustments.data[i].delta;
        }
    }
    updateReached(c);
    c->stats.commits += changed && shows(*content) ? 1 : 0;
    bool wanted = markContentUnshown(c, commit->embed, changed);
    prMutexUnlock(&c->mutex);
    prLayoutSceneRelease(last);
    notifyWanted(c, wanted);
}

void prLayoutCompositorSetScrolls(PrLayoutCompositor* compositor, uint64_t embed,
        const PrLayoutSceneScroll* PR_NULLABLE scrolls, uint32_t count, uint32_t scrollsApplied) {
    prMutexLock(&compositor->mutex);
    const CompositorContent* content = contentOf(compositor, embed);
    bool changed = setScrolls(compositor, embed, content != nullptr ? content->scene : nullptr, scrolls, count,
        scrollsApplied);
    compositor->stats.scrolls += changed && content != nullptr && shows(*content) ? 1 : 0;
    bool wanted = markContentUnshown(compositor, embed, changed);
    prMutexUnlock(&compositor->mutex);
    notifyWanted(compositor, wanted);
}

void prLayoutCompositorRemove(PrLayoutCompositor* compositor, uint64_t embed) {
    const PrLayoutScene* last = nullptr;
    bool shown = false;
    prMutexLock(&compositor->mutex);
    for (uint32_t i = 0; i < compositor->contents.count; ++i) {
        if (compositor->contents.data[i].embed != embed)
            continue;
        shown = shows(compositor->contents.data[i]);
        last = compositor->contents.data[i].scene;
        compositor->contents.data[i].scene = nullptr;
        resetContent(compositor->contents.data[i]);
        compositor->contents.erase(i);
        break;
    }
    for (uint32_t i = compositor->scrolls.count; i-- != 0;) {
        if (compositor->scrolls.data[i].embed == embed)
            compositor->scrolls.erase(i);
    }
    compositor->stats.removals += shown ? 1 : 0;
    updateReached(compositor);
    // A frame that showed the content shows its slot empty now.
    bool wanted = markUnshown(compositor, shown);
    prMutexUnlock(&compositor->mutex);
    prLayoutSceneRelease(last);
    notifyWanted(compositor, wanted);
}

PrLayoutVec prLayoutCompositorScroll(PrLayoutCompositor* compositor, uint64_t embed, PrLayoutNode node, PrLayoutVec delta) {
    prMutexLock(&compositor->mutex);
    PrLayoutVec moved = kLayoutVecZero;
    PrLayoutScrollLink link{.owner = embed, .node = node};
    PrLayoutScrollLinkInfo info{};
    if (describeLink(compositor, link, &info)) {
        double now = compositor->desc.now(compositor->desc.context);
        prLayoutScrollerScrollTo(compositor->scroller, link, info.offset + delta, false, now);
        PrLayoutScrollLinkInfo after{};
        describeLink(compositor, link, &after);
        moved = after.offset - info.offset;
    }
    const CompositorContent* content = contentOf(compositor, embed);
    compositor->stats.scrolls += moved != kLayoutVecZero && content != nullptr && shows(*content) ? 1 : 0;
    bool wanted = markContentUnshown(compositor, embed, moved != kLayoutVecZero);
    prMutexUnlock(&compositor->mutex);
    notifyWanted(compositor, wanted);
    return moved;
}

bool prLayoutCompositorScrollAt(PrLayoutCompositor* compositor, uint64_t embed, PrLayoutVec point, PrLayoutVec delta,
        PrLayoutWheelPhase phase, bool smooth, double time) {
    prMutexLock(&compositor->mutex);
    compositor->chain.clear();
    if (const CompositorContent* root = contentOf(compositor, embed))
        chainAt(compositor, *root, point, 0);
    PrLayoutScrolled scrolled = prLayoutScrollerWheel(compositor->scroller, compositor->chain.data,
        compositor->chain.count, point, delta, phase, smooth ? PrLayoutScrollerFlag_Smooth : 0, time);
    bool any = scrolled.moved;
    if (any)
        prLayoutWheelSequenceMoved(&compositor->wheels);
    compositor->stats.scrolls += any ? 1 : 0;
    bool wanted = markUnshown(compositor, any);
    prMutexUnlock(&compositor->mutex);
    notifyWanted(compositor, wanted);
    return any;
}

bool prLayoutCompositorWheelBlocks(PrLayoutCompositor* compositor, uint64_t embed, PrLayoutVec point,
        PrLayoutWheelPhase phase, double time) {
    prMutexLock(&compositor->mutex);
    if (!prLayoutWheelSequenceNext(&compositor->wheels, point, time, phase)) {
        const CompositorContent* root = contentOf(compositor, embed);
        compositor->wheelCovered = false;
        compositor->wheelWaits = root != nullptr && regionHolds(compositor, *root, point, 0, &compositor->wheelCovered);
    }
    bool waits = compositor->wheelWaits || compositor->wheelCovered;
    prMutexUnlock(&compositor->mutex);
    return waits;
}

void prLayoutCompositorReleaseWheel(PrLayoutCompositor* compositor) {
    prMutexLock(&compositor->mutex);
    compositor->wheelWaits = false;
    prMutexUnlock(&compositor->mutex);
}

uint32_t prLayoutCompositorTakeScrolls(PrLayoutCompositor* compositor, const uint64_t* embeds, uint32_t count,
        PrLayoutScrollFn fn, void* PR_NULLABLE context) {
    RawArray<PrLayoutScroll> taking;
    prMutexLock(&compositor->mutex);
    for (uint32_t i = 0; i < compositor->scrolls.count; ++i) {
        CompositorScroll& own = compositor->scrolls.data[i];
        if (own.sequence == 0 || own.taken)
            continue;
        bool owned = false;
        for (uint32_t k = 0; k < count && !owned; ++k)
            owned = embeds[k] == own.embed;
        if (!owned)
            continue;
        own.taken = true;
        taking.push(PrLayoutScroll{own.embed, own.node, own.offset});
    }
    uint32_t taken = compositor->sequence;
    prMutexUnlock(&compositor->mutex);
    // The callback runs outside the mutex, so it may scroll.
    for (uint32_t i = 0; i < taking.count; ++i)
        fn(context, &taking.data[i]);
    taking.reset();
    return taken;
}

void prLayoutCompositorFrame(PrLayoutCompositor* compositor) {
    PR_ASSERT(!compositor->threaded);
    frame(compositor, nullptr, 0, presentTarget(compositor));
}

PrColor16 prLayoutCompositorPlay(PrLayoutCompositor* compositor, uint64_t embed, PrAffine2 transform, PrDrawList* list) {
    PR_ASSERT(!compositor->threaded);
    return frame(compositor, list, embed, transform);
}

bool prLayoutCompositorWantsFrame(const PrLayoutCompositor* compositor) {
    prMutexLock(&compositor->mutex);
    bool wants = wantsFrame(compositor);
    prMutexUnlock(&compositor->mutex);
    return wants;
}

double prLayoutCompositorFrameTime(const PrLayoutCompositor* compositor) {
    prMutexLock(&compositor->mutex);
    double at = compositor->fadeAt;
    prMutexUnlock(&compositor->mutex);
    return at;
}

void prLayoutCompositorNoteScrollbarPointer(PrLayoutCompositor* compositor, uint64_t embed, PrLayoutNode node,
        PrLayoutScrollFlags hovered, PrLayoutScrollFlags thumbHovered, PrLayoutScrollFlags pressed) {
    double now = compositor->desc.now(compositor->desc.context);
    prMutexLock(&compositor->mutex);
    CompositorContent* content = contentOf(compositor, embed);
    if (content != nullptr)
        prLayoutScrollbarActivityNotePointer(content->activity, node, hovered, thumbHovered, pressed, now / 1000);
    bool wanted = markContentUnshown(compositor, embed, content != nullptr);
    prMutexUnlock(&compositor->mutex);
    notifyWanted(compositor, wanted);
}

bool prLayoutCompositorScrollbarShows(const PrLayoutCompositor* compositor, uint64_t embed, PrLayoutNode node) {
    double now = compositor->desc.now(compositor->desc.context);
    prMutexLock(&compositor->mutex);
    const CompositorContent* content = contentOf(compositor, embed);
    bool shows = content != nullptr && prLayoutScrollbarActivityShows(content->activity, node, now / 1000);
    prMutexUnlock(&compositor->mutex);
    return shows;
}

PrLayoutCompositorStats prLayoutCompositorStats(const PrLayoutCompositor* compositor) {
    prMutexLock(&compositor->mutex);
    PrLayoutCompositorStats stats = compositor->stats;
    prMutexUnlock(&compositor->mutex);
    return stats;
}
