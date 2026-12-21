// Layout compositors: presenting scenes, and running the animations of their layers' effects and their scrolling
// separately from the client.
//
// A client commits its frames: each a scene with the tracks that animate its layers' opacity and transform, and the
// scenes of the contents that it embeds, together. At each frame the compositor plays the scenes with each track's
// value at the frame's time, and hands the play to the host to present. A compositor with a thread of its own presents
// on that thread, so composited animations run while the client's thread is busy.
//
// A compositor holds the offsets of the scenes' scroll containers, because a scene holds none. Each is the client's
// offset, given by its last commit, moved by the compositor's own scrolls, made as a user scrolls the containers in the
// compositor, that the commit did not yet include. The compositor hands its scrolls back to the client as how far each
// moved a container, which the client adds to its own offset, so a scroll on either side is never undone by the other.
//
// A scene's slots of embedded content (PrLayoutContentKind_Embed) show the scenes committed for their ids, each with
// its own tracks and scroll containers, so an embedded document updates without the scene around it. A scroll at a
// point over a slot scrolls the embedded scene first, and what that scene cannot take goes on to the containers around
// the slot.
//
// A user's wheel scrolls in the compositor without the client, except over a scene's wheel region, where the client may
// cancel it. The compositor answers which wheels wait for the client, one gesture at a time.
//
// The compositor decides how each scene's scrollbars show (PrLayoutScrollbarActivity): their containers are active as
// the offsets that its frames play change, whatever moved them, and as the client notes the pointer on them. The
// activity of a content lasts across the scenes committed for it.

#pragma once

#include "pr/base.h"
#include "pr/clock.h"
#include "pr/draw_play.h"
#include "pr/geom.h"
#include "pr/layout_animation.h"
#include "pr/layout_scene.h"
#include "pr/layout_scrollbars.h"
#include "pr/layout_wheel.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What presents scenes.
typedef struct PrLayoutCompositor PrLayoutCompositor;

// Presents `play`, which the compositor made for a frame. What it names stays alive until the compositor has made two
// more frames. The play is in target pixels: the compositor maps the presented scene's px to them by the transform that
// `target` returns (PrLayoutTargetFn). `canvas` is the frame's canvas color: that of the scene committed with no embed
// (prLayoutSceneCanvasColor). The play fills the canvas with it unless the host does
// (PrLayoutCompositorDesc::canvasFilled). Called on the thread that makes the frame.
typedef void (*PrLayoutPresentFn)(void* PR_NULLABLE context, const PrDrawPlay* play, PrColor16 canvas);

// Returns the transform from the presented scene's px to the pixels of the target that the host presents frames to,
// such as a scale by the pixel ratio of the window's display. Called for each frame that the compositor presents, on
// the thread that makes the frame, so that each frame follows changes to the target.
typedef PrAffine2 (*PrLayoutTargetFn)(void* PR_NULLABLE context);

// Called when the compositor comes to want a frame (prLayoutCompositorWantsFrame), on the thread whose call to the
// compositor caused it, which may be any thread. A host that makes frames only as they are needed requests one.
typedef void (*PrLayoutWantFrameFn)(void* PR_NULLABLE context);

// How a compositor presents. Its callbacks are called with `context`.
typedef struct PrLayoutCompositorDesc {
    void* PR_NULLABLE context;
    const PrClock* clock;                       // times the frames, as the tracks' timings do; outlives the compositor
    PrLayoutPresentFn PR_NULLABLE present;      // null for a host that records its frames (prLayoutCompositorPlay)
    PrLayoutTargetFn PR_NULLABLE target;        // required with `present`
    PrLayoutWantFrameFn PR_NULLABLE wantFrame;  // null for a host that makes frames whether they are wanted or not
    double interval;                            // the milliseconds between frames its thread makes, or zero for none

    // True if the host fills what lies beneath each play that it presents with the frame's canvas color, as its render
    // pass's clear does, so that the play draws no fill for the canvas (PrLayoutScenePlayOptions::canvasFilled).
    bool canvasFilled;
} PrLayoutCompositorDesc;

// Creates a compositor with nothing committed, and starts its thread if it has one.
PrLayoutCompositor* prLayoutCompositorCreate(const PrLayoutCompositorDesc* desc);

// Ends the compositor's thread, if it has one, and frees the compositor and what it holds.
void prLayoutCompositorDestroy(PrLayoutCompositor* PR_NULLABLE compositor);

// One scene of a commit: the presented scene, or the content of an embed.
typedef struct PrLayoutCommitScene {
    // The embedded content that the scene fills, which the slots of committed scenes name (PrLayoutContentKind_Embed),
    // or zero for the scene that the compositor presents.
    uint64_t embed;

    const PrLayoutScene* scene;

    // The transform from an embedded scene's px to the px of its slot, such as a zoom's scale. It must be the identity
    // for the presented scene, whose px each frame maps to its target instead (PrLayoutTargetFn,
    // prLayoutCompositorPlay).
    PrAffine2 transform;

    // The tracks that animate the scene's layers, and the time on the compositor's clock at which their timeline is at
    // zero, which may be absent if there are none.
    const PrLayoutTrack* PR_NULLABLE tracks;
    uint32_t trackCount;
    PrClockTime timelineOrigin;

    // The client's offsets for the scene's scroll containers (prLayoutSceneScrolls).
    const PrLayoutSceneScroll* PR_NULLABLE scrolls;
    uint32_t scrollCount;
} PrLayoutCommitScene;

