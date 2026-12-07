// Movies that a resource holds whole: the top-level boxes of the file, read once, and each track's samples as frames in
// decode order (iso-14496-12 8.6, 8.8).

#include "pr/media_movie.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/isobmff.h"
#include "pr/memory.h"
#include "pr/raw_array.h"

#include "media/src/media_tracks.h"

namespace pr_impl {

// A frame of a track: its times, and where its bytes are in the resource.
struct MovieFrame {
    double presentation;
    double decode;
    double duration;
    uint64_t offset;
    uint32_t size;
    bool key;
};

// A track's frames in decode order, and the indices of its random access points among them.
struct MovieTrack {
    RawArray<MovieFrame> frames;
    RawArray<uint32_t> keys;
};

// The state of a movie (PrMediaMovie).
struct MediaMovie {
    PrBlob* resource;
    PrIsobmffMovie* movie;
    MediaTracks tracks;
    RawArray<MovieTrack> frames;        // by track
    double duration;                    // NaN if unknown
};

namespace {

constexpr uint32_t type(const char (&code)[5]) {
    return PR_ISOBMFF_TYPE(code);
}

// Appends the samples of track `index` that lie within the resource as its frames.
void addSamples(MediaMovie* m, uint32_t index, const PrIsobmffSample* samples, uint32_t count) {
    uint64_t size = prBlobBytes(m->resource).size;
    MovieTrack& track = m->frames.data[index];
    for (uint32_t i = 0; i < count; ++i) {
        const PrIsobmffSample& sample = samples[i];
        if (sample.offset > size || sample.size > size - sample.offset)
            continue;
        MediaSampleTimes times = mediaTracksSampleTimes(&m->tracks, m->movie, index, sample);
        if (times.key)
            track.keys.push(track.frames.count);
        track.frames.push(MovieFrame{
            .presentation = times.presentation,
            .decode = times.decode,
            .duration = times.duration,
            .offset = sample.offset,
            .size = sample.size,
            .key = times.key,
        });
    }
}

// Reads the movie's fragments, in the order of their moof boxes.
PrStatus readFragments(MediaMovie* m, PrByteView bytes, const RawArray<uint64_t>& moofs) {
    PrIsobmffFragmentReader* reader = prIsobmffFragmentReaderCreate(m->movie, nullptr);
    PrStatus status = PrStatus_Ok;
    for (uint32_t i = 0; i < moofs.count && status == PrStatus_Ok; ++i) {
        PrIsobmffBox box{};
        PrByteView from{bytes.data + moofs.data[i], size_t(bytes.size - moofs.data[i])};
        if (!prIsobmffBoxFind(from, type("moof"), &box)) {
            status = PrStatus_InvalidData;
            break;
        }
        status = prIsobmffFragmentReaderRead(reader, box.payload, moofs.data[i]);
        for (uint32_t t = 0; t < prIsobmffFragmentReaderTrackCount(reader) && status == PrStatus_Ok; ++t) {
            const PrIsobmffFragmentTrack* fragment = prIsobmffFragmentReaderTrack(reader, t);
            addSamples(m, fragment->track, fragment->samples, fragment->sampleCount);
        }
    }
    prIsobmffFragmentReaderDestroy(reader);
    return status;
}

// Returns the index of the first frame whose decode time is not before `decode`.
uint32_t lowerDecode(const MovieTrack& track, double decode) {
    uint32_t low = 0;
    uint32_t high = track.frames.count;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2;
        if (track.frames.data[mid].decode < decode)
            low = mid + 1;
        else
            high = mid;
    }
    return low;
}

void destroy(MediaMovie* m) {
    for (MovieTrack& track : m->frames) {
        track.frames.reset();
        track.keys.reset();
    }
    m->frames.reset();
    mediaTracksReset(&m->tracks);
    prIsobmffMovieDestroy(m->movie);
    prBlobRelease(m->resource);
    prMemoryFree(m);
}

} // namespace

} // namespace pr_impl

using namespace pr;
using namespace pr_impl;

// The movie is its state.
struct PrMediaMovie : MediaMovie {};

