// The decoder of a media source: it reads the coded frames of track buffers as they arrive, and decodes them with a
// codec's sample decoders.
//
// A video thread decodes frames in decode order from the random access point before the time last asked for, and keeps
// a few decoded frames past that time, in presentation order. An audio thread decodes into the queue that an output
// reads. Neither thread waits for data that is not buffered yet: each looks again a little later, so that frames that
// script appends meanwhile are decoded. A build without threads decodes the video on the thread that asks for a frame,
// as far as the frames buffered then allow, and has no audio.
//
// The video decodes on the first route that decodes it: the device's own video API, and then the codec's decoder of
// samples. A decoder that cannot go on, as at a sequence that its hardware does not decode, is replaced by the first
// route that decodes from there, which starts again at the random access point of the frame that failed and keeps the
// images decoded before it.

#include "media/src/media_frames_decoder.h"

#include "pr/alloc.h"
#include "pr/atomic.h"
#include "pr/float.h"
#include "pr/media_audio.h"
#include "pr/media_backend.h"
#include "pr/media_gpu_video.h"
#include "pr/media_movie.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/thread.h"

namespace pr_impl {

namespace {

// The frames that the video thread keeps decoded past the time last asked for.
constexpr uint32_t kFramesAhead = 6;

// How far past the last decoded frame a request may be before the video thread jumps to it rather than decoding toward
// it, in seconds.
constexpr double kJumpAhead = 1;

// How long a thread that has nothing to decode waits before it looks for new frames again, in milliseconds.
constexpr double kPollMilliseconds = 10;

// A decoded frame of video: the picture that the codec made of it, which the decoder holds a reference to, and what
// decoded it.
struct SourceImage {
    const PrTextureSource* picture;
    double presentation;
    uint64_t serial;
    PrStringView decoder;
};

// The routes that decode video, in the order that they are tried.
enum {
    VideoRoute_Gpu,                     // the device's own video API (prMediaSampleDecoderCreateGpu)
    VideoRoute_Codec,                   // the codec's decoder of samples
    VideoRoute_Count,
};
typedef uint32_t VideoRoute;

// Collects the images that a frame decodes to, for the video's decoding to keep.
struct ImageSink {
    RawArray<SourceImage> images;
};

// The state of the video's decoding from one step to the next: the images of the frame that it decoded last, and
// whether the decoder may hold back pictures of the frames that it was given, which it gives once the track ends.
struct VideoWork {
    ImageSink sink;
    bool holding;
};

struct SourceDecoder : PrMediaDecoder {
    PrMediaCodec* backend;

    // The video track and its decoding thread, which `mutex` and `wake` coordinate with the decoder's user.
    PrMediaFrameSource videoSource;
    bool hasVideo;
    uint32_t videoTrack;
    PrMediaSampleDecoder* PR_NULLABLE video;
    PrGpuDevice* PR_NULLABLE device;    // that the video decodes on
    bool platform;                      // the video decodes with the codec's decoders alone
    VideoRoute route;                   // of `video`
    double failedAt;                    // the decode timestamp of the last frame that a decoder could not go on from
    VideoWork work;
    bool threaded;                      // the video decodes on its own thread, `videoThread`
    PrThread videoThread;
    PrMutex mutex;
    PrCondition wake;

    // Guarded by `mutex`.
    RawArray<SourceImage> images;   // in presentation order
    double wanted;                  // the time last asked for
    double jumpTo;                  // a time to restart decoding at, or NaN
    double lastDecode;              // the decode timestamp of the last frame decoded, or NaN before the first
    double through;                 // the latest presentation decoded since the last jump, or -infinity
    bool drained;                   // the sources have ended, and every frame of the track is decoded
    double runStart;                // the time that the decoding since the last jump started at, or NaN
    double runEarliest;             // the earliest presentation decoded since the last jump, or infinity
    double resumeAt;                // a presentation whose random access point a new decoder starts at, or NaN
    bool stopping;
    bool waiting;                   // the last frame returned was not current or had no known end, or none was
    uint64_t serials;

    // The audio track, and its thread once the audio starts.
    PrMediaFrameSource audioSource;
    bool hasAudio;
    uint32_t audioTrack;
    PrMediaSampleDecoder* PR_NULLABLE audio;
    PrMediaAudioQueue* PR_NULLABLE queue;
    PrThread audioThread;
    bool audioStarted;
    Atomic<bool> sourceEnded;

