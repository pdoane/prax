// The file system of Windows, through Win32.

#pragma once

#include "pr/base.h"
#include "pr/file.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the system's file system, through Win32. It maps files with file mapping objects. A whole file is written to
// a file beside it, which is renamed over the old one through its own handle with POSIX semantics, so that a reader of
// the old one keeps it. A lock is LockFileEx on one byte far past any file's data, which keeps it advisory. A watch is
// a change notification, served by a thread of its own. Directories are made without permissions of their own, since
// the user's profile is already the user's alone. The locations are the user's profile and its known folders.
PrFileSystem* prFileWindowsCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
