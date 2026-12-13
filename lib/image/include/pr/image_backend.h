// The interface that image codec backends implement. Callers use the functions of pr/image.h, which call these. Only
// backends include this header.

#pragma once

#include "pr/base.h"
#include "pr/image.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The functions of a reader's backend, at the start of its state: an open image, which the codec's `decoderOpenFn`
// creates. `closeFn` implements prImageDecoderClose and frees the reader, `frameInfoFn` implements
// prImageDecoderFrameInfo, and `readFn` implements prImageDecoderReadLevel, decoding into pixels of the format that the
// reader reported and of the extent of the level. A reader retains the blob that it was opened with if it reads it
// after the open, and keeps the limits until it is closed, and it enforces the limits. A reader that reports no levels
// or faces has one of each.
//
// `levelExtentFn` gives the extent of each level of a reader whose levels do not each halve the one before, rounded
// down, and is null for any other.
struct PrImageReader {
    void (*closeFn)(PrImageReader* reader);
    PrStatus (*frameInfoFn)(PrImageReader* reader, uint32_t frame, PrImageFrameInfo* info);
    PrStatus (*readFn)(PrImageReader* reader, uint32_t frame, uint32_t level, PrPixels output);
    PrUVec2 (*PR_NULLABLE levelExtentFn)(const PrImageReader* reader, uint32_t level);

    // The extent of a preview and the read of a preview. A reader sets them if its image has previews
    // (PrImageInfo::previewCount).
    PrUVec2 (*PR_NULLABLE previewExtentFn)(const PrImageReader* reader, uint32_t preview);
    PrStatus (*PR_NULLABLE readPreviewFn)(PrImageReader* reader, uint32_t preview, PrPixels output);

    // Implements prImageDecoderPreviewEmbedded. Without it, no preview is embedded.
    bool (*PR_NULLABLE previewEmbeddedFn)(const PrImageReader* reader, uint32_t preview);

    // For a reader that a streaming codec opened from incomplete bytes: `appendFn` decodes `bytes`, the bytes that
    // arrived after those that it has, without reading again what it read before. `complete` says that no bytes follow.
    // It writes the info to `*info` once the bytes describe the image, and again as more frames arrive. `workFn`
    // implements prImageDecoderWork.
    PrStatus (*PR_NULLABLE appendFn)(PrImageReader* reader, PrByteView bytes, bool complete, PrImageInfo* info);
    uint64_t (*PR_NULLABLE workFn)(const PrImageReader* reader);
};

// What a codec says of the first bytes of an image: that it decodes the image, that it does not, or that it needs more
// of the image's bytes to tell.
enum {
    PrImageRecognition_No,
    PrImageRecognition_Yes,
    PrImageRecognition_More,
};
typedef uint8_t PrImageRecognition;

// The functions of a codec's backend, at the start of its state. A null `destroyFn` means that there is nothing to
// free, and a null `encodeFn` that the codec encodes nothing.
//
// `recognizeFn` says whether the codec decodes the image whose first bytes are `prefix`. Yes and No hold for any bytes
// that begin with the prefix. More says that the codec cannot tell from them, and writes the bytes from the image's
// start that it needs to tell to `*needed`, more than the prefix holds. `complete` says that the prefix holds every
// byte of the image, and then the codec says Yes or No.
//
// The decoder asks the codecs of the set in priority order, from the bytes of the image that have arrived. The image is
// the first codec's that says Yes, once every codec before it has said No. A codec that says More is asked again once
// the bytes that it needs have arrived, so each codec is asked a bounded number of times however the bytes arrive, and
// a codec that needs more bytes than the limits' `headerBytes` fails the open with Limit.
//
// The decoder then calls the codec's `decoderOpenFn` with a blob of the image's bytes, which creates a reader if its
// status is Ok or Truncated. If `complete` is set, no bytes follow those of the blob: they are every byte, or those
// that arrived before the bytes failed. Otherwise they are the bytes that have arrived, which only a codec that
// `streams` is opened with: any other is opened once no bytes follow. `set` is the set that the image opens through,
// which a container uses to open the images that it embeds. `supportsTypeFn` implements prImageCodecSetSupportsType for
// the codec, and `encodeFn` prImageCodecSetEncode, returning NotSupported for a type that the codec does not encode.
struct PrImageCodec {
    void (*PR_NULLABLE destroyFn)(PrImageCodec* codec);
    bool (*supportsTypeFn)(const PrImageCodec* codec, PrStringView type);
    PrImageRecognition (*recognizeFn)(const PrImageCodec* codec, PrByteView prefix, bool complete, uint64_t* needed);
    PrStatus (*decoderOpenFn)(const PrImageCodec* codec, const PrImageCodecSet* set, const PrBlob* bytes, bool complete,
        const PrImageLimits* limits, PrImageReader* PR_NULLABLE* PR_NONNULL out, PrImageInfo* info);
    PrStatus (*PR_NULLABLE encodeFn)(const PrImageCodec* codec, PrStringView type, PrPixelView pixels,
        uint8_t* PR_NULLABLE out, size_t capacity, size_t* size);
    bool streams;           // the codec opens incomplete bytes, and decodes the rest as they arrive
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