    // The movie that the decoder reads and frees, if it owns one (mediaFramesDecoderOwn).
    PrMediaMovie* PR_NULLABLE movie;
};

void releaseImages(SourceDecoder* d) {
    for (uint32_t i = 0; i < d->images.count; ++i)
        prTextureSourceRelease(d->images.data[i].picture);
    d->images.clear();
}

void receivePicture(void* PR_NULLABLE context, const PrTextureSource* picture, double presentation) {
    ImageSink* sink = static_cast<ImageSink*>(context);
    sink->images.push(SourceImage{picture, presentation, 0});
}

// Inserts the image in presentation order, replacing one of the same time.
void keepImage(SourceDecoder* d, SourceImage image) {
    uint32_t at = d->images.count;
    while (at != 0 && d->images.data[at - 1].presentation > image.presentation)
        --at;
    if (at != 0 && d->images.data[at - 1].presentation == image.presentation) {
        prTextureSourceRelease(d->images.data[at - 1].picture);
        d->images.data[at - 1] = image;
        return;
    }
    d->images.insert(at, image);
}

// Makes the video's decoder with the first route from `first` on that decodes the track, and returns it, or null if
// none does. Called by one thread at a time, without the mutex held.
PrMediaSampleDecoder* PR_NULLABLE createVideo(SourceDecoder* d, uint32_t first) {
    PrMediaTrackInfo track = d->videoSource.trackFn(d->videoSource.object, d->videoTrack);
    for (uint32_t route = first; route < VideoRoute_Count; ++route) {
        PrMediaSampleDecoder* video = nullptr;
        PrStatus status = PrStatus_NotSupported;
        if (route == VideoRoute_Gpu && d->device != nullptr && !d->platform)
            status = prMediaSampleDecoderCreateGpu(&track, d->device, &video);
        if (route == VideoRoute_Codec && d->backend->sampleDecoderCreateFn != nullptr)
            status = d->backend->sampleDecoderCreateFn(d->backend, &track, 0, 0, d->device, &video);
        if (status == PrStatus_Ok) {
            d->route = route;
            return video;
        }
    }
    return nullptr;
}

// Replaces the video's decoder, which cannot go on from `frame`. A decoder that fails at a frame past the last failure
// gives way to the first route, which may decode what the failure was about, as a device's video API decodes a new
// sequence. One that fails again without getting past it gives way to the routes after its own. Called without the
// mutex held.
void replaceVideo(SourceDecoder* d, const PrMediaBufferedFrame& frame) {
    uint32_t first = frame.decode > d->failedAt ? VideoRoute_Gpu : d->route + 1;
    d->failedAt = frame.decode > d->failedAt ? frame.decode : d->failedAt;
    d->video->destroyFn(d->video);
    d->video = createVideo(d, first);
}

// What a step of the video's decoding leaves to do.
enum {
    VideoStep_More,                     // more steps decode more
    VideoStep_Wait,                     // nothing decodes until the decoder's user asks for another time
    VideoStep_Poll,                     // nothing decodes until more frames arrive
    VideoStep_Stop,                     // the decoder is stopping
};
typedef uint32_t VideoStep;

// Takes one step of the video's decoding: a jump, or the decode of a frame. Called with the mutex held, which it lets
// go of while it decodes.
VideoStep stepVideo(SourceDecoder* d) {
    ImageSink& sink = d->work.sink;
    bool& holding = d->work.holding;
    PrMediaSampleSink handlers{.picture = receivePicture, .context = &sink};
    if (d->stopping)
        return VideoStep_Stop;
    double start = d->wanted;
    if (!prF64IsNan(d->jumpTo)) {
        start = d->jumpTo;
        d->jumpTo = kPrF64Nan;
        d->resumeAt = kPrF64Nan;
        releaseImages(d);
        d->lastDecode = kPrF64Nan;
        d->through = -kPrF64Infinity;
        d->drained = false;
        d->runStart = kPrF64Nan;
        d->runEarliest = kPrF64Infinity;
        prMutexUnlock(&d->mutex);
        // After a jump, a video that no route could go on with tries again from the first route.
        holding = false;
        if (d->video != nullptr) {
            d->video->flushFn(d->video);
        } else {
            d->failedAt = -kPrF64Infinity;
            d->video = createVideo(d, VideoRoute_Gpu);
        }
        prMutexLock(&d->mutex);
    } else if (!prF64IsNan(d->resumeAt)) {
        start = d->resumeAt;
        d->resumeAt = kPrF64Nan;
    }
    // Without a decoder, nothing more decodes until a jump, so the images decoded show to the end.
    if (d->video == nullptr) {
        if (!d->drained) {
            d->drained = true;
            bool waiting = d->waiting;
            d->waiting = false;
            prMutexUnlock(&d->mutex);
            if (waiting)
                prNotifierNotify(d->notifier);
            prMutexLock(&d->mutex);
            return VideoStep_More;
        }
        return VideoStep_Wait;
    }
    uint32_t ahead = 0;
    for (uint32_t i = 0; i < d->images.count; ++i)
        ahead += d->images.data[i].presentation > d->wanted ? 1 : 0;
    if (ahead >= kFramesAhead)
        return VideoStep_Wait;
    double lastDecode = d->lastDecode;
    prMutexUnlock(&d->mutex);
    PrMediaBufferedFrame frame{};
    bool found = d->videoSource.nextFrameFn(d->videoSource.object, d->videoTrack, lastDecode, start, &frame);
    PrStatus status = PrStatus_Ok;
    PrStringView decoder = d->video->name;
    bool drainedVideo = false;          // the decoder gave the pictures that it held back
    if (found) {
        // A frame after a gap in decode order starts again at a random access point.
        if (!prF64IsNan(lastDecode) && !frame.key && frame.decode > lastDecode + kJumpAhead)
            d->video->flushFn(d->video);
        status = d->video->decodeFn(d->video, &frame, &handlers);
        holding = true;
        // A frame that does not decode is passed over, as a decoder conceals a damaged frame. A decoder that cannot go
        // on is replaced, and the new one starts again at the frame's random access point.
        if (status != PrStatus_Ok && status != PrStatus_InvalidData) {
            replaceVideo(d, frame);
            holding = false;
        }
    } else if (holding && d->sourceEnded.load() && d->video->drainFn != nullptr) {
        d->video->drainFn(d->video, &handlers);
        holding = false;
        drainedVideo = true;
    }
    bool replaced = status != PrStatus_Ok && status != PrStatus_InvalidData;
    prMutexLock(&d->mutex);
    bool jumped = !prF64IsNan(d->jumpTo);
    bool kept = false;
    for (uint32_t i = 0; i < sink.images.count; ++i) {
        if (jumped) {
            prTextureSourceRelease(sink.images.data[i].picture);
            continue;
        }
        kept = true;
        SourceImage image = sink.images.data[i];
        image.serial = ++d->serials;
        image.decoder = decoder;
        d->through = image.presentation > d->through ? image.presentation : d->through;
        d->runEarliest = image.presentation < d->runEarliest ? image.presentation : d->runEarliest;
        keepImage(d, image);
    }
    sink.images.clear();
    if (found && !jumped && prF64IsNan(d->runStart))
        d->runStart = start;
    if (found && !jumped && !replaced)
        d->lastDecode = frame.decode;
    // The new decoder reads from the random access point of the frame that the decoder before it failed at.
    if (found && !jumped && replaced) {
        d->lastDecode = kPrF64Nan;
        d->resumeAt = frame.presentation;
    }
    // Once the sources end without another frame, every image's end is known.
    bool drained = !found && !jumped && d->sourceEnded.load();
    if (drained != d->drained) {
        d->drained = drained;
        kept = kept || drained;
    }
    prMediaBufferedFrameReset(&frame);
    // Only the last image at or before the time asked for can show until the time moves.
    while (d->images.count >= 2 && d->images.data[1].presentation <= d->wanted) {
        prTextureSourceRelease(d->images.data[0].picture);
        d->images.erase(0, 1);
    }
    // A user that waits for a frame asks again once one is decoded.
    if (kept && d->waiting) {
        d->waiting = false;
        prMutexUnlock(&d->mutex);
        prNotifierNotify(d->notifier);
        prMutexLock(&d->mutex);
    }
    // A frame that was not there leaves the decoding to look again once more may have arrived.
    return found || drainedVideo || jumped ? VideoStep_More : VideoStep_Poll;
}

// Decodes the video on its own thread, which waits while nothing decodes.
void decodeVideo(SourceDecoder* d) {
    prMutexLock(&d->mutex);
    for (;;) {
        VideoStep step = stepVideo(d);
        if (step == VideoStep_Stop)
            break;
        if (step == VideoStep_Wait) {
            prConditionWait(&d->wake, &d->mutex);
        } else if (step == VideoStep_Poll) {
            prMutexUnlock(&d->mutex);
            prThreadSleep(kPollMilliseconds);
            prMutexLock(&d->mutex);
        }
    }
    prMutexUnlock(&d->mutex);
}

// Collects the samples that a frame decodes to, for the audio thread to write to its queue.
struct SampleSink {
    RawArray<float> samples;
    uint32_t channels;
    double time;                    // where the first sample lies, once `timed`
    bool timed;
};

void receiveSamples(void* PR_NULLABLE context, const float* samples, uint32_t frames, double time) {
    SampleSink* sink = static_cast<SampleSink*>(context);
    if (!sink->timed) {
        sink->time = time;
        sink->timed = true;
    }
    if (frames != 0)
        sink->samples.append(samples, frames * sink->channels);
}

void decodeAudio(SourceDecoder* d) {
    PrMediaAudioQueue* queue = d->queue;
    uint32_t channels = prMediaAudioQueueChannels(queue);
    SampleSink sink{};
    sink.channels = channels;
    PrMediaSampleSink handlers{.samples = receiveSamples, .context = &sink};
    while (!prMediaAudioQueueIsStopping(queue)) {
        PrMediaAudioSeek request = prMediaAudioQueueRequest(queue);
        uint32_t seek = request.id;
        double seconds = request.seconds;
        d->audio->flushFn(d->audio);
        double lastDecode = kPrF64Nan;
        bool begun = false;
        bool finished = false;
        while (!prMediaAudioQueueIsInterrupted(queue, seek)) {
            PrMediaBufferedFrame frame{};
            if (!d->audioSource.nextFrameFn(d->audioSource.object, d->audioTrack, lastDecode, seconds, &frame)) {
                // The audio ends where the buffered audio does once the source has ended. Until then, more may come.
                if (d->sourceEnded.load()) {
                    finished = true;
                    break;
                }
                prThreadSleep(kPollMilliseconds);
                continue;
            }
            lastDecode = frame.decode;
            sink.samples.clear();
            sink.timed = false;
            d->audio->decodeFn(d->audio, &frame, &handlers);
            prMediaBufferedFrameReset(&frame);
            uint32_t frames = sink.samples.count / channels;
            if (frames == 0 || !sink.timed)
                continue;
            // A frame that starts before the time asked for is trimmed to it.
            uint32_t skip = 0;
            if (sink.time < seconds) {
                double extra = (seconds - sink.time) * prMediaAudioQueueSampleRate(queue);
                skip = extra >= frames ? frames : uint32_t(extra);
            }
            if (skip == frames)
                continue;
            if (!begun) {
                prMediaAudioQueueBegin(queue, seek, sink.time + double(skip) / prMediaAudioQueueSampleRate(queue));
                begun = true;
            }
            if (!prMediaAudioQueueWrite(queue, seek, sink.samples.data + size_t(skip) * channels, frames - skip))
                break;
        }
        if (!begun)
            prMediaAudioQueueBegin(queue, seek, seconds);
        if (finished)
            prMediaAudioQueueFinish(queue, seek);
    }
    sink.samples.reset();
}

void decoderDestroy(PrMediaDecoder* decoder) {
    SourceDecoder* d = static_cast<SourceDecoder*>(decoder);
    if (d->audioStarted) {
        prMediaAudioQueueStop(d->queue);
        prThreadJoin(&d->audioThread);
        prMediaAudioQueueDestroy(d->queue);
    }
    if (d->threaded) {
        prMutexLock(&d->mutex);
        d->stopping = true;
        prConditionSignal(&d->wake);
        prMutexUnlock(&d->mutex);
        prThreadJoin(&d->videoThread);
    }
    for (uint32_t i = 0; i < d->work.sink.images.count; ++i)
        prTextureSourceRelease(d->work.sink.images.data[i].picture);
    d->work.sink.images.reset();
    releaseImages(d);
    d->images.reset();
    prNotifierRelease(d->notifier);
    if (d->video != nullptr)
        d->video->destroyFn(d->video);
    if (d->audio != nullptr)
        d->audio->destroyFn(d->audio);
    prConditionReset(&d->wake);
    prMutexReset(&d->mutex);
    prMediaMovieDestroy(d->movie);
    prMemoryFree(d);
}

bool decoderFrame(PrMediaDecoder* decoder, double seconds, PrMediaFrame* out) {
    SourceDecoder* d = static_cast<SourceDecoder*>(decoder);
    prMutexLock(&d->mutex);
    d->wanted = seconds;
    // A time well before the earliest image kept, or far past the last decoded, restarts decoding there. So does a time
    // before the earliest image kept that an image dropped since covered, or that the decoding started after: the
    // images before it are decoded again.
    bool before = d->images.count != 0 && seconds < d->images.data[0].presentation - kJumpAhead;
    if (d->images.count != 0 && seconds < d->images.data[0].presentation - 1e-6) {
        bool dropped = d->images.data[0].presentation > d->runEarliest + 1e-6;
        bool earlier = !prF64IsNan(d->runStart) && seconds < d->runStart - 1e-6;
        before = before || dropped || earlier;
    }
    // A jump ahead helps only if a random access point after the last image decoded has arrived, which the decoding
    // starts again at. Until one has, as while a resource arrives slower than it plays, the decoding goes on from where
    // it is, and shows the latest image as each frame arrives.
    bool past = seconds > d->through + kJumpAhead && !prF64IsNan(d->lastDecode) && prF64IsNan(d->jumpTo);
    if (past) {
        double through = d->through;
        prMutexUnlock(&d->mutex);
        PrMediaBufferedFrame key{};
        bool found = d->videoSource.nextFrameFn(d->videoSource.object, d->videoTrack, kPrF64Nan, seconds, &key);
        past = found && key.presentation > through + 1e-6;
        prMediaBufferedFrameReset(&key);
        prMutexLock(&d->mutex);
    }
    if (prF64IsNan(d->jumpTo) && (before || past))
        d->jumpTo = seconds;
    // Without a thread of its own, the video decodes here, as far as the frames buffered allow.
    if (!d->threaded) {
        while (stepVideo(d) == VideoStep_More) {
        }
    }
    // The image that shows is the last that starts at or before the time. Before the first image, the first shows.
    uint32_t at = UINT32_MAX;
    if (prF64IsNan(d->jumpTo)) {
        for (uint32_t i = 0; i < d->images.count && d->images.data[i].presentation <= seconds + 1e-6; ++i)
            at = i;
        if (at == UINT32_MAX && d->images.count != 0)
            at = 0;
    }
    SourceImage image{};
    bool current = false;
    double end = kPrF64Nan;
    if (at != UINT32_MAX) {
        // The image shows until the next image kept, once no frame still to decode can present between them. Frames
        // decode in an order of their own, but none presents before it decodes, so every frame still to decode presents
        // after the last one decoded. An image before its own time shows there too.
        bool last = at + 1 == d->images.count;
        double next = last ? kPrF64Infinity : d->images.data[at + 1].presentation;
        bool settled = d->drained || (!last && next <= d->lastDecode + 1e-6);
        current = settled || d->images.data[at].presentation > seconds;
        if (settled)
            end = next;
        for (uint32_t i = 0; i < at; ++i)
            prTextureSourceRelease(d->images.data[i].picture);
        d->images.erase(0, at);
        image = d->images.data[0];
        prTextureSourceRetain(image.picture);
    }
    d->waiting = !current || prF64IsNan(end);
    prConditionSignal(&d->wake);
    prMutexUnlock(&d->mutex);
    if (image.picture == nullptr) {
        out->current = false;
        return false;
    }
    *out = PrMediaFrame{
        .picture = image.picture,
        .time = image.presentation,
        .serial = image.serial,
        .end = end,
        .current = current,
        .decoder = image.decoder,
    };
    return true;
}

bool decoderAudioStart(PrMediaDecoder* decoder, uint32_t sampleRate, uint32_t channels, double seconds) {
    SourceDecoder* d = static_cast<SourceDecoder*>(decoder);
    if (!d->hasAudio || d->audioStarted || !prThreadSupported())
        return false;
    PrMediaTrackInfo track = d->audioSource.trackFn(d->audioSource.object, d->audioTrack);
    PrMediaSampleDecoder* audio = nullptr;
    if (d->backend->sampleDecoderCreateFn(d->backend, &track, sampleRate, channels, nullptr, &audio) != PrStatus_Ok)
        return false;
    d->audio = audio;
    d->queue = prMediaAudioQueueCreate(sampleRate, channels, seconds);
    d->audioStarted = true;
    prThreadStart(&d->audioThread, [](void* context) { decodeAudio(static_cast<SourceDecoder*>(context)); }, d);
    return true;
}

void decoderAudioSeek(PrMediaDecoder* decoder, double seconds) {
    prMediaAudioQueueSeek(static_cast<SourceDecoder*>(decoder)->queue, seconds);
}

PrMediaAudioChunk decoderAudioRead(PrMediaDecoder* decoder, float* samples, uint32_t frames) {
    return prMediaAudioQueueRead(static_cast<SourceDecoder*>(decoder)->queue, samples, frames);
}

} // namespace

PrStatus mediaFramesDecoderCreate(PrMediaCodec* codec, const PrMediaFrameSource* sources,
        uint32_t count, PrMediaDecodeFlags decodes, PrGpuDevice* PR_NULLABLE device,
        PrMediaDecoder* PR_NULLABLE* PR_NONNULL out, PrMediaInfo* info) {
    *out = nullptr;
    SourceDecoder* d = allocZeroed<SourceDecoder>();
    d->backend = codec;
    d->jumpTo = kPrF64Nan;
    d->lastDecode = kPrF64Nan;
    d->through = -kPrF64Infinity;
    d->runStart = kPrF64Nan;
    d->runEarliest = kPrF64Infinity;
    d->resumeAt = kPrF64Nan;
    d->failedAt = -kPrF64Infinity;
    d->device = device;
    d->platform = (decodes & PrMediaDecodeFlag_PlatformFrames) != 0;
    info->duration = kPrF64Nan;
    d->notifier = prNotifierCreate();
    prMutexInit(&d->mutex);
    prConditionInit(&d->wake);
    for (uint32_t s = 0; s < count; ++s) {
        const PrMediaFrameSource& source = sources[s];
        for (uint32_t t = 0; t < source.trackCountFn(source.object); ++t) {
            PrMediaTrackInfo track = source.trackFn(source.object, t);
            if (track.kind == PrMediaTrackKind_Video && !d->hasVideo) {
                d->videoSource = source;
                d->hasVideo = true;
                d->videoTrack = t;
                info->hasVideo = true;
            } else if (track.kind == PrMediaTrackKind_Audio && !d->hasAudio) {
                d->audioSource = source;
                d->hasAudio = true;
                d->audioTrack = t;
                info->hasAudio = true;
            }
        }
    }
    d->destroyFn = decoderDestroy;
    // A decoder without a decoder of the video decodes no frames, and one whose codec decodes no samples no audio.
    if (d->hasVideo) {
        PrMediaTrackInfo track = d->videoSource.trackFn(d->videoSource.object, d->videoTrack);
        info->videoExtent = track.displayExtent;
        info->videoOrientation = track.orientation;
    }
    if ((decodes & PrMediaDecodeFlag_Frames) != 0 && d->hasVideo) {
        PrMediaSampleDecoder* video = createVideo(d, VideoRoute_Gpu);
        if (video != nullptr) {
            d->video = video;
            d->frameFn = decoderFrame;
            info->videoDecoder = video->name;
            d->threaded = prThreadSupported();
            if (d->threaded) {
                prThreadStart(&d->videoThread, [](void* context) { decodeVideo(static_cast<SourceDecoder*>(context)); }, d);
            }
        }
    }
    if (codec->sampleDecoderCreateFn != nullptr && (decodes & PrMediaDecodeFlag_Audio) != 0) {
        d->audioStartFn = decoderAudioStart;
        d->audioSeekFn = decoderAudioSeek;
        d->audioReadFn = decoderAudioRead;
    }
    *out = d;
    return PrStatus_Ok;
}

void mediaFramesDecoderSetEnded(PrMediaDecoder* decoder, bool ended) {
    if (decoder->destroyFn != decoderDestroy)
        return;
    static_cast<SourceDecoder*>(decoder)->sourceEnded.store(ended);
}

void mediaFramesDecoderOwn(PrMediaDecoder* decoder, PrMediaMovie* movie) {
    static_cast<SourceDecoder*>(decoder)->movie = movie;
}

} // namespace pr_impl
