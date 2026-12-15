// Media: reading audio and video resources, and decoding their audio and the frames of their video.
//
// A codec may be used from any number of threads at once. A decoder is used by one thread at a time, and decodes ahead
// on threads of its own. The exceptions are prMediaDecoderAudioRead and prMediaDecoderAudioWait, which one other thread
// may call at any time.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/byte_view.h"
#include "pr/gpu.h"
#include "pr/media_frames.h"
#include "pr/media_segment.h"
#include "pr/media_source.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/texture.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A source of decoders. Each backend provides its own constructor.
typedef struct PrMediaCodec PrMediaCodec;

// The state of one resource that a codec opened: what it holds, and the frames of its video.
typedef struct PrMediaDecoder PrMediaDecoder;

// How likely a codec is to read a resource of a type (html/#canplaytyperesult).
enum {
    PrMediaSupport_No,
    PrMediaSupport_Maybe,
    PrMediaSupport_Probably,
};
typedef uint8_t PrMediaSupport;

// What a resource holds, as its container gives it.
typedef struct PrMediaInfo {
    double duration;        // in seconds, or NaN if the container does not give it
    PrUVec2 videoExtent;    // the extent of the first video track as it displays, or zero if the resource has none

    // How the first video track's frames, which are stored as they were coded, display: a phone's portrait video is
    // stored on its side and turned a quarter. The frames' stored extent is `videoExtent` with its axes swapped if the
    // orientation transposes.
    PrTextureOrientationFlags videoOrientation;
    bool hasVideo;
    bool hasAudio;

    // What decodes the video, for messages, such as VideoToolbox, Direct3D 12 Video or Media Foundation, or empty if
    // the decoder decodes none.
    PrStringView videoDecoder;
} PrMediaInfo;

// A decoded video frame.
//
// Its picture is a still texture source (pr/texture.h) of the frame in the form that the decoder produced, Y'CbCr (a
// planar format) or RGB, which holds the decoded frame for as long as it lives. Where the decoder's frames are on the
// GPU already, such as VideoToolbox's IOSurfaces, the picture provides them as textures without a copy
// (PrTextureSourceFlag_ProvidesTextures) on a device that samples them, and answers other needs with a form that it
// reads into memory (prTextureSourceAnswer). It has the extent of the frame as it displays.
typedef struct PrMediaFrame {
    const PrTextureSource* PR_NULLABLE picture;
    double time;            // when the frame starts to show, in seconds on the resource's timeline
    uint64_t serial;        // distinct for each frame that a decoder returns, and the same for each return of a frame

    // When the next frame starts to show: its time once it is decoded, kPrF64Infinity if no frame follows, or NaN until
    // the decoder knows. The decoder notifies its video's notifier once it knows.
    double end;

    // The frame is the one that shows at the time that was asked for, rather than the last that the decoder reached on
    // its way there.
    bool current;

    // What decoded the frame, for messages, as PrMediaInfo::videoDecoder names it, or empty where the decoder does not
    // say. A decoder that hands its video to another decoder as it goes names the one that decoded each frame.
    PrStringView decoder;
} PrMediaFrame;

// Samples of a resource's audio that one read gave.
typedef struct PrMediaAudioChunk {
    uint32_t frames;
    double time;            // where the first frame lies on the resource's timeline, in seconds
    bool ended;             // no frames follow until the decoder seeks
} PrMediaAudioChunk;

// Frees the codec. Its decoders must be destroyed first.
void prMediaCodecDestroy(PrMediaCodec* PR_NULLABLE codec);

// Returns how likely the codec is to read a resource of the MIME type `type`, which may have a codecs parameter
// (rfc6381).
PrMediaSupport prMediaCodecSupportsType(PrMediaCodec* codec, PrStringView type);

// Returns how likely the codec is to play a media source's byte stream of the MIME type `type`, whose codecs it decodes
// one coded frame at a time.
PrMediaSupport prMediaCodecSupportsSourceType(PrMediaCodec* codec, PrStringView type);

// What a decoder decodes: the frames of its resource's video (PrMediaVideo decodes those), its audio, both, or neither,
// for a decoder that only reads what the resource holds. A decoder that does not decode something spends nothing on it.
// The frames decode on the device's own video API where it decodes them (prMediaSampleDecoderCreateGpu), and otherwise
// on the codec's decoders; with PlatformFrames, they decode on the codec's alone.
enum {
    PrMediaDecodeFlag_Frames = 1u << 0,
    PrMediaDecodeFlag_Audio = 1u << 1,
    PrMediaDecodeFlag_PlatformFrames = 1u << 2,
    PrMediaDecodeFlag_All = PrMediaDecodeFlag_Frames | PrMediaDecodeFlag_Audio,
};
typedef uint8_t PrMediaDecodeFlags;

