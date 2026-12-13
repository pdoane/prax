// The file system of the Unix-like systems and the web, through POSIX.

#pragma once

#include "pr/base.h"
#include "pr/file.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the system's file system, through POSIX. It maps files with mmap. A whole file is written to a file beside
// it, which a rename puts in its place. Flushes use F_FULLFSYNC on Apple's systems, and barriers F_BARRIERFSYNC, each
// falling back to fsync where the file system lacks it. Locks are flock locks, which a table of the process's own makes
// exclusive between the process's handles too, as flock does not on the web or on Linux's NFS. A watch is inotify on
// Linux and a kqueue on Apple's systems, each served by a thread of its own; elsewhere there are none. The locations
// follow the XDG base directories, or Apple's directories of the user's Library.
PrFileSystem* prFilePosixCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
