// Scrollbars: how a scroll container's scrollbars show in a frame, which of them a point is over, and dragging their
// thumbs.
//
// A scrollbar takes room beside the scrollport, or shows over the content as an overlay: a thin thumb that widens, over
// a track, while the pointer is over it (prLayoutTreeSetScrollbarKind). Either kind may show only while its scroll
// container is active (PrLayoutScrollbarActivity), and then fades out after a pause.
//
// css-overflow-3 - https://drafts.csswg.org/css-overflow-3/#scrollbar-layout
// css-scrollbars-1 - https://drafts.csswg.org/css-scrollbars-1/

#pragma once

#include "pr/base.h"
#include "pr/clock.h"
#include "pr/layout_query.h"
#include "pr/layout_unit.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The tree whose scrollbars these are (pr/layout_tree.h), and a scroll offset that a scene plays (pr/layout_scene.h).
typedef struct PrLayoutTree PrLayoutTree;
typedef struct PrLayoutSceneScroll PrLayoutSceneScroll;

// How a scroll container's scrollbars show in a frame: the node, or kPrLayoutNodeNone for the viewport, how opaque they
// are, the axes whose scrollbar the pointer is over, which an overlay shows wide over its track, the axes whose thumb
// the pointer is over, and the axes whose thumb is held.
typedef struct PrLayoutScrollbarState {
    PrLayoutNode node;
    float opacity;
    PrLayoutScrollFlags hovered;
    PrLayoutScrollFlags thumbHovered;
    PrLayoutScrollFlags pressed;
    uint8_t reserved[1];
} PrLayoutScrollbarState;

// ---------------------------------------------------------------------------------------------------------------------
// Activity

// The activity of a tree's scroll containers, which decides how their scrollbars show (PrLayoutScrollbarState). A
// container whose scroll offset changes between the frames that it notes is active, whatever moved it, and so is one
// whose scrollbar the pointer is over or whose thumb is held. Scrollbars that show only while active show at once, stay
// for kPrLayoutScrollbarLinger seconds after their container was last active, and then fade out over
// kPrLayoutScrollbarFade milliseconds. Its times are on the clock that the caller keeps to.
typedef struct PrLayoutScrollbarActivity PrLayoutScrollbarActivity;

// How long scrollbars that show while active stay after their container was last active, and how long they then take to
// fade out, in milliseconds.
PR_CONSTANT double kPrLayoutScrollbarLinger = 1000;
PR_CONSTANT double kPrLayoutScrollbarFade = 300;

// Creates the activity of a tree's scroll containers, with none active, or destroys it.
PrLayoutScrollbarActivity* prLayoutScrollbarActivityCreate(void);
void prLayoutScrollbarActivityDestroy(PrLayoutScrollbarActivity* activity);

// Sets whether scrollbars show only while their container is active, and otherwise always. They show always until this
// is set.
void prLayoutScrollbarActivitySetWhileActive(PrLayoutScrollbarActivity* activity, bool whileActive);

// Notes the scroll offsets that a frame at `time` plays. A container whose offset differs from the one that the last
// noted frame played becomes active. The first frame that a container plays in does not make it active.
void prLayoutScrollbarActivityNoteScrolls(PrLayoutScrollbarActivity* activity, const PrLayoutSceneScroll* PR_NULLABLE scrolls,
    uint32_t count, PrClockTime time);

// Notes where the pointer is at `time`: over the scrollbars of `node` along `hovered`, and over their thumbs along
// `thumbHovered`, with the thumbs along `pressed` held. kPrLayoutNodeNone with no axes is over no scrollbar. A
// container's state holds until the next call. Returns true if the note changed where the pointer is on the scrollbars,
// and so what a frame shows.
bool prLayoutScrollbarActivityNotePointer(PrLayoutScrollbarActivity* activity, PrLayoutNode node,
    PrLayoutScrollFlags hovered, PrLayoutScrollFlags thumbHovered, PrLayoutScrollFlags pressed, PrClockTime time);

// Returns true if the scrollbars of `node` show at `time`, so that the pointer can reach them.
bool prLayoutScrollbarActivityShows(const PrLayoutScrollbarActivity* activity, PrLayoutNode node, PrClockTime time);

// Writes to `out`, up to `capacity`, the states of the containers that do not show as `*rest` says, at `time`, and
// returns their count. `*rest` receives the opacity of every other container's scrollbars. `*next` receives the time at
// which a state changes next without a new note, as a fade does, or the absent time for none, so that the caller plays
// a frame then.
uint32_t prLayoutScrollbarActivityStates(const PrLayoutScrollbarActivity* activity, PrClockTime time,
    PrLayoutScrollbarState* PR_NULLABLE out, uint32_t capacity, float* rest, PrClockTime* next);

// ---------------------------------------------------------------------------------------------------------------------
// Hit testing and dragging

// A part of a scrollbar.
enum {
    PrLayoutScrollbarPart_None,
    PrLayoutScrollbarPart_Thumb,
    PrLayoutScrollbarPart_TrackBefore,     // the track before the thumb, toward the start of the scroll range
    PrLayoutScrollbarPart_TrackAfter,      // the track after the thumb
    PrLayoutScrollbarPart_Corner,          // the corner between two scrollbars
};
typedef uint8_t PrLayoutScrollbarPart;

// Where a point is on a scroll container's scrollbars, at the tree's last layout and scroll offsets: the scrollbar's
// axis, the part, how a drag of its thumb moves the scroll offset, by `perPx` of the offset for each px along the axis,
// and where the thumb's center is along the axis, in the viewport's coordinates.
typedef struct PrLayoutScrollbarHit {
    PrLayoutScrollFlags axis;
    PrLayoutScrollbarPart part;
    uint8_t reserved[2];
    float perPx;
    float thumbCenter;
} PrLayoutScrollbarHit;

// Writes to `out` where `point`, in the viewport's coordinates, is on the scrollbars of `node`, or of the viewport for
// kPrLayoutNodeNone, and returns true, or returns false if the point is on none of them. An overlay's scrollbar is hit
// across its wide track.
bool prLayoutNodeScrollbarHit(PrLayoutTree* tree, PrLayoutNode node, PrLayoutVec point, PrLayoutScrollbarHit* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
