// Layout compositors: presenting scenes, and running the animations of the effects of their layers independently of the
// client.

#include "pr/layout_compositor.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/layout_scroller.h"
#include "pr/mem.h"
#include "pr/perf.h"
#include "pr/raw_array.h"
#include "pr/thread.h"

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
    PrClockTime timelineOrigin;        // the time on the clock at which the tracks' timeline is at zero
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

// The offset of a scroll container, which frames show: the client's last committed offset, moved by the compositor's
// own scrolls that the client has yet to include in a commit. Those are the movement that the client has yet to take,
// and the movement that it took after the take that its last commit applied.
struct CompositorScroll {
    uint64_t embed;
    PrLayoutNode node;
    PrLayoutScrollVec offset;
    PrLayoutScrollVec pending;      // the compositor's own movement that the client has yet to take
    PrLayoutScrollVec taken;        // movement that the client took, which no commit has yet applied
    uint32_t takenAt;               // the take that last took movement (prLayoutCompositorTakeScrolls)
    bool smooth;                    // the pending movement was handed over from a smooth scroll (PrLayoutScroll)
};

// Returns true if the offset that frames show for the container includes the compositor's own movement.
bool movedByCompositor(const CompositorScroll& own) {
    return own.pending != PrLayoutScrollVec{} || own.taken != PrLayoutScrollVec{};
}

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
    PrLayoutPlayer* player;                // plays the frames that the compositor presents, one at a time
    PrLayoutPlayer* PR_NULLABLE playing;   // scratch: the player of the frame in progress
    RawArray<FramePart> parts;             // scratch: the parts a frame plays
    RawArray<PrLayoutSceneEffect> effects; // scratch: the values the tracks give a frame, by part
    RawArray<PrLayoutSceneScroll> offsets; // scratch: the offsets a frame plays, by part
    RawArray<PrLayoutVec> trackOffsets;    // scratch: the offsets of a part's containers, for its scrolled tracks
    RawArray<PrLayoutScrollbarState> bars; // scratch: the scrollbar states a frame plays, by part
    uint32_t depth;                        // scratch: how many embedded contents the frame is playing inside
    mutable PrMutex mutex;
    RawArray<CompositorContent> contents;
    RawArray<CompositorScroll> scrolls;
    uint32_t takes;                 // incremented by each take that takes movement
    PrLayoutCompositorStats stats;
    bool unshown;                   // something was committed, removed or scrolled since the last frame
    PrClockTime fadeAt;             // when a scrollbar's state next changes without a note, on the clock, or absent
    PrClockTime tickAt;             // when a track with a frame rate next changes, on the clock, or absent

    // The current wheel sequence, on the clock of the description, whether its wheels wait for the client, and whether
    // they wait whatever the client releases, as over a covered point (LayoutScrollHit::covered).
    PrLayoutWheelSequence wheels;
    bool wheelWaits;
    bool wheelCovered;

    // What scrolls the contents' containers for a user's wheels (pr/layout_scroller.h), whose links are containers of
    // the contents by their embeds, and the chain of a wheel. The scroller's callbacks run with the mutex held.
    PrLayoutScroller* scroller;
    RawArray<PrLayoutScrollLink> chain;
    bool smoothly;                  // the scroller runs a smooth scroll now, so a dependent container's client glides
    bool handed;                    // a dependent container took movement for the client since the flag was cleared

    bool moving;                    // a track of the last frame's scenes, of no rate, changes as the clock advances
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

uint32_t containerOfNode(const LayoutScene* scene, PrLayoutNode node);