// What a client commits: one frame of what it shows. The client's frame is its scenes together, so that no frame of the
// compositor shows one of them with another from a different commit.
typedef struct PrLayoutCommit {
    const PrLayoutCommitScene* PR_NULLABLE scenes;
    uint32_t sceneCount;

    // The embedded contents that the client no longer shows, whose slots then show nothing.
    const uint64_t* PR_NULLABLE removed;
    uint32_t removedCount;

    // What prLayoutCompositorTakeScrolls returned for the last scrolls that the client applied before it read the
    // scenes' offsets, or zero if it applied none. The compositor moves each offset by its scrolls that came after.
    uint32_t scrollsApplied;
} PrLayoutCommit;

// Applies a client's frame at once: each scene replaces what was committed for its embed before, along with its tracks
// and the client's scroll offsets, and the removed contents are dropped with their offsets. The compositor holds a
// reference to each scene and copies the tracks and offsets. It drops the offsets of containers that a scene does not
// have. Callable from any thread.
void prLayoutCompositorCommit(PrLayoutCompositor* compositor, const PrLayoutCommit* commit);

// Scrolls the scroll container `node` of the scene committed for `embed` (zero for the presented scene), or its
// viewport for kPrLayoutNodeNone, by `delta` in the scene's units, within its range. Returns how far it moved, or zero
// if nothing is committed or the scene has no such container. Callable from any thread. The frames made after the call
// show the offset, except for a dependent container (prLayoutTreeSetDependentScrolls), whose movement the frames show
// once the client takes it (prLayoutCompositorTakeScrolls) and commits it.
PrLayoutVec prLayoutCompositorScroll(PrLayoutCompositor* compositor, uint64_t embed, PrLayoutNode node, PrLayoutVec delta);

// Scrolls in the same way as a user's scroll by `delta` at `point`, both in the units of the scene committed for
// `embed`, which is zero for the presented scene. The innermost scroll container at that point that the user may scroll
// along an axis takes what it can, and passes the rest on to the containers around it
// (css-overscroll-1/#scroll-chaining), from an embedded scene's containers to those around its slot. Scrolls form
// sequences as wheels do (kPrLayoutWheelSequenceGap), timed by `time`, the scroll's time on the compositor's clock,
// which is the clock of the user's input: the first container that a sequence moves takes the rest of the sequence
// alone, and stops at its end, so that a gesture scrolls one container (pr/layout_scroller.h). A `smooth` scroll, as a
// wheel's notch makes, moves each container smoothly from where it is heading. A dependent container
// (prLayoutTreeSetDependentScrolls) takes its part of the scroll as the others do, and the client applies it once it
// takes it (prLayoutCompositorTakeScrolls). Returns true if any container moved, started to move or took part of the
// scroll for the client. Callable from any thread.
bool prLayoutCompositorScrollAt(PrLayoutCompositor* compositor, uint64_t embed, PrLayoutVec point, PrLayoutVec delta,
    PrLayoutWheelPhase phase, bool smooth, PrClockTime time);

// Returns true if a user's wheel at `point`, in the units of the scene committed for `embed` (zero for the presented
// scene), waits for the client, which may cancel it, before anything scrolls. The first wheel of a sequence waits if
// the point is in the wheel region of that scene or of a scene embedded in a slot there (PrLayoutWheelEvents_Blocking).
// The rest of the sequence waits as the first did, until the client releases it. A sequence that starts where a
// positioned box painted over a scroll container of another container may take the wheel waits throughout, and the
// client scrolls it, since only the client's hit test knows which box is there. `time` is the wheel's time on the
// compositor's clock, which times the sequence. A wheel that does not wait is the host's to scroll
// (prLayoutCompositorScrollAt). Callable from any thread.
bool prLayoutCompositorWheelBlocks(PrLayoutCompositor* compositor, uint64_t embed, PrLayoutVec point,
    PrLayoutWheelPhase phase, PrClockTime time);

// Lets the rest of the current wheel sequence scroll without waiting, as the client does once no listener canceled the
// sequence's first wheel. Callable from any thread.
void prLayoutCompositorReleaseWheel(PrLayoutCompositor* compositor);

// How far a compositor's own scrolls moved one scroll container in the scene committed for `embed`, which is zero for
// the presented scene. The container is an element, or the viewport for kPrLayoutNodeNone. The movement of a dependent
// container (prLayoutTreeSetDependentScrolls) is the client's to make, smoothly from where it is heading if `smooth`,
// as a scroll that the compositor would have run smoothly.
typedef struct PrLayoutScroll {
    uint64_t embed;
    PrLayoutNode node;
    PrLayoutScrollVec delta;
    bool smooth;
} PrLayoutScroll;

