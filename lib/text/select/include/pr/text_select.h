// The selector for lib/text's backends: it reports which shaper backends the build includes, and creates a shaper with
// a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/text.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The shaper backends. Default uses the backend that the PR_BACKEND_TEXT environment variable names (pr/backend.h), or,
// if the variable is unset or empty, the first backend that the build includes.
enum {
    PrTextShaperBackend_Default,
    PrTextShaperBackend_HarfBuzz,
    PrTextShaperBackend_Kb,
    PrTextShaperBackend_CoreText,
    PrTextShaperBackend_Builtin,
    PrTextShaperBackend_Count,
};
typedef uint8_t PrTextShaperBackend;

// Returns the descriptor of the shaper backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prTextShaperSelectInterface(void);

// Creates a shaper with `backend`. Each backend's header documents how it shapes. Returns null if the build does not
// include the backend.
PrTextShaper* PR_NULLABLE prTextShaperCreate(PrTextShaperBackend backend);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
