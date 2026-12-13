// The Windows file system.

#include "pr/file_windows.h"

#include "pr/file_backend.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/thread.h"
#include "pr/windows_string.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

namespace pr_impl {

namespace {

// A watch on a directory: the change notification of the directory, the event that stops the thread, and the thread.
// The thread waits on both.
struct Watch : PrFileWatch {
    PrThread thread;
    HANDLE change;
    HANDLE stop;
    PrFileWatchFn fn;
    void* PR_NULLABLE context;
};

// An open file handle: its Windows handle, and whether it holds the file's lock.
struct Handle : PrFileHandle {
    HANDLE file;
    bool locked;
};

// The byte offset that a file lock covers (prFileHandleLock). A Windows lock blocks other handles' reads and writes of
// the bytes it covers, so the lock covers one byte far past any file's data, which keeps it advisory.
constexpr DWORD kLockOffsetHigh = 0x7FFFFFFF;
constexpr DWORD kLockOffsetLow = 0xFFFFFFFE;

// The most bytes that one ReadFile or WriteFile call transfers.
constexpr size_t kChunk = 0x40000000;

// Returns an OVERLAPPED that positions a read or write at `offset`.
OVERLAPPED at(uint64_t offset) {
    OVERLAPPED overlapped{};
    overlapped.Offset = DWORD(offset);
    overlapped.OffsetHigh = DWORD(offset >> 32);
    return overlapped;
}

// Unmaps the bytes of a blob of a mapped file.
void unmap(void* PR_NULLABLE, PrByteView bytes) {
    UnmapViewOfFile(bytes.data);
}

// Counts the files that writes have made beside the files that they replace, so that two writes of one process never
// share one.
volatile LONG writes = 0;

// Returns the NUL-terminated `wide` as UTF-8, or the null string if it is empty or is not valid UTF-16.
PrRawString narrow(const wchar_t* wide) {
    size_t units = size_t(lstrlenW(wide));
    return units != 0 ? prWindowsNarrowToRawString(wide, uint32_t(units)) : prRawStringNull();
}

// Returns the directory that the environment variable `name` holds, as UTF-8, or the null string if it holds none.
PrRawString directoryOf(const wchar_t* name) {
    wchar_t* value = nullptr;
    size_t count = 0;
    if (_wdupenv_s(&value, &count, name) != 0 || value == nullptr)
        return prRawStringNull();
    PrRawString directory = narrow(value);
    free(value);
    return directory;
}

// Returns what the attributes, size and time of last write that Windows records describe.
PrFileInfo infoOf(DWORD attributes, DWORD sizeHigh, DWORD sizeLow, FILETIME written) {
    uint64_t ticks = uint64_t(written.dwHighDateTime) << 32 | written.dwLowDateTime;
    PrFileInfo info{};
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        info.kind = PrFileKind_Directory;
    } else if ((attributes & FILE_ATTRIBUTE_DEVICE) != 0) {
        info.kind = PrFileKind_Other;
    } else {
        info.kind = PrFileKind_Regular;
        info.size = uint64_t(sizeHigh) << 32 | sizeLow;
    }
    info.modified = prTimeSystemFromWindowsFileTime(ticks);
    return info;
}

// Gives the open `file` the NUL-terminated name `target`, in place of any file there. The file that was there goes as a
// file that is removed does, so a handle open on it that shares deletion does not stop the rename. A file system that
// does not offer that falls back to a rename that only a file without open handles yields to.
bool renameOver(HANDLE file, const wchar_t* target) {
    size_t length = size_t(lstrlenW(target));
    size_t size = offsetof(FILE_RENAME_INFO, FileName) + (length + 1) * sizeof(wchar_t);
    FILE_RENAME_INFO* info = static_cast<FILE_RENAME_INFO*>(calloc(1, size));
    if (info == nullptr)
        return false;
    info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    info->FileNameLength = DWORD(length * sizeof(wchar_t));
    prMemCopy(info->FileName, target, (length + 1) * sizeof(wchar_t));
    bool renamed = SetFileInformationByHandle(file, FileRenameInfoEx, info, DWORD(size)) != 0;
    DWORD error = renamed ? ERROR_SUCCESS : GetLastError();
    if (!renamed && (error == ERROR_INVALID_PARAMETER || error == ERROR_NOT_SUPPORTED)) {
        info->Flags = 0;
        info->ReplaceIfExists = TRUE;
        renamed = SetFileInformationByHandle(file, FileRenameInfo, info, DWORD(size)) != 0;
    }
    free(info);
    return renamed;
}

// Returns true if the NUL-terminated `path` names a regular file. Returns false if it names nothing, a directory or a
// device.
bool isRegular(const wchar_t* path) {
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) == 0;
}

