// Sequences of a user's wheels: the wheels of one gesture, which go to what the first of them found.

#pragma once

#include "pr/base.h"
#include "pr/clock.h"
#include "pr/layout_unit.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Where a user's wheel falls in its gesture, as far as the host knows it. A wheel that Continues a gesture, as the rest
// of a trackpad's gesture and its momentum do, keeps the sequence however long it takes. A wheel that Begins a gesture
// keeps the sequence if it comes soon (kPrLayoutWheelSequenceGap) after the last wheel that moved something, as flicks
// in a row or a touch that stops a coast do, and starts a new one otherwise: momentum that a container at its end
// cannot take keeps nothing. A wheel whose gesture is Unknown, as a mouse wheel's, starts a sequence after a pause or
// at another point.
enum {
    PrLayoutWheelPhase_Unknown,
    PrLayoutWheelPhase_Begin,
    PrLayoutWheelPhase_Continue,
};
typedef uint8_t PrLayoutWheelPhase;

// The pause, in milliseconds, after which a wheel that is not in the middle of a gesture starts a new sequence.
PR_CONSTANT double kPrLayoutWheelSequenceGap = 150.0;

// A sequence of a user's wheels, which is one gesture: when and where its last wheel came, and when a wheel last moved
// something (absent until one does), on the clock of the user's input and in the caller's units, once a wheel has come.
// Zero is no sequence.
typedef struct PrLayoutWheelSequence {
    bool started;
    PrClockTime time;
    PrClockTime moved;
    PrLayoutVec point;
} PrLayoutWheelSequence;

// Notes a wheel of `phase` at `point` at `time` in `sequence`. Returns true if it continues the sequence, as
// PrLayoutWheelPhase says, and false if it starts a new one.
bool prLayoutWheelSequenceNext(PrLayoutWheelSequence* sequence, PrLayoutVec point, PrClockTime time, PrLayoutWheelPhase phase);

// Notes that the wheel that `sequence` noted last moved something.
void prLayoutWheelSequenceMoved(PrLayoutWheelSequence* sequence);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
