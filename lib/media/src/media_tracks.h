// The tracks of a movie of the ISO base media file format, as lib/media describes them: by the codecs parameter that
// names each (rfc6381), its configuration record, and the timeline that its edit list puts its samples on. The segments
// that Media Source Extensions append and the movies of whole files are described alike.

#pragma once

#include "pr/isobmff.h"
#include "pr/media_segment.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The descriptions of a movie's tracks, by track of the movie. Their views are of the text and of the movie's bytes.
struct MediaTracks {
    RawArray<char> text;                // the codecs parameters
    RawArray<PrMediaTrackInfo> infos;
    RawArray<double> timeOffsets;       // the seconds by which each track's edit list moves its timestamps
};

// Describes the tracks of `movie`, which must outlive the descriptions.
void mediaTracksDescribe(MediaTracks* tracks, const PrIsobmffMovie* movie);

// Frees the descriptions.
void mediaTracksReset(MediaTracks* tracks);

// The times of a sample on its track's timeline, in seconds, and whether it is a random access point.
struct MediaSampleTimes {
    double presentation;
    double decode;
    double duration;
    bool key;
};

// Returns the times of `sample`, of track `index` of `movie`.
MediaSampleTimes mediaTracksSampleTimes(const MediaTracks* tracks, const PrIsobmffMovie* movie, uint32_t index,
    const PrIsobmffSample& sample);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
