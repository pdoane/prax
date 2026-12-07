#include "pr/media_frames.h"

void prMediaBufferedFrameReset(PrMediaBufferedFrame* frame) {
    prBlobRelease(frame->blob);
    *frame = PrMediaBufferedFrame{};
}
