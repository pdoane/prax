// The selector for lib/compress's codecs: it chooses the backend for each bare format, and creates a set of every
// format for a program that wants them all. Only programs link it, because a library never creates a backend. A program
// that wants only some formats builds its set from those codecs' own constructors instead, and so links only those
// codecs.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/compress.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The backends of a bare format.
enum {
    PrCompressCodecBackend_Default,
    PrCompressCodecBackend_Builtin, // Prax's own (pr/compress_deflate.h, pr/compress_brotli.h, pr/compress_lzfse.h)
    PrCompressCodecBackend_Apple,   // Apple's Compression library (pr/compress_apple.h)
    PrCompressCodecBackend_Count,
};
typedef uint8_t PrCompressCodecBackend;

// Returns the descriptor of the backends for the bare `format` (Deflate, Brotli, LZFSE, LZ4 or Zstandard). The
// environment variable that chooses among them is PR_BACKEND_COMPRESS_<FORMAT>, such as PR_BACKEND_COMPRESS_DEFLATE.
const PrBackendInterface* prCompressCodecSelectInterface(PrCompressFormat format);

// Creates a codec for the bare `format` with `backend`. Default uses the backend that the format's variable names, or
// else Prax's own implementation, so that a program produces the same output for each format on every platform. Returns
// null if the build does not include the backend, or if the backend does not support the format, as Apple's supports
// neither LZ4 nor Zstandard. For Default, it also returns null if the variable names a backend that is unknown or not
// built (prBackendFromEnvironment).
PrCompressCodec* PR_NULLABLE prCompressCodecCreate(PrCompressCodecBackend backend, PrCompressFormat format);

// Creates a set of a codec of each bare format, with its Default backend, leaving out a format that no backend of the
// build codes. Returns null if a variable is not valid.
PrCompressCodecSet* PR_NULLABLE prCompressCodecSetCreateDefault(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
