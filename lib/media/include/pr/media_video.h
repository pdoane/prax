// The video of a resource: its first video track as a texture source, which plays on any number of timelines at once.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/media.h"
#include "pr/media_source.h"
#include "pr/texture.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The video of a resource's first video track, which shows its frames as a texture source (prMediaVideoSource).
typedef struct PrMediaVideo PrMediaVideo;

// Creates the video of the resource in `blob`. `info` is what prMediaDecoderCreate wrote for the resource. `decodes` is
// PrMediaDecodeFlag_PlatformFrames for frames that decode on the codec's decoders alone, or zero. `device` is the
// device that draws the video, which its decoders decode on where the codec decodes on a GPU, or null for frames in
// memory (prMediaDecoderCreate). The video retains the blob, and its codec and its device must outlive it. Returns null
// if the resource has no video, if `info` does not give its extent, or if the codec decodes no frames of it.
PrMediaVideo* PR_NULLABLE prMediaVideoCreate(PrMediaCodec* codec, const PrBlob* blob, const PrMediaInfo* info,
    PrMediaDecodeFlags decodes, PrGpuDevice* PR_NULLABLE device);

// Creates the video of the first video track of the tracks of coded frames of `sources`, such as a media source's
// buffers or a movie, as prMediaVideoCreate does for a resource, which decodes their frames
// (prMediaDecoderCreateFromFrames). The sources must outlive the video.
PrMediaVideo* PR_NULLABLE prMediaVideoCreateFromFrames(PrMediaCodec* codec, const PrMediaFrameSource* sources,
    uint32_t count, const PrMediaInfo* info, PrMediaDecodeFlags decodes, PrGpuDevice* PR_NULLABLE device);

// Frees the video's decoders. Its source, which a consumer such as a texture cache may still hold, shows the last
// picture of each timeline from then on.
void prMediaVideoDestroy(PrMediaVideo* PR_NULLABLE video);

// Tells the video whether the sources of its frames have ended, as a movie has once its bytes have all arrived, so that
// its decoders show the last frame to its end (prMediaDecoderSetSourceEnded). Does nothing for the video of a resource.
void prMediaVideoSetSourceEnded(PrMediaVideo* video, bool ended);

// Returns what decodes the video's frames, for messages, such as VideoToolbox or Direct3D 12 Video
// (PrMediaInfo::videoDecoder).
PrStringView prMediaVideoDecoder(PrMediaVideo* video);

// Returns the video as a texture source whose picture changes (prTextureSourceShow): at a time on a timeline, it shows
// the frame of the track at that time of the resource, as an approximation while that frame is not decoded, and it
// shows the next frame when that frame ends or once it has decoded toward the time, which it notifies. Two times that
// show the same frame show the same picture. The source is valid while the video is, and the caller retains it to keep
// it.
//
// The source reads the frames from decoders of the video's own, one for each position in the track that it plays at, as
// an animated image does, so that any number of timelines play it at once, each moving forward on its own decoder. The
// video keeps a few, and the one asked for least recently moves to a time that no other is near. It decodes no audio.
//
// The source's description is the video as it is stored: the track's stored extent, in which consumers address every
// frame, whatever the texels of the rendition that the frame was decoded from, and the orientation that displays it
// (PrMediaInfo::videoOrientation). Its own picture, which a consumer that does not play it reads, is the first frame in
// BGRA.
const PrTextureSource* prMediaVideoSource(const PrMediaVideo* video);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
