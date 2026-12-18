// Sequences of a user's wheels.

#include "pr/layout_wheel.h"

bool prLayoutWheelSequenceNext(PrLayoutWheelSequence* sequence, PrLayoutVec point, PrClockTime time, PrLayoutWheelPhase phase) {
    bool continues = false;
    if (sequence->started) {
        if (phase == PrLayoutWheelPhase_Continue)
            continues = true;
        else if (phase == PrLayoutWheelPhase_Begin)
            continues = !prClockTimeIsNone(sequence->moved) && time - sequence->moved <= kPrLayoutWheelSequenceGap;
        else
            continues = time - sequence->time <= kPrLayoutWheelSequenceGap && point == sequence->point;
    }
    PrClockTime moved = sequence->started ? sequence->moved : prClockTimeNone();
    *sequence = PrLayoutWheelSequence{.started = true, .time = time, .moved = moved, .point = point};
    return continues;
}

void prLayoutWheelSequenceMoved(PrLayoutWheelSequence* sequence) {
    sequence->moved = sequence->time;
}