PrStatus prMediaMovieCreate(PrBlob* resource, PrMediaMovie* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrByteView bytes = prBlobBytes(resource);
    // The top-level boxes: the movie box, and the moof boxes of its fragments, in order. A file of the format begins
    // with a box whose type is one of the format's.
    PrIsobmffBoxHeader header{};
    if (prIsobmffBoxHeaderRead(bytes, &header) != PrStatus_Ok ||
            (header.type != type("ftyp") && header.type != type("moov") && header.type != type("styp")))
        return PrStatus_NotSupported;
    uint64_t moovAt = UINT64_MAX;
    uint64_t moovSize = 0;
    RawArray<uint64_t> moofs;
    for (uint64_t at = 0; at < bytes.size;) {
        PrByteView rest{bytes.data + at, size_t(bytes.size - at)};
        if (prIsobmffBoxHeaderRead(rest, &header) != PrStatus_Ok)
            break;
        uint64_t size = header.size != 0 ? header.size : rest.size;
        if (header.type == type("moov") && moovAt == UINT64_MAX && size <= rest.size) {
            moovAt = at + header.headerBytes;
            moovSize = size - header.headerBytes;
        }
        if (header.type == type("moof"))
            moofs.push(at);
        // A box that runs past the end ends the walk, as the last box of a resource cut short does.
        if (size > rest.size)
            break;
        at += size;
    }
    if (moovAt == UINT64_MAX) {
        moofs.reset();
        return PrStatus_InvalidData;
    }

    PrMediaMovie* m = allocZeroed<PrMediaMovie>();
    prBlobRetain(resource);
    m->resource = resource;
    m->duration = kPrF64Nan;
    PrBlob* moov = prBlobSlice(resource, moovAt, moovSize);
    PrStatus status = prIsobmffMovieCreate(moov, nullptr, &m->movie);
    prBlobRelease(moov);
    if (status == PrStatus_Ok) {
        mediaTracksDescribe(&m->tracks, m->movie);
        uint32_t count = prIsobmffMovieTrackCount(m->movie);
        m->frames.resizeZeroed(count);
        for (uint32_t i = 0; i < count; ++i) {
            const PrIsobmffTrack* track = prIsobmffMovieTrack(m->movie, i);
            addSamples(m, i, track->samples, track->sampleCount);
        }
        status = readFragments(m, bytes, moofs);
    }
    moofs.reset();
    if (status != PrStatus_Ok) {
        destroy(m);
        return status;
    }
    // The duration that the header gives, or else the end of the last frame to present.
    const PrIsobmffMovieInfo* info = prIsobmffMovieInfo(m->movie);
    uint64_t duration = info->fragmentDuration != 0 ? info->fragmentDuration : info->duration;
    if (duration != 0 && info->timescale != 0) {
        m->duration = double(duration) / info->timescale;
    } else {
        for (const MovieTrack& track : m->frames) {
            for (const MovieFrame& frame : track.frames) {
                double end = frame.presentation + frame.duration;
                if (prF64IsNan(m->duration) || end > m->duration)
                    m->duration = end;
            }
        }
    }
    *out = m;
    return PrStatus_Ok;
}

void prMediaMovieDestroy(PrMediaMovie* PR_NULLABLE movie) {
    if (movie != nullptr)
        destroy(movie);
}

double prMediaMovieDuration(const PrMediaMovie* movie) {
    return movie->duration;
}

uint32_t prMediaMovieTrackCount(const PrMediaMovie* movie) {
    return movie->tracks.infos.count;
}

PrMediaTrackInfo prMediaMovieTrack(const PrMediaMovie* movie, uint32_t index) {
    return movie->tracks.infos.data[index];
}

bool prMediaMovieNextFrame(const PrMediaMovie* movie, uint32_t index, double decode, double presentation,
        PrMediaBufferedFrame* out) {
    *out = PrMediaBufferedFrame{};
    if (index >= movie->frames.count)
        return false;
    const MovieTrack& track = movie->frames.data[index];
    uint32_t at = UINT32_MAX;
    if (!prF64IsNan(decode)) {
        // The first frame decoded after `decode`.
        uint32_t low = lowerDecode(track, decode);
        while (low < track.frames.count && track.frames.data[low].decode <= decode)
            ++low;
        at = low < track.frames.count ? low : UINT32_MAX;
    } else {
        // The last random access point in decode order that presents at or before the time, or else the first that
        // presents after it.
        uint32_t after = UINT32_MAX;
        for (uint32_t key : track.keys) {
            const MovieFrame& frame = track.frames.data[key];
            if (frame.presentation <= presentation + 1e-6)
                at = key;
            else if (after == UINT32_MAX || frame.presentation < track.frames.data[after].presentation)
                after = key;
        }
        if (at == UINT32_MAX)
            at = after;
    }
    if (at == UINT32_MAX)
        return false;
    const MovieFrame& frame = track.frames.data[at];
    PrBlob* bytes = prBlobSlice(movie->resource, frame.offset, frame.size);
    *out = PrMediaBufferedFrame{
        .presentation = frame.presentation,
        .decode = frame.decode,
        .duration = frame.duration,
        .key = frame.key,
        .bytes = prBlobBytes(bytes),
        .blob = bytes,
    };
    return true;
}

PrMediaFrameSource prMediaMovieFrames(PrMediaMovie* movie) {
    return PrMediaFrameSource{
        .trackCountFn = [](const void* object) {
            return prMediaMovieTrackCount(static_cast<const PrMediaMovie*>(object));
        },
        .trackFn = [](const void* object, uint32_t index) {
            return prMediaMovieTrack(static_cast<const PrMediaMovie*>(object), index);
        },
        .nextFrameFn = [](void* object, uint32_t index, double decode, double presentation, PrMediaBufferedFrame* out) {
            return prMediaMovieNextFrame(static_cast<const PrMediaMovie*>(object), index, decode, presentation, out);
        },
        .object = movie,
    };
}
