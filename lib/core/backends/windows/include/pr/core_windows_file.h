// The Windows backend of files, which maps them with file mapping objects. It serves Windows, and it is the default
// binding of files there.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/byte_view.h"
#include "pr/file.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Returns a blob of the file at the UTF-8 `path`, which it maps, or null if the file cannot be mapped.
PrBlob* PR_NULLABLE prCoreWindowsFileOpen(PrStringView path);

// Reads what the file system records about the file at the UTF-8 `path` into `out`. Returns false if there is no such
// file or it cannot be read.
bool prCoreWindowsFileInfo(PrStringView path, PrFileInfo* out);

// Returns true if the UTF-8 paths `a` and `b` name one file, as prFileSame does: the same file index on the same
// volume.
bool prCoreWindowsFileSame(PrStringView a, PrStringView b);

// Calls `fn` with each entry of the directory at the UTF-8 `path`, as prFileEachEntry does, with names converted to
// UTF-8.
bool prCoreWindowsFileEachEntry(PrStringView path, PrFileEntryFn fn, void* PR_NULLABLE context);

// Write, remove and create as prFileWrite, prFileRemove and prFileCreateDirectory do.
bool prCoreWindowsFileWrite(PrStringView path, PrByteView bytes, bool owned);
bool prCoreWindowsFileRemove(PrStringView path);
bool prCoreWindowsFileCreateDirectory(PrStringView path);

// Implement prFileMove and prFileCopy.
PrStatus prCoreWindowsFileMove(PrStringView from, PrStringView to);
PrStatus prCoreWindowsFileCopy(PrStringView from, PrStringView to);

// Implement prFileWatchCreate and prFileWatchDestroy. Each watch runs a thread of its own.
PrFileWatch* PR_NULLABLE prCoreWindowsFileWatchCreate(PrStringView path, PrFileWatchFn fn, void* PR_NULLABLE context);
void prCoreWindowsFileWatchDestroy(PrFileWatch* watch);

// Return one of the user's directories, and the working directory, as prFileUserDirectory and prFileWorkingDirectory
// do.
PrRawString prCoreWindowsFileUserDirectory(PrFileUserDirectory directory);
PrRawString prCoreWindowsFileWorkingDirectory(void);

// Write and read the process's standard streams as prFileStreamWrite and prFileStreamRead do.
bool prCoreWindowsFileStreamWrite(PrFileStream stream, PrByteView bytes);
size_t prCoreWindowsFileStreamRead(PrFileStream stream, void* out, size_t capacity);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
