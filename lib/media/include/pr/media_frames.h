// Coded frames as decoders read them: a frame that holds its bytes, and the tracks of frames that a decoder reads,
// which a media source's buffers hold as they are appended (prMediaSourceBufferFrames) and a movie holds whole
// (prMediaMovieFrames).

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/byte_view.h"
#include "pr/media_segment.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A coded frame, as a reader receives it. The reader holds a reference to the blob of its bytes, which stay valid until
// it resets the frame with prMediaBufferedFrameReset, whatever happens to their source in the meantime.
typedef struct PrMediaBufferedFrame {
    double presentation;                // in seconds, as every time of a frame
    double decode;
    double duration;
    bool key;                           // a random access point, which decodes without the frames before it
    PrByteView bytes;
    const PrBlob* PR_NULLABLE blob;           // that holds the bytes
} PrMediaBufferedFrame;

// Frees the frame's reference to its bytes, and zeroes the frame. Any thread may call this.
void prMediaBufferedFrameReset(PrMediaBufferedFrame* frame);

// The tracks of coded frames that a decoder reads, by index: what each track is, and its frames in decode order. Any
// thread may call the functions, with `object`.
//
// `nextFrameFn` writes to `out` the frame of track `index` that a decoder takes next after the frame at `decode`, in
// decode order: the first frame whose decode timestamp is later. With a `decode` of NaN, it writes the random access
// point at or before `presentation` that starts decoding there, or the first after it if none is at or before it, as
// for a time before a track's first frame. It returns false if no such frame is there, and then zeroes `out`. The
// caller resets a frame that it receives.
typedef struct PrMediaFrameSource {
    uint32_t (*trackCountFn)(const void* object);
    PrMediaTrackInfo (*trackFn)(const void* object, uint32_t index);
    bool (*nextFrameFn)(void* object, uint32_t index, double decode, double presentation, PrMediaBufferedFrame* out);
    void* object;
} PrMediaFrameSource;

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
