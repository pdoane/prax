// Files through a file system: the dispatch to its functions, what the interface builds on them, the subtrees of a file
// system.

#include "pr/file.h"

#include "pr/assert.h"
#include "pr/file_backend.h"
#include "pr/file_path.h"
#include "pr/memory.h"
#include "pr/string_ops.h"
#include "pr/thread.h"
#include "pr/utf8.h"

namespace pr_impl {

namespace {

// The caller's callback, which the entries with UTF-8 names are passed on to.
struct EntryFilter {
    PrFileDirectoryEntryFn fn;
    void* PR_NULLABLE context;
};

void filterEntry(void* PR_NULLABLE context, const PrFileDirectoryEntry* entry) {
    const EntryFilter* filter = static_cast<const EntryFilter*>(context);
    if (prUtf8Validate(entry->name) == entry->name.size)
        filter->fn(filter->context, entry);
}

// A directory of another file system, as a file system of its own.
struct FileSubtree : PrFileSystem {
    PrFileSystem* base;
    PrRawString root;
    PrFileSubtreeAccess access;
};

// Writes to `out` the path of the subtree's base that the subtree's `path` names, and returns true, or returns false if
// `path` is not confined to the subtree.
bool subtreePath(PrFileSystem* fs, PrStringView path, PrTextBuffer* out) {
    const FileSubtree* subtree = static_cast<const FileSubtree*>(fs);
    if (!prFilePathIsConfined(path))
        return false;
    prTextBufferAppend(out, prRawStringView(&subtree->root));
    prFilePathAppend(out, path);
    return true;
}

PrFileSystem* subtreeBase(PrFileSystem* fs) {
    return static_cast<FileSubtree*>(fs)->base;
}

bool subtreeWritable(PrFileSystem* fs) {
    return static_cast<FileSubtree*>(fs)->access == PrFileSubtreeAccess_Write;
}

void subtreeDestroy(PrFileSystem* fs) {
    FileSubtree* subtree = static_cast<FileSubtree*>(fs);
    prRawStringReset(&subtree->root);
    prMemoryFree(subtree);
}

const PrBlob* PR_NULLABLE subtreeOpen(PrFileSystem* fs, PrStringView path) {
    PrTextBuffer at{};
    const PrBlob* blob = subtreePath(fs, path, &at) ? prFileOpen(subtreeBase(fs), prTextBufferView(&at)) : nullptr;
    prTextBufferReset(&at);
    return blob;
}

bool subtreeInfo(PrFileSystem* fs, PrStringView path, PrFileInfo* out) {
    PrTextBuffer at{};
    bool read = subtreePath(fs, path, &at) && prFileInfo(subtreeBase(fs), prTextBufferView(&at), out);
    prTextBufferReset(&at);
    return read;
}

bool subtreeSame(PrFileSystem* fs, PrStringView a, PrStringView b) {
    PrTextBuffer first{};
    PrTextBuffer second{};
    bool same = subtreePath(fs, a, &first) && subtreePath(fs, b, &second) &&
        prFileSame(subtreeBase(fs), prTextBufferView(&first), prTextBufferView(&second));
    prTextBufferReset(&first);
    prTextBufferReset(&second);
    return same;
}

bool subtreeWrite(PrFileSystem* fs, PrStringView path, PrByteView bytes, PrFileWriteFlags flags) {
    PrTextBuffer at{};
    bool written = false;
    PrFileSystem* base = subtreeBase(fs);
    if (subtreeWritable(fs) && subtreePath(fs, path, &at) && base->writeFn != nullptr)
        written = base->writeFn(base, prTextBufferView(&at), bytes, flags);
    prTextBufferReset(&at);
    return written;
}

bool subtreeRemove(PrFileSystem* fs, PrStringView path) {
    PrTextBuffer at{};
    bool removed = subtreeWritable(fs) && subtreePath(fs, path, &at) &&
        prFileRemove(subtreeBase(fs), prTextBufferView(&at));
    prTextBufferReset(&at);
    return removed;
}

// Moves, renames or copies, with `op`, the subtree's file at `from` to `to`.
PrStatus subtreeTransfer(PrFileSystem* fs, PrStringView from, PrStringView to,
        PrStatus (*op)(PrFileSystem* fs, PrStringView from, PrStringView to)) {
    PrTextBuffer source{};
    PrTextBuffer target{};
    PrStatus status = PrStatus_NotFound;
    if (subtreePath(fs, from, &source)) {
        if (subtreeWritable(fs) && subtreePath(fs, to, &target))
            status = op(subtreeBase(fs), prTextBufferView(&source), prTextBufferView(&target));
        else
            status = PrStatus_NotAllowed;
    }
    prTextBufferReset(&source);
    prTextBufferReset(&target);
    return status;
}

PrStatus subtreeMove(PrFileSystem* fs, PrStringView from, PrStringView to) {
    return subtreeTransfer(fs, from, to, prFileMove);
}

PrStatus subtreeReplace(PrFileSystem* fs, PrStringView from, PrStringView to) {
    return subtreeTransfer(fs, from, to, prFileReplace);
}

PrStatus subtreeCopy(PrFileSystem* fs, PrStringView from, PrStringView to) {
    return subtreeTransfer(fs, from, to, prFileCopy);
}

bool subtreeDirectoryEachEntry(PrFileSystem* fs, PrStringView path, PrFileDirectoryEntryFn fn, void* PR_NULLABLE context) {
    PrTextBuffer at{};
    bool listed = subtreePath(fs, path, &at) && prFileDirectoryEachEntry(subtreeBase(fs), prTextBufferView(&at), fn, context);
    prTextBufferReset(&at);
    return listed;
}

bool subtreeDirectoryCreate(PrFileSystem* fs, PrStringView path, PrFileDirectoryMode mode) {
    PrTextBuffer at{};
    bool made = subtreeWritable(fs) && subtreePath(fs, path, &at) &&
        prFileDirectoryCreate(subtreeBase(fs), prTextBufferView(&at), mode);
    prTextBufferReset(&at);
    return made;
}

bool subtreeDirectorySync(PrFileSystem* fs, PrStringView path) {
    PrTextBuffer at{};
    bool synced = subtreeWritable(fs) && subtreePath(fs, path, &at) &&
        prFileDirectorySync(subtreeBase(fs), prTextBufferView(&at));
    prTextBufferReset(&at);
    return synced;
}

PrFileWatch* PR_NULLABLE subtreeWatchCreate(PrFileSystem* fs, PrStringView path, PrFileWatchFn fn, void* PR_NULLABLE context) {
    PrTextBuffer at{};
    PrFileWatch* watch = nullptr;
    if (subtreePath(fs, path, &at))
        watch = prFileWatchCreate(subtreeBase(fs), prTextBufferView(&at), fn, context);
    prTextBufferReset(&at);
    return watch;
}

PrStatus subtreeHandleOpen(PrFileSystem* fs, PrStringView path, PrFileAccess access,
        PrFileHandle* PR_NULLABLE* PR_NONNULL out) {
    PrTextBuffer at{};
    PrStatus status = PrStatus_NotFound;
    if (access != PrFileAccess_Read && !subtreeWritable(fs))
        status = PrStatus_NotAllowed;
    else if (subtreePath(fs, path, &at))
        status = prFileHandleOpen(subtreeBase(fs), prTextBufferView(&at), access, out);
    prTextBufferReset(&at);
    return status;
}

// A source of a file: its file system and path.
struct FileSource {
    PrFileSystem* fs;
    PrRawString path;
};

// Completes a read with the part of `blob` that the read asks for. Takes over the caller's reference to `blob`.
void completeWith(PrBlobRead* read, const PrBlob* blob) {
    PrBlobRange range = prBlobReadRange(read);
    if (range.offset == 0 && range.size >= prBlobBytes(blob).size) {
        prBlobReadComplete(read, PrStatus_Ok, blob, 0);
        return;
    }
    const PrBlob* slice = prBlobSlice(blob, range.offset, range.size);
    prBlobRelease(blob);
    prBlobReadComplete(read, PrStatus_Ok, slice, 0);
}

void startFile(void* PR_NULLABLE context, PrBlobRead* read) {
    const FileSource* file = static_cast<const FileSource*>(context);
    const PrBlob* blob = prFileOpen(file->fs, prRawStringView(&file->path));
    if (blob == nullptr)
        prBlobReadComplete(read, PrStatus_Io, nullptr, 0);
    else
        completeWith(read, blob);
}

void releaseFile(void* PR_NULLABLE context) {
    FileSource* file = static_cast<FileSource*>(context);
    prRawStringReset(&file->path);
    prMemoryFree(file);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prFileSystemDestroy(PrFileSystem* PR_NULLABLE fs) {
    if (fs != nullptr)
        fs->destroyFn(fs);
}

PrFileSystem* prFileSystemCreateSubtree(PrFileSystem* fs, PrStringView root, PrFileSubtreeAccess access) {
    PR_ASSERT(access <= PrFileSubtreeAccess_Write);
    FileSubtree* subtree = static_cast<FileSubtree*>(prMemoryAllocZeroed(sizeof(FileSubtree)));
    subtree->destroyFn = subtreeDestroy;
    subtree->openFn = subtreeOpen;
    subtree->infoFn = subtreeInfo;
    subtree->sameFn = subtreeSame;
    subtree->writeFn = subtreeWrite;
    subtree->removeFn = subtreeRemove;
    subtree->moveFn = subtreeMove;
    subtree->replaceFn = subtreeReplace;
    subtree->copyFn = subtreeCopy;
    subtree->directoryEachEntryFn = subtreeDirectoryEachEntry;
    subtree->directoryCreateFn = subtreeDirectoryCreate;
    subtree->directorySyncFn = subtreeDirectorySync;
    subtree->watchCreateFn = subtreeWatchCreate;
    subtree->handleOpenFn = subtreeHandleOpen;
    subtree->base = fs;
    subtree->root = prRawStringCopy(root);
    subtree->access = access;
    return subtree;
}

const PrBlob* PR_NULLABLE prFileOpen(PrFileSystem* fs, PrStringView path) {
    return path.size != 0 && fs->openFn != nullptr ? fs->openFn(fs, path) : nullptr;
}

bool prFileInfo(PrFileSystem* fs, PrStringView path, PrFileInfo* out) {
    if (path.size != 0 && fs->infoFn != nullptr && fs->infoFn(fs, path, out))
        return true;
    *out = PrFileInfo{};
    return false;
}

bool prFileSame(PrFileSystem* fs, PrStringView a, PrStringView b) {
    return a.size != 0 && b.size != 0 && fs->sameFn != nullptr && fs->sameFn(fs, a, b);
}

bool prFileWrite(PrFileSystem* fs, PrStringView path, PrByteView bytes) {
    return path.size != 0 && fs->writeFn != nullptr && fs->writeFn(fs, path, bytes, 0);
}

bool prFileWriteDurable(PrFileSystem* fs, PrStringView path, PrByteView bytes) {
    if (path.size == 0 || fs->writeFn == nullptr || !fs->writeFn(fs, path, bytes, PrFileWriteFlag_Durable))
        return false;
    PrStringView parent = prFilePathParent(path);
    return prFileDirectorySync(fs, parent.size != 0 ? parent : PrStringView("."));
}

bool prFileWritePrivate(PrFileSystem* fs, PrStringView path, PrByteView bytes) {
    return path.size != 0 && fs->writeFn != nullptr && fs->writeFn(fs, path, bytes, PrFileWriteFlag_Private);
}

bool prFileRemove(PrFileSystem* fs, PrStringView path) {
    return path.size != 0 && fs->removeFn != nullptr && fs->removeFn(fs, path);
}

PrStatus prFileMove(PrFileSystem* fs, PrStringView from, PrStringView to) {
    if (from.size == 0 || to.size == 0)
        return PrStatus_NotFound;
    return fs->moveFn != nullptr ? fs->moveFn(fs, from, to) : PrStatus_NotSupported;
}

PrStatus prFileReplace(PrFileSystem* fs, PrStringView from, PrStringView to) {
    if (from.size == 0 || to.size == 0)
        return PrStatus_NotFound;
    return fs->replaceFn != nullptr ? fs->replaceFn(fs, from, to) : PrStatus_NotSupported;
}

PrStatus prFileCopy(PrFileSystem* fs, PrStringView from, PrStringView to) {
    if (from.size == 0 || to.size == 0)
        return PrStatus_NotFound;
    return fs->copyFn != nullptr ? fs->copyFn(fs, from, to) : PrStatus_NotSupported;
}

bool prFileDirectoryEachEntry(PrFileSystem* fs, PrStringView path, PrFileDirectoryEntryFn fn, void* PR_NULLABLE context) {
    if (path.size == 0 || fs->directoryEachEntryFn == nullptr)
        return false;
    EntryFilter filter{fn, context};
    return fs->directoryEachEntryFn(fs, path, filterEntry, &filter);
}

bool prFileDirectoryCreate(PrFileSystem* fs, PrStringView path, PrFileDirectoryMode mode) {
    PR_ASSERT(mode <= PrFileDirectoryMode_Private);
    return path.size != 0 && fs->directoryCreateFn != nullptr && fs->directoryCreateFn(fs, path, mode);
}

bool prFileDirectoryCreateWithSync(PrFileSystem* fs, PrStringView path, PrFileDirectoryMode mode) {
    // The deepest directory of `path` that exists: those below it are the ones that the call makes.
    PrStringView existing = path;
    PrFileInfo info{};
    while (existing.size != 0 && !prFileInfo(fs, existing, &info)) {
        PrStringView parent = prFilePathParent(existing);
        if (parent.size >= existing.size)
            break;
        existing = parent;
    }
    if (!prFileDirectoryCreate(fs, path, mode))
        return false;
    // Each made directory's entry is in its parent, from `path` up to the first that existed.
    for (PrStringView made = path; made.size > existing.size;) {
        PrStringView parent = prFilePathParent(made);
        if (!prFileDirectorySync(fs, parent.size != 0 ? parent : PrStringView(".")))
            return false;
        made = parent;
    }
    return true;
}

bool prFileDirectorySync(PrFileSystem* fs, PrStringView path) {
    return path.size != 0 && fs->directorySyncFn != nullptr && fs->directorySyncFn(fs, path);
}

PrFileWatch* PR_NULLABLE prFileWatchCreate(PrFileSystem* fs, PrStringView path, PrFileWatchFn fn, void* PR_NULLABLE context) {
    if (path.size == 0 || fs->watchCreateFn == nullptr || !prThreadSupported())
        return nullptr;
    return fs->watchCreateFn(fs, path, fn, context);
}

void prFileWatchDestroy(PrFileWatch* PR_NULLABLE watch) {
    if (watch != nullptr)
        watch->destroyFn(watch);
}

PrStatus prFileHandleOpen(PrFileSystem* fs, PrStringView path, PrFileAccess access,
        PrFileHandle* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(access <= PrFileAccess_Create);
    *out = nullptr;
    if (path.size == 0)
        return PrStatus_NotFound;
    PrStatus status = fs->handleOpenFn != nullptr ? fs->handleOpenFn(fs, path, access, out) : PrStatus_NotSupported;
    if (status == PrStatus_Ok)
        (*out)->access = access;
    return status;
}

void prFileHandleClose(PrFileHandle* PR_NULLABLE file) {
    if (file != nullptr)
        file->closeFn(file);
}

bool prFileHandleSize(PrFileHandle* file, uint64_t* out) {
    *out = 0;
    return file->sizeFn != nullptr && file->sizeFn(file, out);
}

bool prFileHandleRead(PrFileHandle* file, uint64_t offset, void* out, size_t capacity, size_t* read) {
    *read = 0;
    return capacity == 0 || (file->readFn != nullptr && file->readFn(file, offset, out, capacity, read));
}

bool prFileHandleWrite(PrFileHandle* file, uint64_t offset, PrByteView bytes) {
    return bytes.size == 0 || (file->writeFn != nullptr && file->writeFn(file, offset, bytes));
}

bool prFileHandleResize(PrFileHandle* file, uint64_t size) {
    return file->resizeFn != nullptr && file->resizeFn(file, size);
}

bool prFileHandleFlush(PrFileHandle* file) {
    return file->flushFn != nullptr && file->flushFn(file);
}

bool prFileHandleBarrier(PrFileHandle* file) {
    return file->barrierFn != nullptr && file->barrierFn(file);
}

PrStatus prFileHandleLock(PrFileHandle* file, PrFileLock lock, bool wait) {
    PR_ASSERT(lock <= PrFileLock_Exclusive);
    // Linux's locks need a handle that can write for an exclusive lock, so no platform takes one without.
    if (lock == PrFileLock_Exclusive && file->access == PrFileAccess_Read)
        return PrStatus_NotAllowed;
    return file->lockFn != nullptr ? file->lockFn(file, lock, wait) : PrStatus_NotSupported;
}

void prFileHandleUnlock(PrFileHandle* file) {
    if (file->unlockFn != nullptr)
        file->unlockFn(file);
}

PrStatus prFileHandleMap(PrFileHandle* file, size_t size, void* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PR_ASSERT(size != 0);
    if (file->access == PrFileAccess_Read)
        return PrStatus_NotAllowed;
    return file->mapFn != nullptr ? file->mapFn(file, size, out) : PrStatus_NotSupported;
}

void prFileHandleUnmap(PrFileHandle* file, void* memory, size_t size) {
    if (file->unmapFn != nullptr)
        file->unmapFn(file, memory, size);
}

PrRawString prFileLocationPath(PrFileSystem* fs, PrFileLocation location) {
    PR_ASSERT(location < PrFileLocation_Count);
    return fs->locationPathFn != nullptr ? fs->locationPathFn(fs, location) : prRawStringNull();
}

PrRawString prFileWorkingDirectory(PrFileSystem* fs) {
    return fs->workingDirectoryFn != nullptr ? fs->workingDirectoryFn(fs) : prRawStringNull();
}

const PrBlobSource* prFileSource(PrFileSystem* fs, PrStringView path) {
    FileSource* file = static_cast<FileSource*>(prMemoryAllocZeroed(sizeof(FileSource)));
    file->fs = fs;
    file->path = prRawStringCopy(path);
    PrBlobSourceDesc desc{.start = startFile, .release = releaseFile, .context = file, .size = kPrBlobSizeUnknown};
    return prBlobSourceCreate(&desc);
}
