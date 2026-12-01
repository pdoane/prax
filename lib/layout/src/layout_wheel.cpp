// Sequences of a user's wheels.

#include "pr/layout_wheel.h"

bool prLayoutWheelSequenceNext(PrLayoutWheelSequence* sequence, PrLayoutVec point, double time, PrLayoutWheelPhase phase) {
    bool continues = false;
    if (sequence->started) {
        if (phase == PrLayoutWheelPhase_Continue)
            continues = true;
        else if (phase == PrLayoutWheelPhase_Begin)
            continues = time - sequence->moved <= kPrLayoutWheelSequenceGap;
        else
            continues = time - sequence->time <= kPrLayoutWheelSequenceGap && point == sequence->point;
    }
    double moved = sequence->started ? sequence->moved : -kPrLayoutWheelSequenceGap - 1;
    *sequence = PrLayoutWheelSequence{.started = true, .time = time, .moved = moved, .point = point};
    return continues;
}

void prLayoutWheelSequenceMoved(PrLayoutWheelSequence* sequence) {
    sequence->moved = sequence->time;
}