// Opens the resource in `blob`, and writes what it holds to `info`. The decoder decodes what `decodes` names of it.
// `device` is the device that draws the frames, which a codec that decodes on a GPU decodes on, so that a frame's
// picture provides a texture of it without a copy (PrMediaFrame::picture), or null for frames in memory. The decoder
// retains the blob for as long as it reads it, or copies what it reads where its platform takes only bytes of its own.
// Returns NotSupported if the codec does not read the resource, and InvalidData if the resource is corrupt. On failure,
// `*out` is null.
PrStatus prMediaDecoderCreate(PrMediaCodec* codec, const PrBlob* blob, PrMediaDecodeFlags decodes,
    PrGpuDevice* PR_NULLABLE device, PrMediaDecoder* PR_NULLABLE* PR_NONNULL out, PrMediaInfo* info);

// Creates a decoder of the tracks of coded frames of `sources`, such as a media source's buffers or a movie: the first
// video track among them, and the first audio track. The decoder reads their frames as they come, on threads of its
// own, and decodes them with the codec's sample decoders, what `decodes` names of them. A codec that decodes no samples
// gives a decoder that decodes no frames and no audio. The sources must outlive the decoder. Writes what the tracks
// hold to `info`, with a duration of NaN.
PrStatus prMediaDecoderCreateFromFrames(PrMediaCodec* codec, const PrMediaFrameSource* sources, uint32_t count,
    PrMediaDecodeFlags decodes, PrGpuDevice* PR_NULLABLE device, PrMediaDecoder* PR_NULLABLE* PR_NONNULL out,
    PrMediaInfo* info);

// Tells a decoder of frames whether its sources have ended, as a media source does once script ends its stream
// (media-source-2/#end-of-stream-algorithm) and a movie has from its start. Once they have, the decoder's audio ends
// where the sources' audio does. Does nothing for any other decoder.
void prMediaDecoderSetSourceEnded(PrMediaDecoder* decoder, bool ended);

// Frees the decoder.
void prMediaDecoderDestroy(PrMediaDecoder* PR_NULLABLE decoder);

// Returns true if the decoder decodes the frames of its resource's video.
bool prMediaDecoderHasFrames(const PrMediaDecoder* decoder);

// Writes the frame of the video that shows at `seconds`, the last that starts at or before it, to `out`, or if that
// frame is not decoded yet, the last frame that the decoder reached on its way there. The caller holds a reference to
// `out->picture`. Returns false if the decoder has no frame to write, or decodes no frames. In that case, the call sets
// `out->current` if no frame will come. The call does not wait: the decoder decodes toward `seconds` on its own
// threads, so that a later call returns the frame that shows there, and notifies its video's notifier when it does. A
// time before what the decoder kept, or far past what it reached, seeks.
bool prMediaDecoderFrame(PrMediaDecoder* decoder, double seconds, PrMediaFrame* out);

// Starts decoding the resource's first audio track from `seconds` on a thread of the decoder's own, converted to
// `sampleRate` and `channels`. A decoder starts at most once. Returns false if the codec decodes no audio, or the
// resource has none that it decodes.
bool prMediaDecoderAudioStart(PrMediaDecoder* decoder, uint32_t sampleRate, uint32_t channels, double seconds);

// Continues the audio from `seconds`. The audio must have started. Reads return nothing until samples from there are
// decoded.
void prMediaDecoderAudioSeek(PrMediaDecoder* decoder, double seconds);

// Writes up to `frames` frames of interleaved samples to `samples`. The audio must have started. The call does not wait
// or allocate, so a real-time thread may make it, while other calls on the decoder run. Destroying the decoder must not
// overlap it.
PrMediaAudioChunk prMediaDecoderAudioRead(PrMediaDecoder* decoder, float* samples, uint32_t frames);

// Waits until a read of `frames` frames would give them all, or the audio has ended, so that what a read gives does not
// depend on how far the decoder's thread has come. The audio must have started. The call may be made where a read may.
// A decoder of a media source's buffers does not wait, because its audio comes from the decoder's user.
void prMediaDecoderAudioWait(PrMediaDecoder* decoder, uint32_t frames);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