// Returns true if the NUL-terminated `path` names anything.
bool exists(const wchar_t* path) {
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

// Returns the status of a move or a copy that failed with `error`.
PrStatus failureOf(DWORD error) {
    return error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS ? PrStatus_NotAllowed : PrStatus_Io;
}

// Copies the regular file `from` to `to`, a path that names nothing. Removes any part of a copy that fails. Windows
// copies the time of the last change with the contents.
PrStatus copyTo(const wchar_t* from, const wchar_t* to) {
    if (CopyFileExW(from, to, nullptr, nullptr, nullptr, COPY_FILE_FAIL_IF_EXISTS))
        return PrStatus_Ok;
    // A copy that failed because a file is at `to` made nothing to remove.
    PrStatus status = failureOf(GetLastError());
    if (status != PrStatus_NotAllowed)
        DeleteFileW(to);
    return status;
}

// Moves the regular file `from` to `to`, a path that names nothing. On one volume, the move is a rename. Across
// volumes, the move is a copy, and the original is removed after the copy.
PrStatus moveTo(const wchar_t* from, const wchar_t* to) {
    // Without MOVEFILE_REPLACE_EXISTING, a file at `to` stops the move. Without MOVEFILE_COPY_ALLOWED, a move to
    // another volume fails. The copy below makes that move, so that a failed copy leaves the original.
    if (MoveFileExW(from, to, 0))
        return PrStatus_Ok;
    DWORD error = GetLastError();
    if (error != ERROR_NOT_SAME_DEVICE)
        return failureOf(error);
    PrStatus copied = copyTo(from, to);
    if (copied != PrStatus_Ok)
        return copied;
    if (DeleteFileW(from))
        return PrStatus_Ok;
    // The original stays, so the copy goes, and the file is where it was.
    DeleteFileW(to);
    return PrStatus_Io;
}

// Runs `op` with `from` and `to` as wide paths. `from` names a regular file, and `to` names nothing.
PrStatus withPaths(PrStringView from, PrStringView to, PrStatus (*op)(const wchar_t* from, const wchar_t* to)) {
    wchar_t* source = prWindowsWidenCopy(from, nullptr);
    wchar_t* target = prWindowsWidenCopy(to, nullptr);
    PrStatus status = PrStatus_NotFound;
    if (source != nullptr && target != nullptr && isRegular(source))
        status = exists(target) ? PrStatus_NotAllowed : op(source, target);
    prMemoryFree(source);
    prMemoryFree(target);
    return status;
}

void runWatch(void* PR_NULLABLE context) {
    Watch* watch = static_cast<Watch*>(context);
    HANDLE handles[2] = {watch->stop, watch->change};
    for (;;) {
        DWORD woken = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (woken != WAIT_OBJECT_0 + 1)
            return;
        watch->fn(watch->context);
        if (!FindNextChangeNotification(watch->change))
            return;
    }
}

void destroy(PrFileSystem* fs) {
    prMemoryFree(fs);
}

const PrBlob* PR_NULLABLE openFile(PrFileSystem*, PrStringView path) {
    wchar_t* wide = prWindowsWidenCopy(path, nullptr);
    if (wide == nullptr)
        return nullptr;
    // A directory does not open without FILE_FLAG_BACKUP_SEMANTICS, so only files reach the checks below.
    HANDLE file = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    prMemoryFree(wide);
    if (file == INVALID_HANDLE_VALUE)
        return nullptr;
    LARGE_INTEGER size;
    const PrBlob* blob = nullptr;
    bool sized = GetFileType(file) == FILE_TYPE_DISK && GetFileSizeEx(file, &size);
    // An empty file has nothing to map.
    if (sized && size.QuadPart == 0)
        blob = prBlobCopy(PrByteView{});
    if (sized && size.QuadPart > 0 && uint64_t(size.QuadPart) <= SIZE_MAX) {
        HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (mapping != nullptr) {
            // The view keeps the mapping object alive, so neither handle outlives this call.
            void* data = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
            if (data != nullptr)
                blob = prBlobCreate(PrByteView{static_cast<const uint8_t*>(data), size_t(size.QuadPart)}, unmap, nullptr);
            CloseHandle(mapping);
        }
    }
    CloseHandle(file);
    return blob;
}

bool info(PrFileSystem*, PrStringView path, PrFileInfo* out) {
    *out = PrFileInfo{};
    wchar_t* wide = prWindowsWidenCopy(path, nullptr);
    if (wide == nullptr)
        return false;
    WIN32_FILE_ATTRIBUTE_DATA data;
    bool found = GetFileAttributesExW(wide, GetFileExInfoStandard, &data) != 0;
    prMemoryFree(wide);
    if (found)
        *out = infoOf(data.dwFileAttributes, data.nFileSizeHigh, data.nFileSizeLow, data.ftLastWriteTime);
    return found;
}

bool same(PrFileSystem*, PrStringView a, PrStringView b) {
    BY_HANDLE_FILE_INFORMATION found[2];
    PrStringView paths[2] = {a, b};
    for (int i = 0; i < 2; ++i) {
        wchar_t* wide = prWindowsWidenCopy(paths[i], nullptr);
        if (wide == nullptr)
            return false;
        // No access is asked for, which reads what the file system records, and a directory opens only with backup
        // semantics.
        DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
        HANDLE file = CreateFileW(wide, 0, share, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        prMemoryFree(wide);
        if (file == INVALID_HANDLE_VALUE)
            return false;
        bool read = GetFileInformationByHandle(file, &found[i]) != 0;
        CloseHandle(file);
        if (!read)
            return false;
    }
    return found[0].dwVolumeSerialNumber == found[1].dwVolumeSerialNumber &&
        found[0].nFileIndexHigh == found[1].nFileIndexHigh && found[0].nFileIndexLow == found[1].nFileIndexLow;
}

bool directoryEachEntry(PrFileSystem*, PrStringView path, PrFileDirectoryEntryFn fn, void* PR_NULLABLE context) {
    wchar_t* wide = prWindowsWidenCopy(path, nullptr);
    if (wide == nullptr)
        return false;
    // The pattern is the directory followed by a separator and a wildcard.
    size_t length = size_t(lstrlenW(wide));
    wchar_t* pattern = static_cast<wchar_t*>(malloc((length + 3) * sizeof(wchar_t)));
    if (pattern == nullptr) {
        prMemoryFree(wide);
        return false;
    }
    _snwprintf_s(pattern, length + 3, _TRUNCATE, L"%s\\*", wide);
    prMemoryFree(wide);
    WIN32_FIND_DATAW data;
    HANDLE find = FindFirstFileExW(pattern, FindExInfoBasic, &data, FindExSearchNameMatch, nullptr,
        FIND_FIRST_EX_LARGE_FETCH);
    free(pattern);
    if (find == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND;
    do {
        const wchar_t* name = data.cFileName;
        if (name[0] == L'.' && (name[1] == 0 || (name[1] == L'.' && name[2] == 0)))
            continue;
        PrRawString utf8 = narrow(name);
        if (prRawStringIsNull(&utf8))
            continue;
        PrFileDirectoryEntry entry{
            .name = prRawStringView(&utf8),
            .info = infoOf(data.dwFileAttributes, data.nFileSizeHigh, data.nFileSizeLow, data.ftLastWriteTime),
        };
        fn(context, &entry);
        prRawStringReset(&utf8);
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return true;
}

// A file takes the access of its directory, so a private file is as private as the directory that holds it.
bool writeFile(PrFileSystem*, PrStringView path, PrByteView bytes, PrFileWriteFlags flags) {
    wchar_t* target = prWindowsWidenCopy(path, nullptr);
    if (target == nullptr)
        return false;
    // The bytes go to a file in the same directory, which takes the path's name once it is complete.
    size_t length = size_t(lstrlenW(target));
    size_t capacity = length + 64;
    wchar_t* temporary = static_cast<wchar_t*>(malloc(capacity * sizeof(wchar_t)));
    if (temporary == nullptr) {
        prMemoryFree(target);
        return false;
    }
    _snwprintf_s(temporary, capacity, _TRUNCATE, L"%s.%lu.%u.tmp", target, GetCurrentProcessId(),
        unsigned(InterlockedIncrement(&writes)));
    bool written = false;
    HANDLE file = CreateFileW(temporary, GENERIC_WRITE | DELETE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        written = true;
        size_t done = 0;
        while (done < bytes.size) {
            DWORD chunk = bytes.size - done > 0x40000000 ? 0x40000000 : DWORD(bytes.size - done);
            DWORD wrote = 0;
            if (!WriteFile(file, bytes.data + done, chunk, &wrote, nullptr) || wrote == 0) {
                written = false;
                break;
            }
            done += wrote;
        }
        // A rename can reach the disk before the bytes, which would leave an empty file under the name.
        written = written && ((flags & PrFileWriteFlag_Durable) == 0 || FlushFileBuffers(file) != 0);
        written = written && renameOver(file, target);
        written = CloseHandle(file) && written;
        if (!written)
            DeleteFileW(temporary);
    }
    free(temporary);
    prMemoryFree(target);
    return written;
}

bool removeFile(PrFileSystem*, PrStringView path) {
    wchar_t* wide = prWindowsWidenCopy(path, nullptr);
    if (wide == nullptr)
        return false;
    DWORD attributes = GetFileAttributesW(wide);
    bool directory = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    bool removed = (directory ? RemoveDirectoryW(wide) : DeleteFileW(wide)) != 0;
    prMemoryFree(wide);
    return removed;
}

// Returns the size of the start of the `length` units at `path` that names no directory to make: the server and share
// of a UNC path, after the device prefix (\\?\ or \\.\) of one, or a drive after the device prefix of one. Returns zero
// for any other path.
size_t unmadeSize(const wchar_t* path, size_t length) {
    auto separator = [](wchar_t c) { return c == L'/' || c == L'\\'; };
    // Returns where the part at `at` ends, past the separator after it.
    auto pastPart = [&](size_t at) {
        while (at < length && !separator(path[at]))
            ++at;
        return at < length ? at + 1 : at;
    };
    if (length < 2 || !separator(path[0]) || !separator(path[1]))
        return 0;
    size_t at = 2;
    if (length >= 4 && (path[2] == L'?' || path[2] == L'.') && separator(path[3])) {
        at = 4;
        bool unc = length >= 8 && (path[4] == L'U' || path[4] == L'u') && (path[5] == L'N' || path[5] == L'n') &&
            (path[6] == L'C' || path[6] == L'c') && separator(path[7]);
        if (!unc)
            return pastPart(at);
        at = 8;
    }
    return pastPart(pastPart(at));
}

// The user's profile, where applications keep their data, is already the user's alone, so `mode` changes nothing.
bool directoryCreate(PrFileSystem*, PrStringView path, PrFileDirectoryMode) {
    wchar_t* wide = prWindowsWidenCopy(path, nullptr);
    if (wide == nullptr)
        return false;
    // Each directory from the root down is made, so that a parent exists before its child. A drive's root exists, and
    // making it fails, which the loop allows. A server, a share and a device prefix are not directories, and making
    // them fails otherwise, so the loop starts past them.
    size_t length = size_t(lstrlenW(wide));
    for (size_t i = unmadeSize(wide, length) + 1; i <= length; ++i) {
        if (i != length && wide[i] != L'/' && wide[i] != L'\\')
            continue;
        wchar_t saved = wide[i];
        wide[i] = 0;
        if (!CreateDirectoryW(wide, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS &&
                GetLastError() != ERROR_ACCESS_DENIED) {
            prMemoryFree(wide);
            return false;
        }
        wide[i] = saved;
    }
    DWORD attributes = GetFileAttributesW(wide);
    prMemoryFree(wide);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

PrStatus moveFile(PrFileSystem*, PrStringView from, PrStringView to) {
    return withPaths(from, to, moveTo);
}

PrStatus replaceFile(PrFileSystem*, PrStringView from, PrStringView to) {
    wchar_t* source = prWindowsWidenCopy(from, nullptr);
    wchar_t* target = prWindowsWidenCopy(to, nullptr);
    PrStatus status = PrStatus_NotFound;
    if (source != nullptr && target != nullptr && isRegular(source)) {
        DWORD flags = MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH;
        status = MoveFileExW(source, target, flags) ? PrStatus_Ok : PrStatus_Io;
    }
    prMemoryFree(source);
    prMemoryFree(target);
    return status;
}

PrStatus copyFile(PrFileSystem*, PrStringView from, PrStringView to) {
    return withPaths(from, to, copyTo);
}

bool directorySync(PrFileSystem*, PrStringView path) {
    wchar_t* wide = prWindowsWidenCopy(path, nullptr);
    if (wide == nullptr)
        return false;
    // A directory opens only with FILE_FLAG_BACKUP_SEMANTICS, and can be flushed only if it is open for writing.
    HANDLE directory = CreateFileW(wide, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE |
        FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    prMemoryFree(wide);
    if (directory == INVALID_HANDLE_VALUE)
        return false;
    // A file system that cannot flush a directory, as FAT and network shares may not, keeps its entries as well as it
    // can without one, so there is nothing more to do there.
    bool synced = FlushFileBuffers(directory) != 0;
    DWORD error = synced ? ERROR_SUCCESS : GetLastError();
    CloseHandle(directory);
    return synced || error == ERROR_INVALID_FUNCTION || error == ERROR_NOT_SUPPORTED;
}

void handleClose(PrFileHandle* handle);
bool handleSize(PrFileHandle* handle, uint64_t* out);
bool handleRead(PrFileHandle* handle, uint64_t offset, void* out, size_t capacity, size_t* read);
bool handleWrite(PrFileHandle* handle, uint64_t offset, PrByteView bytes);
bool handleResize(PrFileHandle* handle, uint64_t size);
bool handleFlush(PrFileHandle* handle);
bool handleBarrier(PrFileHandle* handle);
PrStatus handleLock(PrFileHandle* handle, PrFileLock lock, bool wait);
void handleUnlock(PrFileHandle* handle);
PrStatus handleMap(PrFileHandle* handle, size_t size, void* PR_NULLABLE* PR_NONNULL out);
void handleUnmap(PrFileHandle* handle, void* memory, size_t size);

PrStatus handleOpen(PrFileSystem*, PrStringView path, PrFileAccess access, PrFileHandle* PR_NULLABLE* PR_NONNULL out) {
    wchar_t* wide = prWindowsWidenCopy(path, nullptr);
    if (wide == nullptr)
        return PrStatus_NotFound;
    DWORD rights = access == PrFileAccess_Read ? GENERIC_READ : GENERIC_READ | GENERIC_WRITE;
    DWORD disposition = access == PrFileAccess_Create ? OPEN_ALWAYS : OPEN_EXISTING;
    // Without FILE_FLAG_BACKUP_SEMANTICS a directory does not open, so only files and devices reach the check below.
    HANDLE handle = CreateFileW(wide, rights, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    prMemoryFree(wide);
    if (handle == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            return PrStatus_NotFound;
        // A directory, which opens only with FILE_FLAG_BACKUP_SEMANTICS, is refused as access is.
        if (error == ERROR_ACCESS_DENIED || error == ERROR_WRITE_PROTECT)
            return PrStatus_NotAllowed;
        return PrStatus_Io;
    }
    if (GetFileType(handle) != FILE_TYPE_DISK) {
        CloseHandle(handle);
        return PrStatus_WrongType;
    }
    Handle* file = static_cast<Handle*>(prMemoryAllocZeroed(sizeof(Handle)));
    file->closeFn = handleClose;
    file->sizeFn = handleSize;
    file->readFn = handleRead;
    file->writeFn = handleWrite;
    file->resizeFn = handleResize;
    file->flushFn = handleFlush;
    file->barrierFn = handleBarrier;
    file->lockFn = handleLock;
    file->unlockFn = handleUnlock;
    file->mapFn = handleMap;
    file->unmapFn = handleUnmap;
    file->file = handle;
    *out = file;
    return PrStatus_Ok;
}

void handleClose(PrFileHandle* handle) {
    Handle* file = static_cast<Handle*>(handle);
    // Windows releases the locks of a closed handle only after a delay, so a waiter would stall without this.
    handleUnlock(file);
    CloseHandle(file->file);
    prMemoryFree(file);
}

bool handleSize(PrFileHandle* handle, uint64_t* out) {
    Handle* file = static_cast<Handle*>(handle);
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file->file, &size))
        return false;
    *out = uint64_t(size.QuadPart);
    return true;
}

bool handleRead(PrFileHandle* handle, uint64_t offset, void* out, size_t capacity, size_t* read) {
    Handle* file = static_cast<Handle*>(handle);
    size_t done = 0;
    bool ok = true;
    while (done < capacity) {
        DWORD chunk = capacity - done > kChunk ? DWORD(kChunk) : DWORD(capacity - done);
        DWORD got = 0;
        OVERLAPPED overlapped = at(offset + done);
        // A read that starts at or past the end of the file fails with ERROR_HANDLE_EOF.
        if (!ReadFile(file->file, static_cast<uint8_t*>(out) + done, chunk, &got, &overlapped)) {
            ok = GetLastError() == ERROR_HANDLE_EOF;
            break;
        }
        if (got == 0)
            break;
        done += got;
    }
    *read = done;
    return ok;
}

bool handleWrite(PrFileHandle* handle, uint64_t offset, PrByteView bytes) {
    Handle* file = static_cast<Handle*>(handle);
    size_t done = 0;
    while (done < bytes.size) {
        DWORD chunk = bytes.size - done > kChunk ? DWORD(kChunk) : DWORD(bytes.size - done);
        DWORD wrote = 0;
        OVERLAPPED overlapped = at(offset + done);
        if (!WriteFile(file->file, bytes.data + done, chunk, &wrote, &overlapped) || wrote == 0)
            return false;
        done += wrote;
    }
    return true;
}

bool handleResize(PrFileHandle* handle, uint64_t size) {
    Handle* file = static_cast<Handle*>(handle);
    FILE_END_OF_FILE_INFO end{};
    end.EndOfFile.QuadPart = LONGLONG(size);
    return SetFileInformationByHandle(file->file, FileEndOfFileInfo, &end, sizeof(end)) != 0;
}

bool handleFlush(PrFileHandle* handle) {
    Handle* file = static_cast<Handle*>(handle);
    return FlushFileBuffers(file->file) != 0;
}

bool handleBarrier(PrFileHandle* handle) {
    Handle* file = static_cast<Handle*>(handle);
    // Windows has no barrier that is cheaper than a flush.
    return FlushFileBuffers(file->file) != 0;
}

PrStatus handleLock(PrFileHandle* handle, PrFileLock lock, bool wait) {
    Handle* file = static_cast<Handle*>(handle);
    // A second lock by the same handle would wait on its first, so release a held lock before locking again.
    handleUnlock(file);
    DWORD flags = (lock == PrFileLock_Exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0) | (wait ? 0 : LOCKFILE_FAIL_IMMEDIATELY);
    OVERLAPPED overlapped{};
    overlapped.Offset = kLockOffsetLow;
    overlapped.OffsetHigh = kLockOffsetHigh;
    file->locked = LockFileEx(file->file, flags, 0, 1, 0, &overlapped) != 0;
    if (file->locked)
        return PrStatus_Ok;
    DWORD error = GetLastError();
    if (error == ERROR_LOCK_VIOLATION)
        return PrStatus_InvalidState;
    return error == ERROR_NOT_SUPPORTED || error == ERROR_INVALID_FUNCTION ? PrStatus_NotSupported : PrStatus_Io;
}

void handleUnlock(PrFileHandle* handle) {
    Handle* file = static_cast<Handle*>(handle);
    if (!file->locked)
        return;
    OVERLAPPED overlapped{};
    overlapped.Offset = kLockOffsetLow;
    overlapped.OffsetHigh = kLockOffsetHigh;
    UnlockFileEx(file->file, 0, 1, 0, &overlapped);
    file->locked = false;
}

PrStatus handleMap(PrFileHandle* handle, size_t size, void* PR_NULLABLE* PR_NONNULL out) {
    Handle* file = static_cast<Handle*>(handle);
    // A mapping of a file smaller than its size grows the file to it. The view keeps the mapping open once its handle
    // closes.
    uint64_t bytes = size;
    HANDLE mapping = CreateFileMappingW(file->file, nullptr, PAGE_READWRITE, DWORD(bytes >> 32), DWORD(bytes), nullptr);
    if (mapping == nullptr)
        return PrStatus_Io;
    void* memory = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, size);
    CloseHandle(mapping);
    if (memory == nullptr)
        return PrStatus_Io;
    *out = memory;
    return PrStatus_Ok;
}

void handleUnmap(PrFileHandle*, void* memory, size_t) {
    UnmapViewOfFile(memory);
}

void watchDestroy(PrFileWatch* watched);

PrFileWatch* PR_NULLABLE watchCreate(PrFileSystem*, PrStringView path, PrFileWatchFn fn, void* PR_NULLABLE context) {
    wchar_t* wide = prWindowsWidenCopy(path, nullptr);
    if (wide == nullptr)
        return nullptr;
    // The name filters cover files that are added, removed and renamed. The last write and size filters cover files
    // that are written in place.
    DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE |
        FILE_NOTIFY_CHANGE_SIZE;
    HANDLE change = FindFirstChangeNotificationW(wide, FALSE, filter);
    prMemoryFree(wide);
    if (change == INVALID_HANDLE_VALUE)
        return nullptr;
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stop == nullptr) {
        FindCloseChangeNotification(change);
        return nullptr;
    }
    Watch* watch = static_cast<Watch*>(prMemoryAllocZeroed(sizeof(Watch)));
    watch->destroyFn = watchDestroy;
    watch->change = change;
    watch->stop = stop;
    watch->fn = fn;
    watch->context = context;
    prThreadStart(&watch->thread, runWatch, watch);
    return watch;
}

void watchDestroy(PrFileWatch* watched) {
    Watch* watch = static_cast<Watch*>(watched);
    SetEvent(watch->stop);
    prThreadJoin(&watch->thread);
    FindCloseChangeNotification(watch->change);
    CloseHandle(watch->stop);
    prMemoryFree(watch);
}

PrRawString locationPath(PrFileSystem*, PrFileLocation location) {
    switch (location) {
        case PrFileLocation_Home:
            return directoryOf(L"USERPROFILE");
        case PrFileLocation_Cache:
            return directoryOf(L"LOCALAPPDATA");
        case PrFileLocation_Data:
            return directoryOf(L"APPDATA");
        case PrFileLocation_Temporary:
            return directoryOf(L"TEMP");
        default:
            return prRawStringNull();
    }
}

PrRawString workingDirectory(PrFileSystem*) {
    DWORD count = GetCurrentDirectoryW(0, nullptr);
    if (count == 0)
        return prRawStringNull();
    wchar_t* wide = static_cast<wchar_t*>(malloc(size_t(count) * sizeof(wchar_t)));
    if (wide == nullptr)
        return prRawStringNull();
    // The directory can change between the two calls, and a longer one is not written.
    DWORD written = GetCurrentDirectoryW(count, wide);
    PrRawString directory = written != 0 && written < count ? narrow(wide) : prRawStringNull();
    free(wide);
    return directory;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrFileSystem* prFileWindowsCreate(void) {
    PrFileSystem* fs = static_cast<PrFileSystem*>(prMemoryAllocZeroed(sizeof(PrFileSystem)));
    fs->destroyFn = destroy;
    fs->openFn = openFile;
    fs->infoFn = info;
    fs->sameFn = same;
    fs->writeFn = writeFile;
    fs->removeFn = removeFile;
    fs->moveFn = moveFile;
    fs->replaceFn = replaceFile;
    fs->copyFn = copyFile;
    fs->directoryEachEntryFn = directoryEachEntry;
    fs->directoryCreateFn = directoryCreate;
    fs->directorySyncFn = directorySync;
    fs->watchCreateFn = watchCreate;
    fs->handleOpenFn = handleOpen;
    fs->locationPathFn = locationPath;
    fs->workingDirectoryFn = workingDirectory;
    return fs;
}
