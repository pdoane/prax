// The interface that media codec backends implement. Callers use the functions of pr/media.h, which call these. Only
// backends include this header.

#pragma once

#include "pr/base.h"
#include "pr/media.h"
#include "pr/notifier.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The function table of a decoder backend, at the start of the backend's state. Each function implements the pr/media.h
// function of the same name. A null `frameFn` means that the decoder decodes no video. A null `audioStartFn` means that
// it decodes no audio, and `audioSeekFn`, `audioReadFn` and `audioWaitFn` are then null too. A null `audioWaitFn` alone
// means that audio can be read without waiting.
//
// `notifier` is the backend's, which it notifies when it decodes a frame after `frameFn` returned a frame that was not
// current or whose end it did not know, or no frame. A backend whose frames come with no signal has none, and reports
// the end of each frame as a time soon after the time asked for, so that the frame is asked for again then.
struct PrMediaDecoder {
    void (*destroyFn)(PrMediaDecoder* decoder);
    bool (*PR_NULLABLE frameFn)(PrMediaDecoder* decoder, double seconds, PrMediaFrame* out);
    bool (*PR_NULLABLE audioStartFn)(PrMediaDecoder* decoder, uint32_t sampleRate, uint32_t channels, double seconds);
    void (*PR_NULLABLE audioSeekFn)(PrMediaDecoder* decoder, double seconds);
    PrMediaAudioChunk (*PR_NULLABLE audioReadFn)(PrMediaDecoder* decoder, float* samples, uint32_t frames);
    void (*PR_NULLABLE audioWaitFn)(PrMediaDecoder* decoder, uint32_t frames);
    PrNotifier* PR_NULLABLE notifier;
};

// A decoder of one track's coded frames, one frame at a time, which a codec creates for a media source. It is used by
// one thread at a time.
typedef struct PrMediaSampleDecoder PrMediaSampleDecoder;

// What a sample decoder produces as it decodes, during the call that decodes. A video decoder gives the pictures of the
// frames that it decodes (PrMediaFrame::picture), each with one reference that passes to the sink. An audio decoder
// gives interleaved samples in the format that it was created for, which are valid only during the call, and `time`
// says where the first lies on the track's timeline.
typedef struct PrMediaSampleSink {
    void (*PR_NULLABLE picture)(void* PR_NULLABLE context, const PrTextureSource* picture, double presentation);
    void (*PR_NULLABLE samples)(void* PR_NULLABLE context, const float* samples, uint32_t frames, double time);
    void* PR_NULLABLE context;
} PrMediaSampleSink;

// The functions of a sample decoder's backend, at the start of its state. `flushFn` drops what the decoder holds of the
// frames before, for a jump on the timeline. `drainFn` gives what the decoder holds back of the frames that it was
// given, as a decoder that reorders pictures holds them, once its track has no more frames: a null `drainFn` means that
// it holds none back. The decoder takes frames again after it. `name` names what decodes, for messages
// (PrMediaInfo::videoDecoder).
//
// `decodeFn` returns InvalidData for a frame that does not decode, which its user passes over as a decoder conceals a
// damaged frame, and the decoder goes on with the frames after it. Any other failure means that the decoder cannot go
// on from that frame, such as a sequence that its hardware does not decode or a device that was lost: its user replaces
// it with another decoder, which starts again at the frame's random access point.
struct PrMediaSampleDecoder {
    PrStringView name;
    void (*destroyFn)(PrMediaSampleDecoder* decoder);
    PrStatus (*decodeFn)(PrMediaSampleDecoder* decoder, const PrMediaBufferedFrame* frame, const PrMediaSampleSink* sink);
    void (*flushFn)(PrMediaSampleDecoder* decoder);
    void (*PR_NULLABLE drainFn)(PrMediaSampleDecoder* decoder, const PrMediaSampleSink* sink);
};

// The function table of a codec backend, at the start of the backend's state. Each function implements the pr/media.h
// function of the same name. A null `destroyFn` means that there is nothing to free.
//
// The sample functions decode the coded frames of media sources. A video track's sample decoder decodes on `device`
// where it decodes on a GPU, as a resource's decoder does (prMediaDecoderCreate), and an audio track's is given none. A
// null `sampleDecoderCreateFn` means that the codec cannot decode them. A null `supportsSourceTypeFn` means that the
// codec supports the same types for media sources as for resources.
struct PrMediaCodec {
    void (*PR_NULLABLE destroyFn)(PrMediaCodec* codec);
    PrMediaSupport (*supportsTypeFn)(PrMediaCodec* codec, PrStringView type);
    PrStatus (*decoderCreateFn)(PrMediaCodec* codec, const PrBlob* blob, PrMediaDecodeFlags decodes,
        PrGpuDevice* PR_NULLABLE device, PrMediaDecoder* PR_NULLABLE* PR_NONNULL out, PrMediaInfo* info);
    PrMediaSupport (*PR_NULLABLE supportsSourceTypeFn)(PrMediaCodec* codec, PrStringView type);
    PrStatus (*PR_NULLABLE sampleDecoderCreateFn)(PrMediaCodec* codec, const PrMediaTrackInfo* track,
        uint32_t sampleRate, uint32_t channels, PrGpuDevice* PR_NULLABLE device,
        PrMediaSampleDecoder* PR_NULLABLE* PR_NONNULL out);
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