// Called with each scroll a compositor hands back.
typedef void (*PrLayoutScrollFn)(void* PR_NULLABLE context, const PrLayoutScroll* scroll);

// Returns true if the compositor scrolled a container of the client's contents, the `count` embeds of `embeds`, that
// the client has not taken (prLayoutCompositorTakeScrolls). A client asks for an update of its own while it does.
// Callable from any thread.
bool prLayoutCompositorHasScrolls(const PrLayoutCompositor* compositor, const uint64_t* embeds, uint32_t count);

// Calls `fn` with how far the compositor scrolled each scroll container of the client's contents, the `count` embeds of
// `embeds`, since the client last took it, for the client to add to its tree's offset (prLayoutNodeSetScroll). The
// scrolls of other clients' contents wait for them. Returns the value that the client commits as
// PrLayoutCommit::scrollsApplied with the first scenes it records after applying the scrolls.
uint32_t prLayoutCompositorTakeScrolls(PrLayoutCompositor* compositor, const uint64_t* embeds, uint32_t count,
    PrLayoutScrollFn fn, void* PR_NULLABLE context);

// Makes and presents a frame at the clock's time, on the caller's thread, for a compositor with no thread of its own.
// Does nothing before the first commit.
void prLayoutCompositorFrame(PrLayoutCompositor* compositor);

// Makes a frame at the clock's time as prLayoutCompositorFrame does, but of the scene committed for `embed`, and writes
// its play, made by `player`, to `out` rather than presenting it: for a host that draws the frame among content of its
// own, or keeps it, as a screenshot does, and for a window that shows a content of its own, such as a popup's, with
// zero for the presented scene. What the play names stays alive as long as the player's plays do (prLayoutScenePlay).
// `transform` maps the scene's px to the space of the play, after the commit transform of an embedded scene. It is a
// scale by the display's pixel ratio for a play that a window presents, and the identity for a play drawn among content
// in px. Returns the frame's canvas color, which the play fills unless the host does
// (PrLayoutCompositorDesc::canvasFilled), or transparent, with an empty play, while nothing is committed for `embed`.
PrColor16 prLayoutCompositorPlay(PrLayoutCompositor* compositor, uint64_t embed, PrAffine2 transform,
    PrLayoutPlayer* player, PrDrawPlay* out);

// Returns true if a frame would show what the last frame did not: a commit, a removal or a scroll since then, a
// composited animation that changes as the clock advances, or one with a frame rate whose next tick has come, of a
// content that a frame shows. A frame shows the scene committed with no embed, the contents that its slots embed, in
// turn, and those that the host plays (prLayoutCompositorPlay). The changes of other contents, as of a tab that no slot
// shows, want no frame until a slot shows them. A host that makes frames only as they are needed makes one while this
// is true: as the compositor's wantFrame callback asks, and after each frame while an animation runs. Returns false
// before the first commit.
bool prLayoutCompositorWantsFrame(const PrLayoutCompositor* compositor);

// Returns the time on the clock at which a frame next shows what the last frame did not with nothing else changing, as
// a scrollbar's fade or the next tick of a track with a frame rate does, or the absent time for none. A host that makes
// frames only as they are needed makes one then, and from then a frame is wanted (prLayoutCompositorWantsFrame).
PrClockTime prLayoutCompositorFrameTime(const PrLayoutCompositor* compositor);

// Notes where the pointer is on the scrollbars of the scene committed for `embed`, at the clock's time, as
// prLayoutScrollbarActivityNotePointer describes. The frames after the call show it, and a note that changed it wants a
// frame (prLayoutCompositorWantsFrame). Callable from any thread.
void prLayoutCompositorNoteScrollbarPointer(PrLayoutCompositor* compositor, uint64_t embed, PrLayoutNode node,
    PrLayoutScrollFlags hovered, PrLayoutScrollFlags thumbHovered, PrLayoutScrollFlags pressed);

// Returns true if the scrollbars of `node`, of the scene committed for `embed`, show at the clock's time, so that the
// pointer can reach them. Callable from any thread.
bool prLayoutCompositorScrollbarShows(const PrLayoutCompositor* compositor, uint64_t embed, PrLayoutNode node);

// What a compositor has done.
typedef struct PrLayoutCompositorStats {
    uint32_t frames;                // number of frames presented

    // The number of changes to what a frame shows (prLayoutCompositorWantsFrame): the scenes of commits that changed a
    // content that a frame shows, and the removals of such contents.
    uint32_t commits;
    uint32_t removals;

    // The number of the compositor's own scrolls that moved a container of a content that a frame shows.
    uint32_t scrolls;

    uint32_t sampled;               // number of track values that the last frame sampled
    uint32_t scrolled;              // offsets set by the compositor's own scrolls that the last frame showed
} PrLayoutCompositorStats;

// Returns what the compositor has done since it was created.
PrLayoutCompositorStats prLayoutCompositorStats(const PrLayoutCompositor* compositor);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
