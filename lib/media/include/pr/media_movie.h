// Movies of the ISO base media file format, such as MP4 files: their tracks, which they describe as an initialization
// segment does, and the tracks' coded frames, which decoders read as they read a media source's (prMediaMovieFrames).
// The samples of a movie's sample tables and of its movie fragments are its frames alike.
//
// A movie reads its resource as the bytes arrive, as a progressive download plays: it has its tracks once the movie box
// has arrived, and each frame once the frame's bytes have. A file whose movie box comes after its media plays only once
// it has arrived whole. Each call reads what arrived since the last, so a reader that asks again finds what arrived.
// Its frames' bytes are slices of the resource. Any thread may call a movie.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/media_frames.h"
#include "pr/media_segment.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A movie of a resource, whose bytes may still be arriving.
typedef struct PrMediaMovie PrMediaMovie;

// Opens the movie of the resource that `source` gives, which the movie retains.
PrMediaMovie* prMediaMovieCreate(const PrBlobSource* source);

// Frees the movie, whose frames that readers hold stay valid.
void prMediaMovieDestroy(PrMediaMovie* PR_NULLABLE movie);

// Returns Ok once the movie has its tracks, and Truncated while its movie box has not arrived. Returns NotSupported if
// the resource is not of the ISO base media file format, InvalidData if it breaks the format or ends without a movie
// box, and the status of bytes that failed before the movie box arrived.
PrStatus prMediaMovieStatus(PrMediaMovie* movie);

// Returns true once the resource's bytes have all arrived, or failed, and the movie has read them, so that no more of
// its frames arrive.
bool prMediaMovieIsComplete(PrMediaMovie* movie);

// Returns the movie's duration in seconds, as its header gives it or else as its frames end once they have arrived, or
// NaN if neither does yet.
double prMediaMovieDuration(PrMediaMovie* movie);

// Returns the time up to which the frames of every track have arrived, from each track's first frame, in seconds: the
// time that a player can play to before it waits for more of the resource. Returns the movie's duration once every byte
// has arrived, and NaN before its tracks are known.
double prMediaMovieBufferedEnd(PrMediaMovie* movie);

// The movie's tracks, in the order of its trak boxes: none until its status is Ok. Their views are valid while the
// movie lives.
uint32_t prMediaMovieTrackCount(PrMediaMovie* movie);
PrMediaTrackInfo prMediaMovieTrack(PrMediaMovie* movie, uint32_t index);

// Writes to `out` the frame of track `index` that a decoder takes next, as PrMediaFrameSource::nextFrameFn does, among
// the frames whose bytes have arrived.
bool prMediaMovieNextFrame(PrMediaMovie* movie, uint32_t index, double decode, double presentation,
    PrMediaBufferedFrame* out);

// Returns the movie as the tracks of frames that a decoder reads. The movie must outlive it.
PrMediaFrameSource prMediaMovieFrames(PrMediaMovie* movie);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
