// Movies read as their bytes arrive: the file's top-level boxes, walked as their headers arrive, the movie box and each
// movie fragment once it has arrived whole, and each track's samples as frames in decode order (iso-14496-12 8.6, 8.8).

#include "pr/media_movie.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/isobmff.h"
#include "pr/memory.h"
#include "pr/mutex.h"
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

// The state of a movie (PrMediaMovie). Everything after `lock` is guarded by it.
struct MediaMovie {
    const PrBlobSource* source;
    PrMutex lock;
    const PrBlob* PR_NULLABLE bytes;    // the bytes that have arrived, from the start
    uint64_t walked;                    // where the next top-level box begins
    bool complete;
    PrStatus status;                    // Truncated until the movie box arrives
    PrIsobmffMovie* PR_NULLABLE movie;
    PrIsobmffFragmentReader* PR_NULLABLE fragments;
    MediaTracks tracks;
    RawArray<MovieTrack> frames;        // by track
};

namespace {

constexpr uint32_t type(const char (&code)[5]) {
    return PR_ISOBMFF_TYPE(code);
}

// Appends the samples of track `index` as its frames.
void addSamples(MediaMovie* m, uint32_t index, const PrIsobmffSample* samples, uint32_t count) {
    MovieTrack& track = m->frames.data[index];
    for (uint32_t i = 0; i < count; ++i) {
        const PrIsobmffSample& sample = samples[i];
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

// Reads a whole movie box's payload, at `at` in the resource. Returns its status.
PrStatus readMovie(MediaMovie* m, uint64_t at, uint64_t size) {
    const PrBlob* payload = prBlobSlice(m->bytes, at, size);
    PrStatus status = prIsobmffMovieCreate(payload, nullptr, &m->movie);
    prBlobRelease(payload);
    if (status != PrStatus_Ok)
        return status;
    mediaTracksDescribe(&m->tracks, m->movie);
    m->fragments = prIsobmffFragmentReaderCreate(m->movie, nullptr);
    uint32_t count = prIsobmffMovieTrackCount(m->movie);
    m->frames.resizeZeroed(count);
    for (uint32_t i = 0; i < count; ++i) {
        const PrIsobmffTrack* track = prIsobmffMovieTrack(m->movie, i);
        addSamples(m, i, track->samples, track->sampleCount);
    }
    return PrStatus_Ok;
}

// Reads a whole moof box, at `box` in the resource, whose payload begins at `payload`.
PrStatus readFragment(MediaMovie* m, uint64_t box, uint64_t payload, uint64_t size) {
    PrByteView bytes = prBlobBytes(m->bytes);
    PrStatus status = prIsobmffFragmentReaderRead(m->fragments, PrByteView{bytes.data + payload, size_t(size)}, box);
    for (uint32_t t = 0; t < prIsobmffFragmentReaderTrackCount(m->fragments) && status == PrStatus_Ok; ++t) {
        const PrIsobmffFragmentTrack* fragment = prIsobmffFragmentReaderTrack(m->fragments, t);
        addSamples(m, fragment->track, fragment->samples, fragment->sampleCount);
    }
    return status;
}

// Reads what has arrived since the last call: the bytes, and the top-level boxes whose headers they hold. The movie box
// and each moof box are read once they are whole. Called with the lock held.
void advance(MediaMovie* m) {
    if (m->complete)
        return;
    PrBlobProgress progress = prBlobSourceProgress(m->source);
    uint64_t have = m->bytes != nullptr ? prBlobBytes(m->bytes).size : 0;
    if (progress.available > have) {
        const PrBlob* bytes = nullptr;
        if (prBlobSourceRead(m->source, PrBlobRange{0, progress.available}, &bytes) == PrStatus_Ok) {
            prBlobRelease(m->bytes);
            m->bytes = bytes;
        }
    }
    PrByteView bytes = m->bytes != nullptr ? prBlobBytes(m->bytes) : PrByteView{};
    bool stopped = false;
    while (!stopped && m->status != PrStatus_InvalidData && m->status != PrStatus_NotSupported &&
            m->walked < bytes.size) {
        PrByteView rest{bytes.data + m->walked, size_t(bytes.size - m->walked)};
        PrIsobmffBoxHeader header{};
        PrStatus read = prIsobmffBoxHeaderRead(rest, &header);
        if (read == PrStatus_Truncated)
            break;
        // A file of the format begins with a box whose type is one of the format's.
        bool first = m->walked == 0;
        if (read != PrStatus_Ok || (first && header.type != type("ftyp") && header.type != type("moov") &&
                header.type != type("styp"))) {
            if (m->movie == nullptr)
                m->status = first ? PrStatus_NotSupported : PrStatus_InvalidData;
            stopped = true;
            break;
        }
        // A box of size zero runs to the resource's end, which is known once every byte has arrived.
        uint64_t size = header.size;
        if (size == 0 && !progress.complete)
            break;
        if (size == 0)
            size = rest.size;
        bool whole = size <= rest.size;
        if (header.type == type("moov") && m->movie == nullptr) {
            if (!whole)
                break;
            m->status = readMovie(m, m->walked + header.headerBytes, size - header.headerBytes);
            stopped = m->status != PrStatus_Ok;
        } else if (header.type == type("moof") && m->movie != nullptr) {
            if (!whole)
                break;
            stopped = readFragment(m, m->walked, m->walked + header.headerBytes, size - header.headerBytes) !=
                PrStatus_Ok;
        }
        // Any other box is passed over once its header has arrived, as the media of an mdat box is read frame by frame.
        m->walked += size;
    }
    if (progress.complete && (stopped || m->walked >= bytes.size || m->status != PrStatus_Truncated)) {
        m->complete = true;
        if (m->status == PrStatus_Truncated)
            m->status = progress.status != PrStatus_Ok ? progress.status : PrStatus_InvalidData;
    }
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

// Returns true if a frame's bytes have arrived.
bool arrived(const MediaMovie* m, const MovieFrame& frame) {
    uint64_t have = m->bytes != nullptr ? prBlobBytes(m->bytes).size : 0;
    return frame.offset <= have && frame.size <= have - frame.offset;
}

} // namespace

} // namespace pr_impl

using namespace pr;
using namespace pr_impl;

// The movie is its state.
struct PrMediaMovie : MediaMovie {};

PrMediaMovie* prMediaMovieCreate(const PrBlobSource* source) {
    PrMediaMovie* m = allocZeroed<PrMediaMovie>();
    prBlobSourceRetain(source);
    m->source = source;
    m->status = PrStatus_Truncated;
    prMutexInit(&m->lock);
    return m;
}

void prMediaMovieDestroy(PrMediaMovie* PR_NULLABLE movie) {
    if (movie == nullptr)
        return;
    for (MovieTrack& track : movie->frames) {
        track.frames.reset();
        track.keys.reset();
    }
    movie->frames.reset();
    mediaTracksReset(&movie->tracks);
    prIsobmffFragmentReaderDestroy(movie->fragments);
    prIsobmffMovieDestroy(movie->movie);
    prBlobRelease(movie->bytes);
    prBlobSourceRelease(movie->source);
    prMutexReset(&movie->lock);
    prMemoryFree(movie);
}

PrStatus prMediaMovieStatus(PrMediaMovie* movie) {
    prMutexLock(&movie->lock);
    advance(movie);
    PrStatus status = movie->status;
    prMutexUnlock(&movie->lock);
    return status;
}

bool prMediaMovieIsComplete(PrMediaMovie* movie) {
    prMutexLock(&movie->lock);
    advance(movie);
    bool complete = movie->complete;
    prMutexUnlock(&movie->lock);
    return complete;
}

double prMediaMovieDuration(PrMediaMovie* movie) {
    prMutexLock(&movie->lock);
    advance(movie);
    double duration = kPrF64Nan;
    if (movie->movie != nullptr) {
        // The duration that the header gives, or else the end of the last frame to present, once every frame is there.
        const PrIsobmffMovieInfo* info = prIsobmffMovieInfo(movie->movie);
        uint64_t units = info->fragmentDuration != 0 ? info->fragmentDuration : info->duration;
        if (units != 0 && info->timescale != 0) {
            duration = double(units) / info->timescale;
        } else if (movie->complete) {
            for (const MovieTrack& track : movie->frames) {
                for (const MovieFrame& frame : track.frames) {
                    double end = frame.presentation + frame.duration;
                    if (prF64IsNan(duration) || end > duration)
                        duration = end;
                }
            }
        }
    }
    prMutexUnlock(&movie->lock);
    return duration;
}

double prMediaMovieBufferedEnd(PrMediaMovie* movie) {
    if (prMediaMovieIsComplete(movie))
        return prMediaMovieDuration(movie);
    prMutexLock(&movie->lock);
    double end = kPrF64Nan;
    if (movie->status == PrStatus_Ok) {
        end = kPrF64Infinity;
        // Each track plays through the frames that arrived before its first that has not, in decode order.
        for (const MovieTrack& track : movie->frames) {
            double through = -kPrF64Infinity;
            for (const MovieFrame& frame : track.frames) {
                if (!arrived(movie, frame))
                    break;
                double frameEnd = frame.presentation + frame.duration;
                through = frameEnd > through ? frameEnd : through;
            }
            if (track.frames.count != 0)
                end = through < end ? through : end;
        }
        if (end == kPrF64Infinity || end == -kPrF64Infinity)
            end = 0;
    }
    prMutexUnlock(&movie->lock);
    return end;
}

uint32_t prMediaMovieTrackCount(PrMediaMovie* movie) {
    prMutexLock(&movie->lock);
    advance(movie);
    uint32_t count = movie->status == PrStatus_Ok ? movie->tracks.infos.count : 0;
    prMutexUnlock(&movie->lock);
    return count;
}

PrMediaTrackInfo prMediaMovieTrack(PrMediaMovie* movie, uint32_t index) {
    // The descriptions change no more once the movie box is read.
    prMutexLock(&movie->lock);
    PrMediaTrackInfo info = movie->tracks.infos.data[index];
    prMutexUnlock(&movie->lock);
    return info;
}

bool prMediaMovieNextFrame(PrMediaMovie* movie, uint32_t index, double decode, double presentation,
        PrMediaBufferedFrame* out) {
    *out = PrMediaBufferedFrame{};
    prMutexLock(&movie->lock);
    advance(movie);
    if (index >= movie->frames.count) {
        prMutexUnlock(&movie->lock);
        return false;
    }
    const MovieTrack& track = movie->frames.data[index];
    uint32_t at = UINT32_MAX;
    if (!prF64IsNan(decode)) {
        // The first frame decoded after `decode`, once its bytes are there.
        uint32_t low = lowerDecode(track, decode);
        while (low < track.frames.count && track.frames.data[low].decode <= decode)
            ++low;
        if (low < track.frames.count && arrived(movie, track.frames.data[low]))
            at = low;
    } else {
        // The last random access point in decode order that presents at or before the time, or else the first that
        // presents after it, among those whose bytes are there.
        uint32_t after = UINT32_MAX;
        for (uint32_t key : track.keys) {
            const MovieFrame& frame = track.frames.data[key];
            if (!arrived(movie, frame))
                continue;
            if (frame.presentation <= presentation + 1e-6)
                at = key;
            else if (after == UINT32_MAX || frame.presentation < track.frames.data[after].presentation)
                after = key;
        }
        if (at == UINT32_MAX)
            at = after;
    }
    if (at != UINT32_MAX) {
        const MovieFrame& frame = track.frames.data[at];
        const PrBlob* bytes = prBlobSlice(movie->bytes, frame.offset, frame.size);
        *out = PrMediaBufferedFrame{
            .presentation = frame.presentation,
            .decode = frame.decode,
            .duration = frame.duration,
            .key = frame.key,
            .bytes = prBlobBytes(bytes),
            .blob = bytes,
        };
    }
    prMutexUnlock(&movie->lock);
    return at != UINT32_MAX;
}

PrMediaFrameSource prMediaMovieFrames(PrMediaMovie* movie) {
    return PrMediaFrameSource{
        .trackCountFn = [](const void* object) {
            return prMediaMovieTrackCount(static_cast<PrMediaMovie*>(const_cast<void*>(object)));
        },
        .trackFn = [](const void* object, uint32_t index) {
            return prMediaMovieTrack(static_cast<PrMediaMovie*>(const_cast<void*>(object)), index);
        },
        .nextFrameFn = [](void* object, uint32_t index, double decode, double presentation, PrMediaBufferedFrame* out) {
            return prMediaMovieNextFrame(static_cast<PrMediaMovie*>(object), index, decode, presentation, out);
        },
        .object = movie,
    };
}
