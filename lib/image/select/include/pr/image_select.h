// The selector for lib/image's codecs: it chooses the backend for each format, and creates a set of every format for a
// program that wants them all. Only programs link it, because a library never creates a backend. A program that wants
// only some formats builds its set from those codecs' own constructors instead, and so links only those codecs.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/compress.h"
#include "pr/image.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The backends of a format.
enum {
    PrImageCodecBackend_Default,
    PrImageCodecBackend_Builtin,    // Prax's own, such as pr/image_png.h's
    PrImageCodecBackend_ImageIO,    // Apple's ImageIO (pr/image_imageio.h)
    PrImageCodecBackend_Count,
};
typedef uint8_t PrImageCodecBackend;

// Returns the descriptor of the backends for the format of media type `type`, or null for a format that Prax does not
// support: "image/png", "image/jpeg", "image/gif", "image/webp", "image/x-icon", "image/tiff", "image/vnd.radiance",
// "image/x-exr", "image/ktx2", "image/x-emjc", "image/qoi", "image/bmp", "image/vnd.ms-dds",
// "image/vnd.adobe.photoshop" or "image/x-tga". The environment variable that chooses among them is
// PR_BACKEND_IMAGE_<FORMAT>, such as PR_BACKEND_IMAGE_PNG.
const PrBackendInterface* PR_NULLABLE prImageCodecSelectInterface(PrStringView type);

// Creates a codec for the format of `type` with `backend`. Default uses the backend that the format's variable names,
// or else Prax's own implementation. The codec decompresses through `compress`, which must outlive it. Returns null for
// a format that Prax does not support, or if the build does not include the backend, or if the backend does not decode
// the format. For Default, it also returns null if the variable names a backend that is unknown or not built
// (prBackendFromEnvironment).
PrImageCodec* PR_NULLABLE prImageCodecCreate(PrImageCodecBackend backend, PrStringView type, const PrCompressCodecSet* compress);

// The maximum number of codecs that prImageCodecCreateDefaults creates.
enum { kPrImageMaxDefaultCodecs = 32 };

// Creates a codec for each format that Prax supports, with the format's Default backend, writes them to `out`, which
// has room for kPrImageMaxDefaultCodecs, and writes the number created to `*count`. Formats that no backend in the
// build decodes are left out. A program with codecs of its own puts them in a set with these (prImageCodecSetCreate).
// The codecs decompress through `compress`, which must outlive them. If a format's variable names a backend that is
// unknown or not built, returns the status of prBackendFromEnvironment and creates no codecs.
PrStatus prImageCodecCreateDefaults(const PrCompressCodecSet* compress, PrImageCodec* PR_NULLABLE* PR_NONNULL out,
    uint32_t* count);

// Creates a set of the codecs that prImageCodecCreateDefaults creates. Returns null if prImageCodecCreateDefaults
// fails.
PrImageCodecSet* PR_NULLABLE prImageCodecSetCreateDefault(const PrCompressCodecSet* compress);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
