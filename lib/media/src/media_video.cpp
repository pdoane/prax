// The video of a resource's first video track, as a texture source that reads its frames from a few decoders, one for
// each position in the track that it plays at.

#include "pr/media_video.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/media_backend.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"

namespace pr_impl {

// The most decoders that a video keeps, and so the most timelines that play it at once without moving a decoder to
// another time.
constexpr uint32_t kMediaVideoPositions = 3;

// How far past the time last asked of a decoder an ask may be, in seconds, and how far before it, for the decoder to go
// on to it. An ask that no decoder is that near takes another decoder, so that a timeline far from the others does not
// move theirs.
constexpr double kMediaVideoAhead = 2;
constexpr double kMediaVideoBehind = 0.5;

// A decoder of the video, at the position that it was last asked for, and the frame that it last showed, whose picture
// the position holds.
struct MediaVideoPosition {
    PrMediaDecoder* PR_NULLABLE decoder;
    uint64_t observer;                  // of the decoder's notifier, or zero
    double asked;
    uint64_t used;                      // the video's count of asks at the last ask of this position
    PrMediaFrame shown;
};

// The video, which its source shares. The video holds a reference to the source, which a destroy of the video releases,
// and the source's release frees the video. `mutex` guards the positions and the reads.
struct MediaVideo {
    const PrTextureSource* source;
    PrMutex mutex;
    PrNotifier* notifier;               // of the source, which it notifies when a decoder decodes
    PrMediaCodec* codec;
    PrGpuDevice* PR_NULLABLE device;    // that the decoders decode on (prMediaDecoderCreate)
    PrMediaDecodeFlags decodes;         // of each decoder: the frames, and where they decode
    PrStringView decoderName;           // what decodes the frames: the last frame's decoder, or the opened one's
    bool sourceEnded;                   // the sources of the frames have ended (prMediaVideoSetSourceEnded)
    const PrBlob* PR_NULLABLE blob;     // the resource, or null for a media source
    RawArray<PrMediaFrameSource> sources;
    PrUVec2 extent;                     // stored
    bool stopped;                       // the video is destroyed, and the positions have no decoders
    MediaVideoPosition positions[kMediaVideoPositions];
    uint64_t uses;
    RawArray<PrTextureRead*> reads;     // of the source's own picture, which wait for the first frame
};

namespace {

// Notifies the source's notifier after a decoder decodes, and completes the reads that wait for the first frame. It is
// the observer of each decoder's notifier, and runs on the decoder's thread.
void decoded(void* PR_NULLABLE context);

// Opens a decoder at the position. Returns false if the codec does not open the resource. Called with the lock held.
bool openPosition(MediaVideo& v, MediaVideoPosition& p) {
    PrMediaInfo info{};
    PrMediaDecoder* decoder = nullptr;
    PrStatus status = PrStatus_NotSupported;
    if (v.blob != nullptr)
        status = prMediaDecoderCreate(v.codec, v.blob, v.decodes, v.device, &decoder, &info);
    else
        status = prMediaDecoderCreateFromFrames(v.codec, v.sources.data, v.sources.count, v.decodes, v.device, &decoder, &info);
    if (status != PrStatus_Ok || !prMediaDecoderHasFrames(decoder)) {
        prMediaDecoderDestroy(decoder);
        return false;
    }
    p.decoder = decoder;
    v.decoderName = info.videoDecoder;
    if (v.blob == nullptr)
        prMediaDecoderSetSourceEnded(decoder, v.sourceEnded);
    if (decoder->notifier != nullptr)
        p.observer = prNotifierObserve(decoder->notifier, decoded, &v);
    return true;
}

// Returns the position that reads the frame at `time`: the one asked for nearest before it, within reach, or else one
// not open yet, or else the one asked for least recently, which moves there. Returns null if no decoder opens. Called
// with the lock held.
MediaVideoPosition* PR_NULLABLE positionAt(MediaVideo& v, double time) {
    MediaVideoPosition* best = nullptr;
    MediaVideoPosition* idle = nullptr;
    double nearest = kPrF64Infinity;
    for (MediaVideoPosition& p : v.positions) {
        if (p.decoder == nullptr) {
            idle = idle != nullptr ? idle : &p;
            continue;
        }
        double ahead = time - p.asked;
        if (ahead >= -kMediaVideoBehind && ahead <= kMediaVideoAhead && prF64Abs(ahead) < nearest) {
            nearest = prF64Abs(ahead);
            best = &p;
        }
    }
    if (best == nullptr && idle != nullptr && openPosition(v, *idle))
        best = idle;
    // Every position is open and none is near: the one asked for least recently moves.
    if (best == nullptr) {
        for (MediaVideoPosition& p : v.positions) {
            if (p.decoder != nullptr && (best == nullptr || p.used < best->used))
                best = &p;
        }
    }
    if (best != nullptr) {
        best->asked = time;
        best->used = ++v.uses;
    }
    return best;
}

// Asks the position for the frame at `time`, which becomes its shown frame. Returns false if it has no frame to show,
// and writes to `*none` whether none will come. Called with the lock held.
bool frameAt(MediaVideo& v, MediaVideoPosition& p, double time, bool* none) {
    PrMediaFrame frame{};
    *none = false;
    if (prMediaDecoderFrame(p.decoder, time, &frame)) {
        prTextureSourceRelease(p.shown.picture);
        p.shown = frame;
        // A decoder may hand the frames to another decoder of the video as it goes.
        if (frame.decoder.size != 0)
            v.decoderName = frame.decoder;
        return true;
    }
    *none = frame.current;
    if (p.shown.picture == nullptr)
        return false;
    // The decoder has no frame of the time yet, as after a seek, and the last frame shows until it does.
    p.shown.current = false;
    p.shown.end = kPrF64Nan;
    return true;
}

// The reads of the source's own picture that a video took to complete, and the picture of the first frame that they
// read, which the video holds a reference to, or null for reads that fail. Reads complete without the video's lock,
// because a read's completion may take its reader's lock, as a texture cache's realization does, while the reader asks
// the video what it shows.
struct VideoReads {
    RawArray<PrTextureRead*> reads;
    const PrTextureSource* PR_NULLABLE picture;
};

// Takes the reads that wait for the first frame, once a position has it, or once none will come. Called with the lock
// held.
void takeReads(MediaVideo& v, VideoReads* out) {
    if (v.reads.count == 0)
        return;
    MediaVideoPosition* p = positionAt(v, 0);
    bool none = false;
    bool shows = p != nullptr && frameAt(v, *p, 0, &none) && p->shown.current;
    if (!shows && !none && p != nullptr)
        return;
    out->reads.append(v.reads.data, v.reads.count);
    v.reads.clear();
    if (shows) {
        prTextureSourceRetain(p->shown.picture);
        out->picture = p->shown.picture;
    }
}

// Writes the first frame, converted to BGRA, to each read that took it, or fails them without a picture. Called without
// the lock.
void completeReads(PrUVec2 extent, VideoReads& taken) {
    for (PrTextureRead* read : taken.reads) {
        if (taken.picture == nullptr) {
            prTextureReadComplete(read, PrStatus_NotSupported);
            continue;
        }
        // The picture's form for a consumer that samples nothing but pixels is BGRA in memory.
        PrTextureNeed need{
            .samples = [](void* PR_NULLABLE, PrGpuFormat, PrUVec2) { return false; },
            .values = PrTextureValues_Encoded,
            .alpha = PrTextureAlpha_Straight,
        };
        const PrTextureSource* answer = nullptr;
        PrStatus status = prTextureSourceAnswer(taken.picture, &need, &answer);
        const PrTextureDesc* desc = answer != nullptr ? prTextureSourceDesc(answer) : nullptr;
        if (desc == nullptr || desc->format != PrGpuFormat_Bgra8 || !(desc->extent == extent)) {
            prTextureSourceRelease(answer);
            prTextureReadComplete(read, status == PrStatus_Ok ? PrStatus_NotSupported : status);
            continue;
        }
        PrTextureReadDesc into = prTextureReadDescAll(desc);
        into.storage = prTextureReadStorage(read);
        into.done = [](void* PR_NULLABLE context, PrTextureRead* inner) {
            PrStatus done = prTextureReadStatus(inner);
            prTextureReadDestroy(inner);
            prTextureReadComplete(static_cast<PrTextureRead*>(context), done);
        };
        into.context = read;
        prTextureReadCreate(answer, &into);
        prTextureSourceRelease(answer);
    }
    prTextureSourceRelease(taken.picture);
    taken.reads.reset();
}

void decoded(void* PR_NULLABLE context) {
    MediaVideo& v = *static_cast<MediaVideo*>(context);
    VideoReads taken{};
    prMutexLock(&v.mutex);
    if (!v.stopped)
        takeReads(v, &taken);
    prMutexUnlock(&v.mutex);
    completeReads(v.extent, taken);
    prNotifierNotify(v.notifier);
}

// Shows the frame at `time` (prMediaVideoSource). Once the video is destroyed, the last frame shows from then on.
void videoShow(void* PR_NULLABLE context, double time, PrTextureShow* out) {
    MediaVideo& v = *static_cast<MediaVideo*>(context);
    prMutexLock(&v.mutex);
    if (v.stopped) {
        // The position that showed nearest the time shows its last frame.
        const MediaVideoPosition* last = nullptr;
        for (const MediaVideoPosition& p : v.positions) {
            if (p.shown.picture != nullptr && (last == nullptr || prF64Abs(p.asked - time) < prF64Abs(last->asked - time)))
                last = &p;
        }
        if (last != nullptr) {
            prTextureSourceRetain(last->shown.picture);
            out->picture = last->shown.picture;
            out->serial = last->shown.serial;
        }
        prMutexUnlock(&v.mutex);
        return;
    }
    MediaVideoPosition* p = positionAt(v, time);
    bool none = false;
    if (p == nullptr || !frameAt(v, *p, time, &none)) {
        // Without a frame yet, the source waits for one, unless none will come.
        out->complete = false;
        out->notifies = !none;
        prMutexUnlock(&v.mutex);
        return;
    }
    const PrMediaFrame& shown = p->shown;
    prTextureSourceRetain(shown.picture);
    out->picture = shown.picture;
    out->serial = shown.serial;
    // A frame that is not the time's, or whose end the decoder does not know, changes when the decoder notifies.
    out->complete = shown.current;
    out->notifies = !shown.current || prF64IsNan(shown.end);
    out->next = shown.current && !prF64IsNan(shown.end) ? shown.end : kPrF64Infinity;
    prMutexUnlock(&v.mutex);
}

// Reads the source's own picture: the first frame, in BGRA, once a decoder has it.
void videoRead(void* PR_NULLABLE context, PrTextureRead* read) {
    MediaVideo& v = *static_cast<MediaVideo*>(context);
    prMutexLock(&v.mutex);
    if (v.stopped) {
        prMutexUnlock(&v.mutex);
        prTextureReadComplete(read, PrStatus_NotSupported);
        return;
    }
    v.reads.push(read);
    VideoReads taken{};
    takeReads(v, &taken);
    prMutexUnlock(&v.mutex);
    completeReads(v.extent, taken);
}

// Frees the positions' decoders, and completes the reads that wait. The observers are removed without the lock, which
// an observer takes.
void stopVideo(MediaVideo& v) {
    VideoReads failed{};
    prMutexLock(&v.mutex);
    v.stopped = true;
    failed.reads.append(v.reads.data, v.reads.count);
    v.reads.reset();
    prMutexUnlock(&v.mutex);
    completeReads(v.extent, failed);
    for (MediaVideoPosition& p : v.positions) {
        if (p.decoder == nullptr)
            continue;
        if (p.observer != 0)
            prNotifierUnobserve(p.decoder->notifier, p.observer);
        prMediaDecoderDestroy(p.decoder);
        p.decoder = nullptr;
        p.observer = 0;
    }
}

void videoRelease(void* PR_NULLABLE context) {
    MediaVideo* v = static_cast<MediaVideo*>(context);
    stopVideo(*v);
    for (MediaVideoPosition& p : v->positions)
        prTextureSourceRelease(p.shown.picture);
    prBlobRelease(v->blob);
    v->sources.reset();
    prNotifierRelease(v->notifier);
    prMutexReset(&v->mutex);
    prMemoryFree(v);
}

// Finishes the video of the track that `info` describes, which has its codec and its resource, with its source and the
// decoder of its first position. Returns false, and frees the video, if the codec decodes no frames of it.
bool videoCreate(MediaVideo* v, const PrMediaInfo* info) {
    bool transposes = (info->videoOrientation & PrTextureOrientationFlag_Transpose) != 0;
    v->extent = transposes ? PrUVec2{info->videoExtent.y, info->videoExtent.x} : info->videoExtent;
    v->notifier = prNotifierCreate();
    prMutexInit(&v->mutex);
    PrTextureSourceDesc desc{
        .texture = prTextureDesc2d(PrGpuFormat_Bgra8, v->extent, PrTextureAlpha_None),
        .read = videoRead,
        .show = videoShow,
        .notifier = v->notifier,
        .release = videoRelease,
        .context = v,
    };
    desc.texture.orientation = info->videoOrientation;
    v->source = prTextureSourceCreate(&desc);
    prMutexLock(&v->mutex);
    bool opened = openPosition(*v, v->positions[0]);
    prMutexUnlock(&v->mutex);
    if (!opened)
        prTextureSourceRelease(v->source);
    return opened;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// The video is the state that it shares with its source.
struct PrMediaVideo : MediaVideo {};

PrMediaVideo* PR_NULLABLE prMediaVideoCreate(PrMediaCodec* codec, const PrBlob* blob, const PrMediaInfo* info,
        PrMediaDecodeFlags decodes, PrGpuDevice* PR_NULLABLE device) {
    if (!info->hasVideo || info->videoExtent.x == 0 || info->videoExtent.y == 0)
        return nullptr;
    PrMediaVideo* v = allocZeroed<PrMediaVideo>();
    v->codec = codec;
    v->device = device;
    v->decodes = PrMediaDecodeFlags(PrMediaDecodeFlag_Frames | (decodes & PrMediaDecodeFlag_PlatformFrames));
    prBlobRetain(blob);
    v->blob = blob;
    return videoCreate(v, info) ? v : nullptr;
}

PrMediaVideo* PR_NULLABLE prMediaVideoCreateFromFrames(PrMediaCodec* codec, const PrMediaFrameSource* sources,
        uint32_t count, const PrMediaInfo* info, PrMediaDecodeFlags decodes, PrGpuDevice* PR_NULLABLE device) {
    if (!info->hasVideo || info->videoExtent.x == 0 || info->videoExtent.y == 0)
        return nullptr;
    PrMediaVideo* v = allocZeroed<PrMediaVideo>();
    v->codec = codec;
    v->device = device;
    v->decodes = PrMediaDecodeFlags(PrMediaDecodeFlag_Frames | (decodes & PrMediaDecodeFlag_PlatformFrames));
    v->sources.append(sources, count);
    return videoCreate(v, info) ? v : nullptr;
}

void prMediaVideoDestroy(PrMediaVideo* PR_NULLABLE video) {
    if (video == nullptr)
        return;
    stopVideo(*video);
    // The source's release frees the video, once no consumer holds the source either.
    prTextureSourceRelease(video->source);
}

void prMediaVideoSetSourceEnded(PrMediaVideo* video, bool ended) {
    prMutexLock(&video->mutex);
    video->sourceEnded = ended;
    if (video->blob == nullptr) {
        for (MediaVideoPosition& p : video->positions) {
            if (p.decoder != nullptr)
                prMediaDecoderSetSourceEnded(p.decoder, ended);
        }
    }
    prMutexUnlock(&video->mutex);
}

PrStringView prMediaVideoDecoder(PrMediaVideo* video) {
    prMutexLock(&video->mutex);
    PrStringView name = video->decoderName;
    prMutexUnlock(&video->mutex);
    return name;
}

const PrTextureSource* prMediaVideoSource(const PrMediaVideo* video) {
    return video->source;
}
