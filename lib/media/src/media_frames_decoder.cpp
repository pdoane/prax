// The decoder of a media source: it reads the coded frames of track buffers as they arrive, and decodes them with a
// codec's sample decoders.
//
// A video thread decodes frames in decode order from the random access point before the time last asked for, and keeps
// a few decoded frames past that time, in presentation order. An audio thread decodes into the queue that an output
// reads. Neither thread waits for data that is not buffered yet: each looks again a little later, so that frames that
// script appends meanwhile are decoded.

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

// A decoded frame of video: the picture that the codec made of it, which the decoder holds a reference to.
struct SourceImage {
    const PrTextureSource* picture;
    double presentation;
    uint64_t serial;
};

struct SourceDecoder : PrMediaDecoder {
    PrMediaCodec* backend;

    // The video track and its decoding thread, which `mutex` and `wake` coordinate with the decoder's user.
    PrMediaFrameSource videoSource;
    bool hasVideo;
    uint32_t videoTrack;
    PrMediaSampleDecoder* PR_NULLABLE video;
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

// Collects the images that a frame decodes to, for the video thread to keep.
struct ImageSink {
    RawArray<SourceImage> images;
};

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

void decodeVideo(SourceDecoder* d) {
    ImageSink sink{};
    PrMediaSampleSink handlers{.picture = receivePicture, .context = &sink};
    prMutexLock(&d->mutex);
    while (!d->stopping) {
        double start = d->wanted;
        if (!prF64IsNan(d->jumpTo)) {
            start = d->jumpTo;
            d->jumpTo = kPrF64Nan;
            releaseImages(d);
            d->lastDecode = kPrF64Nan;
            d->through = -kPrF64Infinity;
            d->drained = false;
            d->runStart = kPrF64Nan;
            d->runEarliest = kPrF64Infinity;
            prMutexUnlock(&d->mutex);
            d->video->flushFn(d->video);
            prMutexLock(&d->mutex);
        }
        uint32_t ahead = 0;
        for (uint32_t i = 0; i < d->images.count; ++i)
            ahead += d->images.data[i].presentation > d->wanted ? 1 : 0;
        if (ahead >= kFramesAhead) {
            prConditionWait(&d->wake, &d->mutex);
            continue;
        }
        double lastDecode = d->lastDecode;
        prMutexUnlock(&d->mutex);
        PrMediaBufferedFrame frame{};
        bool found = d->videoSource.nextFrameFn(d->videoSource.object, d->videoTrack, lastDecode, start, &frame);
        bool decoded = false;
        if (found) {
            // A frame after a gap in decode order starts again at a random access point.
            if (!prF64IsNan(lastDecode) && !frame.key && frame.decode > lastDecode + kJumpAhead)
                d->video->flushFn(d->video);
            decoded = d->video->decodeFn(d->video, &frame, &handlers);
        } else {
            prThreadSleep(kPollMilliseconds);
        }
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
            d->through = image.presentation > d->through ? image.presentation : d->through;
            d->runEarliest = image.presentation < d->runEarliest ? image.presentation : d->runEarliest;
            keepImage(d, image);
        }
        sink.images.clear();
        // A frame that does not decode is passed over, as a decoder conceals a damaged frame.
        if (found && !jumped && prF64IsNan(d->runStart))
            d->runStart = start;
        if (found && !jumped)
            d->lastDecode = frame.decode;
        (void)decoded;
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
    }
    prMutexUnlock(&d->mutex);
    sink.images.reset();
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
    if (d->video != nullptr) {
        prMutexLock(&d->mutex);
        d->stopping = true;
        prConditionSignal(&d->wake);
        prMutexUnlock(&d->mutex);
        prThreadJoin(&d->videoThread);
    }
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
    bool past = seconds > d->through + kJumpAhead && !prF64IsNan(d->lastDecode);
    if (prF64IsNan(d->jumpTo) && (before || past))
        d->jumpTo = seconds;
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
    };
    return true;
}

bool decoderAudioStart(PrMediaDecoder* decoder, uint32_t sampleRate, uint32_t channels, double seconds) {
    SourceDecoder* d = static_cast<SourceDecoder*>(decoder);
    if (!d->hasAudio || d->audioStarted)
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
    // The video decodes on the device's own video API where it can, and else with the codec's decoder of samples. A
    // decoder without a decoder of the video decodes no frames, and one whose codec decodes no samples no audio.
    if (d->hasVideo) {
        PrMediaTrackInfo track = d->videoSource.trackFn(d->videoSource.object, d->videoTrack);
        info->videoExtent = track.displayExtent;
        info->videoOrientation = track.orientation;
    }
    if ((decodes & PrMediaDecodeFlag_Frames) != 0 && d->hasVideo) {
        PrMediaTrackInfo track = d->videoSource.trackFn(d->videoSource.object, d->videoTrack);
        PrMediaSampleDecoder* video = nullptr;
        if (device == nullptr || prMediaSampleDecoderCreateGpu(&track, device, &video) != PrStatus_Ok) {
            video = nullptr;
            if (codec->sampleDecoderCreateFn != nullptr &&
                    codec->sampleDecoderCreateFn(codec, &track, 0, 0, device, &video) != PrStatus_Ok)
                video = nullptr;
        }
        if (video != nullptr) {
            d->video = video;
            d->frameFn = decoderFrame;
            info->videoDecoder = video->name;
            prThreadStart(&d->videoThread, [](void* context) { decodeVideo(static_cast<SourceDecoder*>(context)); }, d);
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
