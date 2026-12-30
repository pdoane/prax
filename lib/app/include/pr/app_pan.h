// Pans: a finger's drag as the scrolls of a trackpad.
//
// A window's touches arrive as pointer events, and only what is under a finger knows whether its drag moves a control
// or scrolls the content. So each library that scrolls content for a user, as lib/ui and lib/html do, gives its touches
// to a pan, with the ways that the content under them may scroll. Once a finger has moved past the slop, mostly in one
// of those ways, the pan takes the touches: the library cancels what they pressed, and scrolls by the Scroll events
// that the pan writes instead. They have a trackpad's phases (PrAppScrollPhase): Begin, a Change for each move, End as
// the last finger lifts, and, if it lifted in motion, Momentum as the content coasts, and End.
//
// A drag that sets out another way stays the content's until every finger has lifted. Several fingers pan together, by
// the mean of their moves. A touch on coasting content stops it, and presses nothing.
//
// Mice, pens and trackpads are not a pan's. A pen draws and selects, as a mouse does.

#pragma once

#include "pr/app_event.h"
#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The ways that a pan may set out, as scrolls: a finger that moves up scrolls the content down. Once it has, a pan goes
// both ways along its axis. One that sets out along an axis keeps to it until the finger turns along the other, if it
// may pan there.
enum {
    PrAppPanFlag_Left = 1u << 0,
    PrAppPanFlag_Right = 1u << 1,
    PrAppPanFlag_Up = 1u << 2,
    PrAppPanFlag_Down = 1u << 3,
    PrAppPanFlag_X = PrAppPanFlag_Left | PrAppPanFlag_Right,
    PrAppPanFlag_Y = PrAppPanFlag_Up | PrAppPanFlag_Down,
    PrAppPanFlag_Any = PrAppPanFlag_X | PrAppPanFlag_Y,
};
typedef uint8_t PrAppPanFlags;

// How a pan coasts.
enum {
    PrAppPanCoast_Exponential,  // the speed falls by the same share each millisecond, as UIScrollView's does
    PrAppPanCoast_Spline,       // the distance and the time grow with the speed, as Android's OverScroller's do
};
typedef uint8_t PrAppPanCoast;

// How a pan feels. `slop` is the distance in logical pixels that a finger moves before it pans. A finger that lifts at
// less than `minSpeed` does not coast, and one that lifts faster than `maxSpeed` coasts from that. The speeds are in
// logical pixels per second.
typedef struct PrAppPanOptions {
    float slop;
    float minSpeed;
    float maxSpeed;
    PrAppPanCoast coast;
} PrAppPanOptions;

// Returns the options that feel like the system that the program runs on: UIKit's on Apple's systems, and Android's on
// the others.
PrAppPanOptions prAppPanOptionsDefault(void);

// The touches of a window or of a part of it, and the pan that they make.
typedef struct PrAppPan PrAppPan;

// Creates a pan, or destroys one.
PrAppPan* prAppPanCreate(const PrAppPanOptions* options);
void prAppPanDestroy(PrAppPan* PR_NULLABLE pan);

// Whose an event is, once the pan has seen it.
enum {
    PrAppPanResult_Content, // the content has the event, as if there were no pan
    PrAppPanResult_Begin,   // the pan takes every touch that is down from the content, and `scroll` begins
    PrAppPanResult_Scroll,  // the pan has the event, and `scroll` goes on or ends
    PrAppPanResult_Taken,   // the pan has the event, and scrolls nothing
};
typedef uint8_t PrAppPanResult;

// Notes a pointer event of the window, and returns whose it is. `flags` are the ways that the content under a
// PointerDown may pan, and no other event reads them. Fingers pan together the ways that the content under each may.
// For Begin and Scroll, writes the Scroll event to `scroll`, at the point where the first finger went down, so that all
// of a pan scrolls what is there. An event that is not a touch's is the content's.
PrAppPanResult prAppPanEvent(PrAppPan* pan, const PrAppEvent* event, PrAppPanFlags flags, PrAppEvent* scroll);

// Gives the touches that are down back to the content, which keeps them until every one has lifted: after a Begin whose
// drag the content turns out to want. Stops a coast.
void prAppPanReject(PrAppPan* pan);

// Returns true while the content coasts. The caller then makes a frame, and scrolls by prAppPanCoast in each.
bool prAppPanCoasts(const PrAppPan* pan);

// Writes the scroll of the coast since the last, at `time`, to `scroll`: Momentum, or End once the content rests.
// Returns false if it does not coast.
bool prAppPanCoast(PrAppPan* pan, PrClockTime time, PrAppEvent* scroll);

// Stops the coast where it is, as at the end of the content.
void prAppPanStop(PrAppPan* pan);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
