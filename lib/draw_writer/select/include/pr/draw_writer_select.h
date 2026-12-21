// The selector for lib/draw_writer's backends: it reports which writers the build includes, and creates one with a
// chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/draw_writer.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The writer backends. Default uses the backend that the PR_BACKEND_WRITER environment variable names (pr/backend.h),
// or, if the variable is unset or empty, the first backend that the build includes, in the order PDF, SVG.
enum {
    PrDrawWriterBackend_Default,
    PrDrawWriterBackend_Svg,
    PrDrawWriterBackend_Pdf,
    PrDrawWriterBackend_Count,
};
typedef uint8_t PrDrawWriterBackend;

// Returns the descriptor of the writer backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prDrawWriterSelectInterface(void);

// Creates a writer with `backend`. Null options mean the defaults (prDrawWriterOptionsDefault). Returns NotSupported if
// the build does not include the backend. For Default, it also fails as prBackendFromEnvironment does. On failure,
// `*out` is null.
PrStatus prDrawWriterCreateBackend(PrDrawWriterBackend backend, const PrDrawWriterOptions* PR_NULLABLE options,
    PrDrawWriter* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
