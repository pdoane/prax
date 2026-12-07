// Movies of the ISO base media file format that a resource holds whole, such as MP4 files: their tracks, which they
// describe as an initialization segment does, and the tracks' coded frames, which decoders read as they read a media
// source's (prMediaMovieFrames). The samples of a movie's sample tables and of its movie fragments are its frames
// alike.
//
// A movie retains its resource, and its frames' bytes are slices of it. Once created, it changes no more, so any thread
// may read it.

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

// A movie read whole from a resource.
typedef struct PrMediaMovie PrMediaMovie;

// Reads the movie that `resource` holds. Returns NotSupported if the resource is not of the ISO base media file format,
// and InvalidData if it breaks the format or has no movie box. A resource that ends before some of its samples, as one
// cut short does, has the samples before its end. `*out` is the movie if the status is Ok, and null otherwise.
PrStatus prMediaMovieCreate(PrBlob* resource, PrMediaMovie* PR_NULLABLE* PR_NONNULL out);

// Frees the movie, whose frames that readers hold stay valid.
void prMediaMovieDestroy(PrMediaMovie* PR_NULLABLE movie);

// Returns the movie's duration in seconds, as its header gives it or else as its frames end, or NaN if neither does.
double prMediaMovieDuration(const PrMediaMovie* movie);

// The movie's tracks, in the order of its trak boxes. Their views are valid while the movie lives.
uint32_t prMediaMovieTrackCount(const PrMediaMovie* movie);
PrMediaTrackInfo prMediaMovieTrack(const PrMediaMovie* movie, uint32_t index);

// Writes to `out` the frame of track `index` that a decoder takes next, as PrMediaFrameSource::nextFrameFn does.
bool prMediaMovieNextFrame(const PrMediaMovie* movie, uint32_t index, double decode, double presentation,
    PrMediaBufferedFrame* out);

// Returns the movie as the tracks of frames that a decoder reads. The movie must outlive it.
PrMediaFrameSource prMediaMovieFrames(PrMediaMovie* movie);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