// Sets the client's offsets of `embed`, which include the movement that the client took up to the take `applied`, and
// moves each by the compositor's own movement that they do not include, within the container's range in `scene`, which
// the movement that the client has yet to take shrinks to. A dependent container (prLayoutTreeSetDependentScrolls)
// shows the client's offset alone, which the rest of the scene was drawn at, and its movement waits for the client to
// take it. A container that becomes dependent while the compositor moves it so shows the client's offset until the
// client takes the movement. Drops the offsets of containers that `scene` does not have. Returns true if an offset that
// a frame shows changed. The mutex is held.
bool setScrolls(LayoutCompositor* c, uint64_t embed, const LayoutScene* PR_NULLABLE scene,
        const PrLayoutSceneScroll* PR_NULLABLE scrolls, uint32_t count, uint32_t applied) {
    bool changed = false;
    for (uint32_t i = 0; i < count; ++i) {
        CompositorScroll* own = scrollOf(c, embed, scrolls[i].node);
        if (own == nullptr) {
            own = &c->scrolls.emplace();
            *own = CompositorScroll{.embed = embed, .node = scrolls[i].node};
            changed = true;
        }
        if (own->takenAt <= applied)
            own->taken = PrLayoutScrollVec{};
        // The client clamps the movement that it took as it applies it, so the pending movement goes on from there, and
        // keeps only what the range lets it move, which a later scroll back moves from.
        PrLayoutScrollVec base = scrolls[i].offset + own->taken;
        PrLayoutScrollVec offset = base + own->pending;
        uint32_t container = scene != nullptr ? containerOfNode(scene, scrolls[i].node) : kPaintScrollNone;
        if (container != kPaintScrollNone) {
            const PrLayoutScrollRange& range = scene->scrolls.data[container].range;
            base = prLayoutScrollClamp(base, range);
            offset = prLayoutScrollClamp(base + own->pending, range);
            own->pending = offset - base;
            if (layoutSceneScrollDepends(scene, container))
                offset = prLayoutScrollClamp(scrolls[i].offset, range);
            else
                own->smooth = false;   // frames show the movement now, so the client applies it at once
        }
        changed = changed || own->offset != offset;
        own->offset = offset;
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

// Describes a scroll container of a content for the scroller (PrLayoutScrollerHost::describe), at the compositor's
// offset for it. A dependent container (prLayoutTreeSetDependentScrolls) is a taker, whose movement the client applies
// (takeLink). The mutex is held.
bool describeLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollLinkInfo* out) {
    LayoutCompositor* c = static_cast<LayoutCompositor*>(context);
    const CompositorContent* content = contentOf(c, link.owner);
    uint32_t scroll = content != nullptr ? containerOfNode(content->scene, link.node) : kPaintScrollNone;
    if (scroll == kPaintScrollNone)
        return false;
    const LayoutSceneContainer& s = content->scene->scrolls.data[scroll];
    if (layoutSceneScrollDepends(content->scene, scroll)) {
        *out = PrLayoutScrollLinkInfo{
            .kind = PrLayoutScrollLinkKind_Taker,
            .userAxes = s.userAxes,
            .chainAxes = s.chainAxes,
        };
        return true;
    }
    const CompositorScroll* own = scrollOf(c, link.owner, link.node);
    *out = PrLayoutScrollLinkInfo{
        .kind = PrLayoutScrollLinkKind_Container,
        .userAxes = s.userAxes,
        .chainAxes = s.chainAxes,
        .offset = own != nullptr ? prLayoutScrollClamp(own->offset, s.range) : PrLayoutScrollVec{},
        .range = s.range,
        .port = s.portExtent,
    };
    return true;
}

// Moves a scroll container of a content as the compositor's own scroll, which its client takes. The mutex is held.
void moveLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollVec offset) {
    LayoutCompositor* c = static_cast<LayoutCompositor*>(context);
    CompositorScroll* own = scrollOf(c, link.owner, link.node);
    if (own == nullptr) {
        own = &c->scrolls.emplace();
        *own = CompositorScroll{.embed = link.owner, .node = link.node};
    }
    own->pending = own->pending + (offset - own->offset);
    own->offset = offset;
}

