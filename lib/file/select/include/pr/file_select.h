// The selector for lib/file's backends: it reports which file systems the build includes, and creates the system's file
// system with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/file.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The file system backends. Default uses the backend that the PR_BACKEND_FILE environment variable names
// (pr/backend.h), or, if the variable is unset or empty, the first backend that the build includes.
enum {
    PrFileBackend_Default,
    PrFileBackend_Posix,
    PrFileBackend_Windows,
    PrFileBackend_Count,
};
typedef uint8_t PrFileBackend;

// Returns the descriptor of the file system backends (pr/backend.h), which names them and says which the build
// includes.
const PrBackendInterface* prFileSelectInterface(void);

// Creates the system's file system with `backend`. Returns null if the build does not include the backend.
PrFileSystem* PR_NULLABLE prFileSystemCreate(PrFileBackend backend);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
