// The selector for lib/media's backends: it reports which codec backends the build includes, and creates a codec with a
// chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/media.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The codec backends. Default uses the backend that the PR_BACKEND_MEDIA environment variable names (pr/backend.h), or,
// if the variable is unset or empty, the first backend that the build includes whose constructor succeeds, trying the
// platform's own first.
enum {
    PrMediaCodecBackend_Default,
    PrMediaCodecBackend_Apple,      // AVFoundation
    PrMediaCodecBackend_Windows,    // Media Foundation
    PrMediaCodecBackend_Web,        // a web page's video element, with metadata read by Prax's own parser
    PrMediaCodecBackend_Builtin,
    PrMediaCodecBackend_Count,
};
typedef uint8_t PrMediaCodecBackend;

// Returns the descriptor of the codec backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prMediaCodecSelectInterface(void);

// Creates a codec with `backend`. Each backend's header documents what it can read. Returns null if the build does not
// include the backend or the backend's constructor fails, or, for Default, if PR_BACKEND_MEDIA names a backend that is
// unknown or not built (prBackendFromEnvironment).
PrMediaCodec* PR_NULLABLE prMediaCodecCreate(PrMediaCodecBackend backend);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