// Hands what a dependent container takes of a scroll to its client (PrLayoutScrollerHost::take): as much as its range
// lets it move from where the client will have it once it applies what it took and what waits for it. Frames show the
// container where the client last committed it until a commit applies the movement. The mutex is held.
PrLayoutVec takeLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutVec delta) {
    LayoutCompositor* c = static_cast<LayoutCompositor*>(context);
    const CompositorContent* content = contentOf(c, link.owner);
    uint32_t scroll = content != nullptr ? containerOfNode(content->scene, link.node) : kPaintScrollNone;
    CompositorScroll* own = scrollOf(c, link.owner, link.node);
    if (scroll == kPaintScrollNone || own == nullptr)
        return kLayoutVecZero;
    const PrLayoutScrollRange& range = content->scene->scrolls.data[scroll].range;
    // Each commit keeps the pending movement within the range from the client's offset (setScrolls), and so does each
    // take. What it hands is at most `delta`, which is a vector of units.
    PrLayoutScrollVec at = prLayoutScrollClamp(own->offset + own->taken, range) + own->pending;
    PrLayoutVec handed = prLayoutScrollVecToVec(prLayoutScrollClamp(at + prLayoutScrollVecFromVec(delta), range) - at);
    own->pending = own->pending + prLayoutScrollVecFromVec(handed);
    own->smooth = own->smooth || (c->smoothly && handed != kLayoutVecZero);
    c->handed = c->handed || handed != kLayoutVecZero;
    return handed;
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
bool playEmbedded(void* PR_NULLABLE context, uint64_t embed, PrLayoutVec, PrDrawPlay* out);

// Returns the play of a part of the frame, with `target` after its own transform, without a fill for its canvas if
// `canvasFilled` is true.
PrDrawPlay playPart(LayoutCompositor* c, const FramePart& part, PrAffine2 target, bool canvasFilled) {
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
    options.transform = prAffine2Concat(part.transform, target);
    return prLayoutScenePlay(part.scene, c->playing, &options);
}

bool playEmbedded(void* PR_NULLABLE context, uint64_t embed, PrLayoutVec, PrDrawPlay* out) {
    LayoutCompositor* c = static_cast<LayoutCompositor*>(context);
    if (c->depth == kMaxEmbedDepth)
        return false;
    for (uint32_t i = 0; i < c->parts.count; ++i) {
        if (c->parts.data[i].embed != embed || embed == 0)
            continue;
        ++c->depth;
        *out = playPart(c, c->parts.data[i], prAffine2Identity(), false);
        --c->depth;
        return true;
    }
    return false;
}

// Returns the transform to the target of the frames that the compositor presents, or the identity for one that presents
// none.
PrAffine2 presentTarget(const LayoutCompositor* c) {
    return c->desc.present != nullptr ? c->desc.target(c->desc.context) : prAffine2Identity();
}

// Tells the host that the compositor wants a frame, if `wanted`. The caller does not hold the mutex, so that the host
// may call the compositor.
void notifyWanted(const LayoutCompositor* c, bool wanted) {
    if (wanted && c->desc.wantFrame != nullptr)
        c->desc.wantFrame(c->desc.context);
}

// Makes a frame at the clock's time of the content committed for `start`, which `target` maps from the scene's px to
// the space of the play. Writes its play, made by `player`, to `into` if it is not null, and otherwise presents the
// play that the compositor's own player makes. Returns the frame's canvas color, or transparent while nothing is
// committed for `start`.
PrColor16 frame(LayoutCompositor* c, PrLayoutPlayer* PR_NULLABLE player, PrDrawPlay* PR_NULLABLE into, uint64_t start,
        PrAffine2 target) {
    PR_PERF_SCOPE("layout.compositor.frame");
    PrClockTime time = prClockNow(c->desc.clock);
    prMutexLock(&c->mutex);
    // The smooth scrolls move to where they are at the frame's time. One whose container has become dependent hands the
    // rest of it to the client, which goes on smoothly.
    c->smoothly = true;
    c->handed = false;
    prLayoutScrollerStep(c->scroller, time, nullptr, nullptr);
    c->smoothly = false;
    // Movement handed to the client asks the host for a frame, whose rendering update takes it.
    bool handed = c->handed;
    if (contentOf(c, start) == nullptr) {
        prMutexUnlock(&c->mutex);
        notifyWanted(c, handed);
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
    c->fadeAt = prClockTimeNone();
    c->tickAt = prClockTimeNone();
    for (uint32_t k = 0; k < c->contents.count; ++k) {
        const CompositorContent& content = c->contents.data[k];
        double timelineTime = content.tracks.count != 0 ? time - content.timelineOrigin : 0;
        // A track moves while its playback moves and its effect has not reached the end it plays toward. One whose
        // delay has not passed moves once it starts. A scrolled track moves only as its container scrolls, for which a
        // frame is made anyway. A track with a frame rate changes only at its next tick. A track of a content that no
        // frame shows moves nothing shown.
        for (uint32_t i = 0; i < content.tracks.count && shows(content); ++i) {
            const PrLayoutTrack& track = content.tracks.data[i];
            if (track.scrolled)
                continue;
            if (track.frameRate > 0) {
                double tick = prLayoutTrackNextTick(&track, timelineTime);
                if (!prF64IsNan(tick))
                    c->tickAt = prClockTimeEarliest(c->tickAt, content.timelineOrigin + tick);
                continue;
            }
            if (c->moving || !prLayoutPlaybackMoves(&track.playback))
                continue;
            double local = prLayoutPlaybackCurrentTime(&track.playback, timelineTime);
            PrLayoutComputedTiming computed = prLayoutEffectTimingCompute(&track.timing, local, track.playback.rate, false);
            c->moving = track.playback.rate > 0 ? local < computed.endTime : local > 0;
        }
        // The scrolled tracks are sampled at the offsets that the frame plays.
        uint32_t scrollStart = c->offsets.count;
        addScrolls(c, content.embed, c->offsets);
        uint32_t scrollCount = c->offsets.count - scrollStart;
        uint32_t effectStart = c->effects.count;
        sampled += layoutSceneSampleTracks(content.scene, content.tracks.data, content.tracks.count, timelineTime,
            c->offsets.data + scrollStart, scrollCount, c->trackOffsets, c->effects);
        // The scrollbars show as the offsets that the frame plays make their containers active.
        prLayoutScrollbarActivityNoteScrolls(content.activity, c->offsets.data + scrollStart, scrollCount, time);
        uint32_t barStart = c->bars.count;
        float barOpacity = 1;
        PrClockTime next{};
        uint32_t barCount = prLayoutScrollbarActivityStates(content.activity, time, nullptr, 0, &barOpacity, &next);
        c->bars.resize(barStart + barCount);
        prLayoutScrollbarActivityStates(content.activity, time, c->bars.data + barStart, barCount, &barOpacity, &next);
        c->fadeAt = prClockTimeEarliest(c->fadeAt, next);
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
        scrolled += movedByCompositor(c->scrolls.data[i]) ? 1 : 0;
    prMutexUnlock(&c->mutex);
    const FramePart* root = nullptr;
    for (uint32_t i = 0; i < c->parts.count; ++i) {
        if (c->parts.data[i].embed == start)
            root = &c->parts.data[i];
    }
    c->depth = 0;
    c->playing = player != nullptr ? player : c->player;
    PrDrawPlay play = playPart(c, *root, target, c->desc.canvasFilled);
    c->playing = nullptr;
    PrColor16 canvas = prLayoutSceneCanvasColor(root->scene);
    for (uint32_t i = 0; i < c->parts.count; ++i)
        prLayoutSceneRelease(c->parts.data[i].scene);
    if (into != nullptr) {
        *into = play;
    } else if (c->desc.present != nullptr) {
        PR_PERF_SCOPE("layout.compositor.present");
        c->desc.present(c->desc.context, &play, canvas);
    }
    prMutexLock(&c->mutex);
    ++c->stats.frames;
    c->stats.sampled = sampled;
    c->stats.scrolled = scrolled;
    prMutexUnlock(&c->mutex);
    notifyWanted(c, handed);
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
        frame(c, nullptr, nullptr, 0, presentTarget(c));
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
    // A scrollbar's fade and a track's tick change what a frame shows once their time comes.
    PrClockTime at = prClockTimeEarliest(c->fadeAt, c->tickAt);
    if (!prClockTimeIsNone(at) && prClockNow(c->desc.clock) >= at)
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

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrLayoutCompositor : LayoutCompositor {};

PrLayoutCompositor* prLayoutCompositorCreate(const PrLayoutCompositorDesc* desc) {
    PR_ASSERT(desc->present == nullptr || desc->target != nullptr);
    PrLayoutCompositor* c = allocZeroed<PrLayoutCompositor>();
    c->desc = *desc;
    PR_ASSERT(desc->clock != nullptr);
    PrLayoutScrollerHost host{
        .context = static_cast<LayoutCompositor*>(c),
        .describe = describeLink,
        .move = moveLink,
        .take = takeLink,
    };
    c->scroller = prLayoutScrollerCreate(&host);
    c->player = prLayoutPlayerCreate();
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
    compositor->trackOffsets.reset();
    compositor->bars.reset();
    compositor->scrolls.reset();
    prLayoutScrollerDestroy(compositor->scroller);
    compositor->chain.reset();
    prLayoutPlayerDestroy(compositor->player);
    prMutexReset(&compositor->mutex);
    prMemoryFree(compositor);
}

void prLayoutCompositorCommit(PrLayoutCompositor* compositor, const PrLayoutCommit* commit) {
    LayoutCompositor* c = compositor;
    for (uint32_t i = 0; i < commit->sceneCount; ++i) {
        PR_ASSERT(commit->scenes[i].embed != 0 || prAffine2IsIdentity(commit->scenes[i].transform));
        prLayoutSceneRetain(commit->scenes[i].scene);
    }
    RawArray<const PrLayoutScene*> released;
    RawArray<bool> changes;
    prMutexLock(&c->mutex);
    bool wanted = wantsFrame(c);
    for (uint32_t i = 0; i < commit->sceneCount; ++i) {
        const PrLayoutCommitScene& committed = commit->scenes[i];
        CompositorContent* content = contentOf(c, committed.embed);
        // A commit of what a frame shows already, as a client that commits each of its frames makes, wants no frame.
        bool changed = content == nullptr || content->scene != committed.scene || committed.trackCount != 0 ||
            content->tracks.count != 0 || !prMemEquals(&content->transform, &committed.transform, sizeof(PrAffine2));
        if (content == nullptr) {
            content = &c->contents.emplace();
            *content = CompositorContent{};
            content->embed = committed.embed;
            content->activity = prLayoutScrollbarActivityCreate();
        }
        prLayoutScrollbarActivitySetWhileActive(content->activity, committed.scene->scrollbarsWhileActive);
        const PrLayoutScene* last = content->scene;
        content->scene = committed.scene;
        content->transform = committed.transform;
        PR_ASSERT(committed.trackCount == 0 || !prClockTimeIsNone(committed.timelineOrigin));
        content->timelineOrigin = committed.timelineOrigin;
        content->tracks.clear();
        content->keyframes.clear();
        for (uint32_t k = 0; k < committed.trackCount; ++k) {
            content->keyframes.append(committed.tracks[k].keyframes, committed.tracks[k].keyframeCount);
            content->tracks.push(committed.tracks[k]);
        }
        // The copied tracks point at the keyframes of the content, which no longer move.
        uint32_t at = 0;
        for (uint32_t k = 0; k < content->tracks.count; ++k) {
            content->tracks.data[k].keyframes = content->keyframes.data + at;
            at += content->tracks.data[k].keyframeCount;
        }
        if (setScrolls(c, committed.embed, committed.scene, committed.scrolls, committed.scrollCount,
                commit->scrollsApplied))
            changed = true;
        content->unshown = content->unshown || changed;
        changes.push(changed);
        if (last != nullptr)
            released.push(last);
    }
    bool removedShown = false;
    for (uint32_t i = 0; i < commit->removedCount; ++i) {
        uint64_t embed = commit->removed[i];
        for (uint32_t k = 0; k < c->contents.count; ++k) {
            if (c->contents.data[k].embed != embed)
                continue;
            removedShown = removedShown || shows(c->contents.data[k]);
            c->stats.removals += shows(c->contents.data[k]) ? 1 : 0;
            released.push(c->contents.data[k].scene);
            c->contents.data[k].scene = nullptr;
            resetContent(c->contents.data[k]);
            c->contents.erase(k);
            break;
        }
        for (uint32_t k = c->scrolls.count; k-- != 0;) {
            if (c->scrolls.data[k].embed == embed)
                c->scrolls.erase(k);
        }
    }
    updateReached(c);
    // What a frame shows is counted once it is known which contents the frame reaches.
    for (uint32_t i = 0; i < commit->sceneCount; ++i) {
        const CompositorContent* content = contentOf(c, commit->scenes[i].embed);
        c->stats.commits += content != nullptr && changes.data[i] && shows(*content) ? 1 : 0;
    }
    // A frame that showed a removed content shows its slot empty now.
    c->unshown = c->unshown || removedShown;
    bool wants = !wanted && wantsFrame(c);
    prMutexUnlock(&c->mutex);
    for (const PrLayoutScene* scene : released)
        prLayoutSceneRelease(scene);
    released.reset();
    changes.reset();
    notifyWanted(c, wants);
}

PrLayoutVec prLayoutCompositorScroll(PrLayoutCompositor* compositor, uint64_t embed, PrLayoutNode node, PrLayoutVec delta) {
    prMutexLock(&compositor->mutex);
    PrLayoutVec moved = kLayoutVecZero;
    PrLayoutScrollLink link{.owner = embed, .node = node};
    PrLayoutScrollLinkInfo info{};
    bool handed = false;
    bool described = describeLink(compositor, link, &info);
    if (described && info.kind == PrLayoutScrollLinkKind_Taker) {
        moved = takeLink(compositor, link, delta);
        handed = true;
    } else if (described) {
        PrClockTime now = prClockNow(compositor->desc.clock);
        prLayoutScrollerScrollTo(compositor->scroller, link, info.offset + prLayoutScrollVecFromVec(delta), false, now);
        PrLayoutScrollLinkInfo after{};
        describeLink(compositor, link, &after);
        // It moved no further than `delta`, which is a vector of units.
        moved = prLayoutScrollVecToVec(after.offset - info.offset);
    }
    // Movement that the compositor hands to the client shows in no frame until the client commits it. Movement handed
    // to the client asks the host for a frame, whose rendering update takes it.
    bool shown = moved != kLayoutVecZero && !handed;
    const CompositorContent* content = contentOf(compositor, embed);
    compositor->stats.scrolls += shown && content != nullptr && shows(*content) ? 1 : 0;
    bool wanted = markContentUnshown(compositor, embed, shown) || (handed && moved != kLayoutVecZero);
    prMutexUnlock(&compositor->mutex);
    notifyWanted(compositor, wanted);
    return moved;
}

bool prLayoutCompositorScrollAt(PrLayoutCompositor* compositor, uint64_t embed, PrLayoutVec point, PrLayoutVec delta,
        PrLayoutWheelPhase phase, bool smooth, PrClockTime time) {
    prMutexLock(&compositor->mutex);
    compositor->chain.clear();
    if (const CompositorContent* root = contentOf(compositor, embed))
        chainAt(compositor, *root, point, 0);
    compositor->smoothly = smooth;
    PrLayoutScrolled scrolled = prLayoutScrollerWheel(compositor->scroller, compositor->chain.data,
        compositor->chain.count, point, delta, phase, smooth ? PrLayoutScrollerFlag_Smooth : 0, time);
    compositor->smoothly = false;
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
        PrLayoutWheelPhase phase, PrClockTime time) {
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

bool prLayoutCompositorHasScrolls(const PrLayoutCompositor* compositor, const uint64_t* embeds, uint32_t count) {
    prMutexLock(&compositor->mutex);
    bool has = false;
    for (uint32_t i = 0; i < compositor->scrolls.count && !has; ++i) {
        const CompositorScroll& own = compositor->scrolls.data[i];
        if (own.pending == PrLayoutScrollVec{})
            continue;
        for (uint32_t k = 0; k < count && !has; ++k)
            has = embeds[k] == own.embed;
    }
    prMutexUnlock(&compositor->mutex);
    return has;
}

uint32_t prLayoutCompositorTakeScrolls(PrLayoutCompositor* compositor, const uint64_t* embeds, uint32_t count,
        PrLayoutScrollFn fn, void* PR_NULLABLE context) {
    RawArray<PrLayoutScroll> taking;
    prMutexLock(&compositor->mutex);
    uint32_t take = compositor->takes + 1;
    for (uint32_t i = 0; i < compositor->scrolls.count; ++i) {
        CompositorScroll& own = compositor->scrolls.data[i];
        if (own.pending == PrLayoutScrollVec{})
            continue;
        bool owned = false;
        for (uint32_t k = 0; k < count && !owned; ++k)
            owned = embeds[k] == own.embed;
        if (!owned)
            continue;
        taking.push(PrLayoutScroll{.embed = own.embed, .node = own.node, .delta = own.pending, .smooth = own.smooth});
        own.taken = own.taken + own.pending;
        own.pending = PrLayoutScrollVec{};
        own.smooth = false;
        own.takenAt = take;
    }
    if (taking.count != 0)
        compositor->takes = take;
    uint32_t taken = compositor->takes;
    prMutexUnlock(&compositor->mutex);
    // The callback runs outside the mutex, so it may scroll.
    for (uint32_t i = 0; i < taking.count; ++i)
        fn(context, &taking.data[i]);
    taking.reset();
    return taken;
}

void prLayoutCompositorFrame(PrLayoutCompositor* compositor) {
    PR_ASSERT(!compositor->threaded);
    frame(compositor, nullptr, nullptr, 0, presentTarget(compositor));
}

PrColor16 prLayoutCompositorPlay(PrLayoutCompositor* compositor, uint64_t embed, PrAffine2 transform,
        PrLayoutPlayer* player, PrDrawPlay* out) {
    PR_ASSERT(!compositor->threaded);
    *out = PrDrawPlay{};
    return frame(compositor, player, out, embed, transform);
}

bool prLayoutCompositorWantsFrame(const PrLayoutCompositor* compositor) {
    prMutexLock(&compositor->mutex);
    bool wants = wantsFrame(compositor);
    prMutexUnlock(&compositor->mutex);
    return wants;
}

PrClockTime prLayoutCompositorFrameTime(const PrLayoutCompositor* compositor) {
    prMutexLock(&compositor->mutex);
    PrClockTime at = prClockTimeEarliest(compositor->fadeAt, compositor->tickAt);
    prMutexUnlock(&compositor->mutex);
    return at;
}

void prLayoutCompositorNoteScrollbarPointer(PrLayoutCompositor* compositor, uint64_t embed, PrLayoutNode node,
        PrLayoutScrollFlags hovered, PrLayoutScrollFlags thumbHovered, PrLayoutScrollFlags pressed) {
    PrClockTime now = prClockNow(compositor->desc.clock);
    prMutexLock(&compositor->mutex);
    CompositorContent* content = contentOf(compositor, embed);
    bool changed = content != nullptr &&
        prLayoutScrollbarActivityNotePointer(content->activity, node, hovered, thumbHovered, pressed, now);
    bool wanted = markContentUnshown(compositor, embed, changed);
    prMutexUnlock(&compositor->mutex);
    notifyWanted(compositor, wanted);
}

bool prLayoutCompositorScrollbarShows(const PrLayoutCompositor* compositor, uint64_t embed, PrLayoutNode node) {
    PrClockTime now = prClockNow(compositor->desc.clock);
    prMutexLock(&compositor->mutex);
    const CompositorContent* content = contentOf(compositor, embed);
    bool shows = content != nullptr && prLayoutScrollbarActivityShows(content->activity, node, now);
    prMutexUnlock(&compositor->mutex);
    return shows;
}

PrLayoutCompositorStats prLayoutCompositorStats(const PrLayoutCompositor* compositor) {
    prMutexLock(&compositor->mutex);
    PrLayoutCompositorStats stats = compositor->stats;
    prMutexUnlock(&compositor->mutex);
    return stats;
}
