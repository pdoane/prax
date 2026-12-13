// The interface that file systems implement. Callers use the functions of pr/file.h, which check their arguments and
// call these. Only file systems include this header.

#pragma once

#include "pr/base.h"
#include "pr/file.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How a file system writes a whole file (PrFileSystem::writeFn).
enum {
    PrFileWriteFlag_Durable = 1 << 0,       // prFileWriteDurable
    PrFileWriteFlag_Private = 1 << 1,       // prFileWritePrivate
};
typedef uint8_t PrFileWriteFlags;

// The functions of a file system, at the start of its state. Each implements the function of pr/file.h that it is named
// for. For a null one, the interface returns false, null, the null string or NotSupported. writeFn writes as
// prFileWrite does; with PrFileWriteFlag_Durable it also flushes the new file before the file takes the name, which the
// interface then syncs the directory of, and with PrFileWriteFlag_Private it makes the file readable and writable by
// its owner alone. directoryEachEntryFn may pass names that are not UTF-8, which the interface skips. A path that
// reaches a function is never empty.
struct PrFileSystem {
    void (*destroyFn)(PrFileSystem* fs);
    const PrBlob* PR_NULLABLE (*PR_NULLABLE openFn)(PrFileSystem* fs, PrStringView path);
    bool (*PR_NULLABLE infoFn)(PrFileSystem* fs, PrStringView path, PrFileInfo* out);
    bool (*PR_NULLABLE sameFn)(PrFileSystem* fs, PrStringView a, PrStringView b);
    bool (*PR_NULLABLE writeFn)(PrFileSystem* fs, PrStringView path, PrByteView bytes, PrFileWriteFlags flags);
    bool (*PR_NULLABLE removeFn)(PrFileSystem* fs, PrStringView path);
    PrStatus (*PR_NULLABLE moveFn)(PrFileSystem* fs, PrStringView from, PrStringView to);
    PrStatus (*PR_NULLABLE replaceFn)(PrFileSystem* fs, PrStringView from, PrStringView to);
    PrStatus (*PR_NULLABLE copyFn)(PrFileSystem* fs, PrStringView from, PrStringView to);
    bool (*PR_NULLABLE directoryEachEntryFn)(PrFileSystem* fs, PrStringView path, PrFileDirectoryEntryFn fn,
        void* PR_NULLABLE context);
    bool (*PR_NULLABLE directoryCreateFn)(PrFileSystem* fs, PrStringView path, PrFileDirectoryMode mode);
    bool (*PR_NULLABLE directorySyncFn)(PrFileSystem* fs, PrStringView path);
    PrFileWatch* PR_NULLABLE (*PR_NULLABLE watchCreateFn)(PrFileSystem* fs, PrStringView path, PrFileWatchFn fn,
        void* PR_NULLABLE context);
    PrStatus (*PR_NULLABLE handleOpenFn)(PrFileSystem* fs, PrStringView path, PrFileAccess access,
        PrFileHandle* PR_NULLABLE* PR_NONNULL out);
    PrRawString (*PR_NULLABLE locationPathFn)(PrFileSystem* fs, PrFileLocation location);
    PrRawString (*PR_NULLABLE workingDirectoryFn)(PrFileSystem* fs);
};

// The functions of an open file, at the start of its state. Each implements the function of pr/file.h that it is named
// for. A null one fails.
struct PrFileHandle {
    void (*closeFn)(PrFileHandle* file);
    bool (*PR_NULLABLE sizeFn)(PrFileHandle* file, uint64_t* out);
    bool (*PR_NULLABLE readFn)(PrFileHandle* file, uint64_t offset, void* out, size_t capacity, size_t* read);
    bool (*PR_NULLABLE writeFn)(PrFileHandle* file, uint64_t offset, PrByteView bytes);
    bool (*PR_NULLABLE resizeFn)(PrFileHandle* file, uint64_t size);
    bool (*PR_NULLABLE flushFn)(PrFileHandle* file);
    bool (*PR_NULLABLE barrierFn)(PrFileHandle* file);
    PrStatus (*PR_NULLABLE lockFn)(PrFileHandle* file, PrFileLock lock, bool wait);
    void (*PR_NULLABLE unlockFn)(PrFileHandle* file);
    PrStatus (*PR_NULLABLE mapFn)(PrFileHandle* file, size_t size, void* PR_NULLABLE* PR_NONNULL out);
    void (*PR_NULLABLE unmapFn)(PrFileHandle* file, void* memory, size_t size);
    PrFileAccess access;            // how the handle was opened, which prFileHandleOpen sets
};

// The functions of a watch, at the start of its state.
struct PrFileWatch {
    void (*destroyFn)(PrFileWatch* watch);
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
