// The POSIX file system.

#include "pr/file_posix.h"

#include "pr/assert.h"
#include "pr/file_backend.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/posix_string.h"
#include "pr/random.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__linux__) && !defined(__EMSCRIPTEN__)
#include <poll.h>
#include <sys/inotify.h>
#include <sys/syscall.h>
#elif defined(__APPLE__)
#include <sys/event.h>
#endif

namespace pr_impl {

namespace {

#if defined(__linux__) && !defined(__EMSCRIPTEN__)
// A watch on a directory: the inotify instance that watches the directory, the pipe that stops the thread when it is
// written, and the thread. The thread polls both.
struct Watch : PrFileWatch {
    PrThread thread;
    int notify;
    int stop[2];
    PrFileWatchFn fn;
    void* PR_NULLABLE context;
};
#elif defined(__APPLE__)
// A watch on a directory: the kqueue that watches the descriptor of the directory, and the thread. The queue has a user
// event that stops the thread. The thread waits on the queue.
struct Watch : PrFileWatch {
    PrThread thread;
    int queue;
    int directory;
    PrFileWatchFn fn;
    void* PR_NULLABLE context;
};
#endif

// An open file handle: its descriptor and the kind of lock that it holds.
#if defined(__APPLE__)
// Runs the fcntl command `command` on `fd`, retrying when a signal interrupts it. Returns 0 on success, or the errno of
// the failure.
int retryFcntl(int fd, int command) {
    int result;
    do {
        result = fcntl(fd, command);
    } while (result != 0 && errno == EINTR);
    return result == 0 ? 0 : errno;
}

// Returns true if `error`, from an fcntl command, means that the file system does not support the command, as some
// network volumes do not.
bool unsupported(int error) {
    return error == ENOTSUP || error == EINVAL || error == ENOTTY;
}
#endif

// Runs fsync on `fd`, retrying when a signal interrupts it, and returns true on success.
bool retryFsync(int fd) {
    int result;
    do {
        result = fsync(fd);
    } while (result != 0 && errno == EINTR);
    return result == 0;
}

// Makes the file or directory of `fd` durable, as prFileHandleFlush says, and returns true on success. On Apple
// platforms fsync hands the data to the drive without waiting for its cache, so this uses F_FULLFSYNC. It falls back to
// fsync only on file systems that do not support F_FULLFSYNC. Any other failure, such as an I/O error, is a failure:
// fsync could then succeed and claim data durable that is not.
bool flushFully(int fd) {
#if defined(__APPLE__)
    int error = retryFcntl(fd, F_FULLFSYNC);
    if (error == 0)
        return true;
    if (!unsupported(error))
        return false;
#endif
    return retryFsync(fd);
}

// Orders the writes of `fd`, as prFileHandleBarrier says, and returns true on success. On Apple platforms
// F_BARRIERFSYNC orders the writes without waiting for the drive's cache to empty. Elsewhere this flushes.
bool orderWrites(int fd) {
#if defined(__APPLE__)
    int error = retryFcntl(fd, F_BARRIERFSYNC);
    if (error == 0)
        return true;
    if (!unsupported(error))
        return false;
#endif
    return flushFully(fd);
}

// Unmaps the bytes of a blob of a mapped file.
void unmap(void* PR_NULLABLE, PrByteView bytes) {
    munmap(const_cast<uint8_t*>(bytes.data), bytes.size);
}

// Returns the directory that the XDG base directory variable `xdg` names, or else `suffix` under the user's home.
// Apple's platforms name no such variables.
PrRawString userDirectory(const char* PR_NULLABLE xdg, const char* suffix) {
#if !defined(__APPLE__)
    const char* named = getenv(xdg);
    // The XDG base directory specification ignores a relative path.
    if (named != nullptr && named[0] == '/')
        return prRawStringCopy(PrStringView{named, strlen(named)});
#else
    (void)xdg;
#endif
    const char* home = getenv("HOME");
    if (home == nullptr || home[0] != '/')
        return prRawStringNull();
    PrRawString directory = prRawStringCopy(PrStringView{home, strlen(home)});
    prRawStringAppend(&directory, PrStringView{suffix, strlen(suffix)});
    return directory;
}

// Returns what `status` records, which stat or fstatat read.
PrFileInfo infoOf(const struct stat& status) {
#if defined(__APPLE__)
    const struct timespec& modified = status.st_mtimespec;
#else
    const struct timespec& modified = status.st_mtim;
#endif
    PrFileInfo info{};
    if (S_ISREG(status.st_mode)) {
        info.kind = PrFileKind_Regular;
        info.size = uint64_t(status.st_size);
    } else {
        info.kind = S_ISDIR(status.st_mode) ? PrFileKind_Directory : PrFileKind_Other;
    }
    info.modified = prTimeSystemFromUnix(int64_t(modified.tv_sec), uint32_t(modified.tv_nsec));
    return info;
}

// Returns true if `path` names a regular file, following any links.
bool isRegular(const char* path) {
    struct stat status;
    return stat(path, &status) == 0 && S_ISREG(status.st_mode);
}

// Returns true if `path` names anything, a dangling link included.
bool exists(const char* path) {
    struct stat status;
    return lstat(path, &status) == 0;
}

// Writes all of `size` bytes of `data` to `fd`. Returns false if a write fails.
bool writeAll(int fd, const uint8_t* data, size_t size) {
    while (size != 0) {
        ssize_t wrote = write(fd, data, size);
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote <= 0)
            return false;
        data += wrote;
        size -= size_t(wrote);
    }
    return true;
}

// Flushes the directory that holds `path` to the drive, so that the entry for `path` lasts. Returns true on success.
bool flushParent(const char* path) {
    PrStringView whole{path, strlen(path)};
    size_t slash = prStringFindLastByte(whole, '/');
    char* parent = prPosixStringCopy(slash == whole.size ? PrStringView(".") : prStringHead(whole, slash == 0 ? 1 : slash));
    if (parent == nullptr)
        return false;
    int fd = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    prMemoryFree(parent);
    if (fd < 0)
        return false;
    bool flushed = flushFully(fd);
    close(fd);
    return flushed;
}

// Copies the regular file `from` to `to`, a path that names nothing. Copies the contents, the permissions and the time
// of the last change. If `durable`, the copy and its directory entry reach the drive before the copy succeeds. Removes
// any part of a copy that fails.
PrStatus copyRegular(const char* from, const char* to, bool durable) {
    int source = open(from, O_RDONLY | O_CLOEXEC);
    if (source < 0)
        return errno == ENOENT ? PrStatus_NotFound : PrStatus_Io;
    struct stat status;
    if (fstat(source, &status) != 0 || !S_ISREG(status.st_mode)) {
        close(source);
        return PrStatus_NotFound;
    }
    int target = open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, status.st_mode & 0777);
    if (target < 0) {
        int error = errno;
        close(source);
        return error == EEXIST ? PrStatus_NotAllowed : PrStatus_Io;
    }
    constexpr size_t kChunk = 1u << 20;
    uint8_t* buffer = static_cast<uint8_t*>(malloc(kChunk));
    bool copied = buffer != nullptr;
    while (copied) {
        ssize_t got = read(source, buffer, kChunk);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0) {
            copied = got == 0;
            break;
        }
        copied = writeAll(target, buffer, size_t(got));
    }
    free(buffer);
    close(source);
#if defined(__APPLE__)
    struct timespec times[2] = {status.st_atimespec, status.st_mtimespec};
#else
    struct timespec times[2] = {status.st_atim, status.st_mtim};
#endif
    copied = copied && futimens(target, times) == 0;
    copied = copied && (!durable || flushFully(target));
    copied = close(target) == 0 && copied;
    copied = copied && (!durable || flushParent(to));
    if (!copied)
        unlink(to);
    return copied ? PrStatus_Ok : PrStatus_Io;
}

// Copies the regular file `from` to `to`, as copyRegular does, without waiting for the drive.
PrStatus copyTo(const char* from, const char* to) {
    return copyRegular(from, to, false);
}

// Renames the file `from` to `to`, a path that names nothing, on one volume. Returns 0, or the error that stopped the
// rename.
int renameExclusive(const char* from, const char* to) {
#if defined(__APPLE__)
    if (renamex_np(from, to, RENAME_EXCL) == 0)
        return 0;
    if (errno != ENOTSUP)
        return errno;
#elif defined(__linux__) && defined(SYS_renameat2)
    if (syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, 1u /* RENAME_NOREPLACE */) == 0)
        return 0;
    if (errno != ENOSYS && errno != EINVAL)
        return errno;
#endif
    // A file system without an exclusive rename gets a plain rename. A plain rename would replace a file that was made
    // at `to` after the caller looked for one.
    return rename(from, to) == 0 ? 0 : errno;
}

// Moves the regular file `from` to `to`, a path that names nothing. On one volume, the move is a rename. Across
// volumes, the move is a copy, and the original is removed once the copy is on the drive, so that a crash between them
// leaves both rather than neither.
PrStatus moveTo(const char* from, const char* to) {
    int error = renameExclusive(from, to);
    if (error == 0)
        return PrStatus_Ok;
    if (error != EXDEV)
        return error == EEXIST ? PrStatus_NotAllowed : PrStatus_Io;
    PrStatus copied = copyRegular(from, to, true);
    if (copied != PrStatus_Ok)
        return copied;
    if (unlink(from) == 0)
        return PrStatus_Ok;
    // The original stays, so the copy goes, and the file is where it was.
    unlink(to);
    return PrStatus_Io;
}

// Runs `op` with `from` and `to` as NUL-terminated paths. `from` names a regular file, and `to` names nothing.
PrStatus withPaths(PrStringView from, PrStringView to, PrStatus (*op)(const char* from, const char* to)) {
    char* source = prPosixStringCopy(from);
    char* target = prPosixStringCopy(to);
    PrStatus status = PrStatus_NotFound;
    if (source != nullptr && target != nullptr && isRegular(source))
        status = exists(target) ? PrStatus_NotAllowed : op(source, target);
    prMemoryFree(source);
    prMemoryFree(target);
    return status;
}

#if defined(__linux__) && !defined(__EMSCRIPTEN__)
void runWatch(void* PR_NULLABLE context) {
    Watch* watch = static_cast<Watch*>(context);
    // The events are drained, but their kinds and names are not read. The callback reads the directory again.
    alignas(struct inotify_event) char events[4096];
    for (;;) {
        struct pollfd fds[2] = {
            {.fd = watch->stop[0], .events = POLLIN, .revents = 0}, {.fd = watch->notify, .events = POLLIN, .revents = 0},
        };
        int ready = poll(fds, 2, -1);
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0 || fds[0].revents != 0)
            return;
        if ((fds[1].revents & POLLIN) == 0)
            return;
        bool drained = false;
        while (read(watch->notify, events, sizeof events) > 0)
            drained = true;
        if (drained)
            watch->fn(watch->context);
    }
}
#elif defined(__APPLE__)
// The identity of the user event that stops a watch's thread.
constexpr uintptr_t kStopEvent = 1;

void runWatch(void* PR_NULLABLE context) {
    Watch* watch = static_cast<Watch*>(context);
    for (;;) {
        struct kevent event;
        int got = kevent(watch->queue, nullptr, 0, &event, 1, nullptr);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0 || event.filter == EVFILT_USER)
            return;
        watch->fn(watch->context);
    }
}
#endif

#if defined(__EMSCRIPTEN__)
// Emscripten's file systems, the host's under Node.js and the memory's on a page, lock nothing: their flock succeeds
// whatever other handles hold. A lock there is the process's own table of its handles' locks, which excludes no other
// process. For each locked file, identified by device and inode, the table holds the number of handles that share the
// lock, or whether one handle holds it exclusively.
struct ProcessLock {
    ProcessLock* PR_NULLABLE next;
    dev_t device;
    ino_t inode;
    uint32_t shared;
    bool exclusive;
};

// Emscripten's mappings copy the file, so the process's mappings of a file share memory of the process's own: read from
// the file as the first is made, and written back to it as the last is unmapped. No other process maps the file.
struct ProcessMapping {
    ProcessMapping* PR_NULLABLE next;
    dev_t device;
    ino_t inode;
    void* memory;
    size_t size;
    uint32_t mappings;
};
#endif

struct Handle : PrFileHandle {
    int fd;
#if defined(__EMSCRIPTEN__)
    ProcessLock* PR_NULLABLE held;  // the process's lock table entry for its file, while the handle holds the lock
    PrFileLock lock;                // the kind of lock that the handle holds, while it holds one
#endif
};

#if defined(__EMSCRIPTEN__)
// The table of locks: `mutex` guards it for a build with threads, and `released` wakes the handles that wait for a
// lock. It lives as long as the process.
struct ProcessLocks {
    PrMutex mutex;
    PrCondition released;
    ProcessLock* PR_NULLABLE first = nullptr;
    ProcessMapping* PR_NULLABLE mappings = nullptr;     // the files that the process maps, which `mutex` guards too

    ProcessLocks() {
        prMutexInit(&mutex);
        prConditionInit(&released);
    }
};

ProcessLocks& processLocks() {
    static ProcessLocks table;
    return table;
}

// Returns the lock entry of `file`'s file, creating one if there is none, or null if the file cannot be identified.
// Called with the table's mutex held.
ProcessLock* PR_NULLABLE processLockOf(Handle* file) {
    struct stat info;
    if (fstat(file->fd, &info) != 0)
        return nullptr;
    for (ProcessLock* lock = processLocks().first; lock != nullptr; lock = lock->next) {
        if (lock->device == info.st_dev && lock->inode == info.st_ino)
            return lock;
    }
    ProcessLock* lock = static_cast<ProcessLock*>(prMemoryAllocZeroed(sizeof(ProcessLock)));
    lock->next = processLocks().first;
    lock->device = info.st_dev;
    lock->inode = info.st_ino;
    processLocks().first = lock;
    return lock;
}

// Releases `file`'s hold on its file's lock, and removes the lock entry once no handle holds it. Called with the
// table's mutex held.
void processUnlockHeld(Handle* file) {
    ProcessLock* lock = file->held;
    if (lock == nullptr)
        return;
    file->held = nullptr;
    if (file->lock == PrFileLock_Exclusive)
        lock->exclusive = false;
    else
        --lock->shared;
    prConditionBroadcast(&processLocks().released);
    if (lock->exclusive || lock->shared != 0)
        return;
    for (ProcessLock** link = &processLocks().first; *link != nullptr; link = &(*link)->next) {
        if (*link == lock) {
            *link = lock->next;
            break;
        }
    }
    prMemoryFree(lock);
}

void processUnlock(Handle* file) {
    prMutexLock(&processLocks().mutex);
    processUnlockHeld(file);
    prMutexUnlock(&processLocks().mutex);
}

// Locks `file`'s file with kind `lock`, as prFileHandleLock does, using the process's lock table.
PrStatus processLock(Handle* file, PrFileLock lock, bool wait) {
    prMutexLock(&processLocks().mutex);
    processUnlockHeld(file);
    for (;;) {
        ProcessLock* held = processLockOf(file);
        if (held == nullptr) {
            prMutexUnlock(&processLocks().mutex);
            return PrStatus_Io;
        }
        bool conflicts = held->exclusive || (lock == PrFileLock_Exclusive && held->shared != 0);
        if (!conflicts) {
            if (lock == PrFileLock_Exclusive)
                held->exclusive = true;
            else
                ++held->shared;
            file->held = held;
            file->lock = lock;
            prMutexUnlock(&processLocks().mutex);
            return PrStatus_Ok;
        }
        if (!wait) {
            prMutexUnlock(&processLocks().mutex);
            return PrStatus_InvalidState;
        }
        // In a build without threads, waiting here is a fatal error, since nothing could release the lock meanwhile.
        prConditionWait(&processLocks().released, &processLocks().mutex);
    }
}

#endif

#if defined(__linux__) && !defined(__EMSCRIPTEN__)
// Sets the open file description lock of `type` on the whole of `fd`'s file, waiting for a conflicting one to be
// released if `wait` is true. Returns 0 on success, or the errno of the failure. Such a lock belongs to the open file
// description, as flock's does, but unlike flock it is the server's on a network file system: Linux's NFS emulates
// flock with locks that belong to the process, which two handles in one process share.
int descriptionLock(int fd, short type, bool wait) {
    struct flock region = {};
    region.l_type = type;
    region.l_whence = SEEK_SET;
    int result;
    do {
        result = fcntl(fd, wait ? F_OFD_SETLKW : F_OFD_SETLK, &region);
    } while (result != 0 && errno == EINTR);
    return result == 0 ? 0 : errno;
}
#elif !defined(__EMSCRIPTEN__)
// Sets flock's lock `operation` on `fd`, and returns 0 on success, or the errno of the failure. A flock lock belongs to
// the open file description, and is released when the descriptor is closed.
int descriptionLock(int fd, int operation) {
    int result;
    do {
        result = flock(fd, operation);
    } while (result != 0 && errno == EINTR);
    return result == 0 ? 0 : errno;
}
#endif

void destroy(PrFileSystem* fs) {
    prMemoryFree(fs);
}

const PrBlob* PR_NULLABLE openFile(PrFileSystem*, PrStringView path) {
    char* terminated = prPosixStringCopy(path);
    if (terminated == nullptr)
        return nullptr;
    int fd = open(terminated, O_RDONLY | O_CLOEXEC);
    prMemoryFree(terminated);
    if (fd < 0)
        return nullptr;
    struct stat info;
    const PrBlob* blob = nullptr;
    if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode)) {
        // An empty file has nothing to map.
        if (info.st_size == 0) {
            blob = prBlobCopy(PrByteView{});
        } else {
            void* data = mmap(nullptr, size_t(info.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
            if (data != MAP_FAILED)
                blob = prBlobCreate(PrByteView{static_cast<const uint8_t*>(data), size_t(info.st_size)}, unmap, nullptr);
        }
    }
    close(fd);
    return blob;
}

bool info(PrFileSystem*, PrStringView path, PrFileInfo* out) {
    *out = PrFileInfo{};
    char* terminated = prPosixStringCopy(path);
    if (terminated == nullptr)
        return false;
    struct stat status;
    bool found = stat(terminated, &status) == 0;
    prMemoryFree(terminated);
    if (found)
        *out = infoOf(status);
    return found;
}

bool same(PrFileSystem*, PrStringView a, PrStringView b) {
    struct stat found[2];
    PrStringView paths[2] = {a, b};
    for (int i = 0; i < 2; ++i) {
        char* terminated = prPosixStringCopy(paths[i]);
        if (terminated == nullptr)
            return false;
        bool read = stat(terminated, &found[i]) == 0;
        prMemoryFree(terminated);
        if (!read)
            return false;
    }
    return found[0].st_dev == found[1].st_dev && found[0].st_ino == found[1].st_ino;
}

bool directoryEachEntry(PrFileSystem*, PrStringView path, PrFileDirectoryEntryFn fn, void* PR_NULLABLE context) {
    char* terminated = prPosixStringCopy(path);
    if (terminated == nullptr)
        return false;
    DIR* directory = opendir(terminated);
    prMemoryFree(terminated);
    if (directory == nullptr)
        return false;
    int fd = dirfd(directory);
    while (struct dirent* entry = readdir(directory)) {
        const char* name = entry->d_name;
        if (name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0)))
            continue;
        // An entry that is removed after it is read, or a link that names nothing, is described as None.
        struct stat status;
        PrFileDirectoryEntry described{.name = {name, strlen(name)}};
        if (fstatat(fd, name, &status, 0) == 0)
            described.info = infoOf(status);
        fn(context, &described);
    }
    closedir(directory);
    return true;
}

// Creates a file named after `target` that no other write uses, writing its name to `temporary`, and returns its
// descriptor, or -1. A private file is its owner's alone. Any other takes the mode of the file at `target`, or, if
// there is none, the mode that the umask leaves a new file.
int createTemporary(const char* target, char* temporary, size_t capacity, bool owned) {
    struct stat replaced;
    bool replacing = stat(target, &replaced) == 0 && S_ISREG(replaced.st_mode);
    for (uint32_t attempt = 0; attempt < 16; ++attempt) {
        uint64_t suffix = 0;
        prRandomBytes(&suffix, sizeof(suffix));
        snprintf(temporary, capacity, "%s.%016llx", target, static_cast<unsigned long long>(suffix));
        int fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, owned ? 0600 : 0666);
        if (fd < 0 && errno == EEXIST)
            continue;
        mode_t mode = owned ? 0600 : replaced.st_mode & 07777;
        if (fd >= 0 && (owned || replacing) && fchmod(fd, mode) != 0) {
            close(fd);
            unlink(temporary);
            return -1;
        }
        return fd;
    }
    return -1;
}

bool writeFile(PrFileSystem*, PrStringView path, PrByteView bytes, PrFileWriteFlags flags) {
    // The bytes go to a file in the same directory, which takes the path's name once it is complete.
    size_t capacity = path.size + 64;
    char* temporary = static_cast<char*>(malloc(capacity));
    char* target = prPosixStringCopy(path);
    if (temporary == nullptr || target == nullptr) {
        free(temporary);
        prMemoryFree(target);
        return false;
    }
    bool written = false;
    int fd = createTemporary(target, temporary, capacity, (flags & PrFileWriteFlag_Private) != 0);
    if (fd >= 0) {
        written = true;
        size_t done = 0;
        while (done < bytes.size) {
            ssize_t wrote = write(fd, bytes.data + done, bytes.size - done);
            if (wrote < 0 && errno == EINTR)
                continue;
            if (wrote <= 0) {
                written = false;
                break;
            }
            done += size_t(wrote);
        }
        // A rename can reach the disk before the bytes, which would leave an empty file under the name.
        written = written && ((flags & PrFileWriteFlag_Durable) == 0 || flushFully(fd));
        written = close(fd) == 0 && written;
        written = written && rename(temporary, target) == 0;
        if (!written)
            unlink(temporary);
    }
    free(temporary);
    prMemoryFree(target);
    return written;
}

bool removeFile(PrFileSystem*, PrStringView path) {
    char* terminated = prPosixStringCopy(path);
    if (terminated == nullptr)
        return false;
    // unlink refuses a directory, with EISDIR on Linux and EPERM on Apple's platforms, which rmdir removes if it is
    // empty.
    bool removed = unlink(terminated) == 0 || ((errno == EISDIR || errno == EPERM) && rmdir(terminated) == 0);
    prMemoryFree(terminated);
    return removed;
}

bool directoryCreate(PrFileSystem*, PrStringView path, PrFileDirectoryMode mode) {
    char* terminated = prPosixStringCopy(path);
    if (terminated == nullptr)
        return false;
    // Each directory from the root down is made, so that a parent exists before its child. A directory that exists may
    // refuse to be made with an error other than EEXIST, as a drive's root does under Node.js on Windows, so it is
    // looked at instead.
    struct stat info;
    for (size_t i = 1; i <= path.size; ++i) {
        if (i != path.size && terminated[i] != '/')
            continue;
        char saved = terminated[i];
        terminated[i] = 0;
        // The last directory, if it is to be private, is made so from the start, so that no one opens it meanwhile.
        mode_t made = i == path.size && mode == PrFileDirectoryMode_Private ? 0700 : 0755;
        if (mkdir(terminated, made) != 0 && errno != EEXIST && !(stat(terminated, &info) == 0 && S_ISDIR(info.st_mode))) {
            prMemoryFree(terminated);
            return false;
        }
        terminated[i] = saved;
    }
    bool exists = stat(terminated, &info) == 0 && S_ISDIR(info.st_mode);
    // A private directory that already existed is made private too.
    if (exists && mode == PrFileDirectoryMode_Private && (info.st_mode & 077) != 0)
        exists = chmod(terminated, info.st_mode & 0700) == 0;
    prMemoryFree(terminated);
    return exists;
}

PrStatus moveFile(PrFileSystem*, PrStringView from, PrStringView to) {
    return withPaths(from, to, moveTo);
}

PrStatus replaceFile(PrFileSystem*, PrStringView from, PrStringView to) {
    char* source = prPosixStringCopy(from);
    char* target = prPosixStringCopy(to);
    PrStatus status = PrStatus_NotFound;
    if (source != nullptr && target != nullptr && isRegular(source))
        status = rename(source, target) == 0 ? PrStatus_Ok : PrStatus_Io;
    prMemoryFree(source);
    prMemoryFree(target);
    return status;
}

PrStatus copyFile(PrFileSystem*, PrStringView from, PrStringView to) {
    return withPaths(from, to, copyTo);
}

bool directorySync(PrFileSystem*, PrStringView path) {
    char* terminated = prPosixStringCopy(path);
    if (terminated == nullptr)
        return false;
    int fd = open(terminated, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    prMemoryFree(terminated);
    if (fd < 0)
        return false;
    bool synced = flushFully(fd);
    close(fd);
    return synced;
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
    char* terminated = prPosixStringCopy(path);
    if (terminated == nullptr)
        return PrStatus_NotFound;
    int flags = O_CLOEXEC;
    if (access == PrFileAccess_Read)
        flags |= O_RDONLY;
    else
        flags |= access == PrFileAccess_Create ? O_RDWR | O_CREAT : O_RDWR;
    int fd;
    do {
        fd = open(terminated, flags, 0644);
    } while (fd < 0 && errno == EINTR);
    prMemoryFree(terminated);
    if (fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR)
            return PrStatus_NotFound;
        if (errno == EACCES || errno == EPERM || errno == EROFS)
            return PrStatus_NotAllowed;
        return errno == EISDIR ? PrStatus_WrongType : PrStatus_Io;
    }
    struct stat info;
    PrStatus status = PrStatus_Ok;
    if (fstat(fd, &info) != 0)
        status = PrStatus_Io;
    else if (!S_ISREG(info.st_mode))
        status = PrStatus_WrongType;
    if (status != PrStatus_Ok) {
        close(fd);
        return status;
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
    file->fd = fd;
    *out = file;
    return PrStatus_Ok;
}

void handleClose(PrFileHandle* handle) {
    Handle* file = static_cast<Handle*>(handle);
    // Closing the descriptor releases its lock.
    close(file->fd);
#if defined(__EMSCRIPTEN__)
    processUnlock(file);
#endif
    prMemoryFree(file);
}

bool handleSize(PrFileHandle* handle, uint64_t* out) {
    Handle* file = static_cast<Handle*>(handle);
    struct stat info;
    if (fstat(file->fd, &info) != 0)
        return false;
    *out = uint64_t(info.st_size);
    return true;
}

bool handleRead(PrFileHandle* handle, uint64_t offset, void* out, size_t capacity, size_t* read) {
    Handle* file = static_cast<Handle*>(handle);
    size_t done = 0;
    bool ok = true;
    while (done < capacity) {
        ssize_t got = pread(file->fd, static_cast<uint8_t*>(out) + done, capacity - done, off_t(offset + done));
        if (got < 0 && errno == EINTR)
            continue;
        if (got < 0)
            ok = false;
        if (got <= 0)
            break;
        done += size_t(got);
    }
    *read = done;
    return ok;
}

bool handleWrite(PrFileHandle* handle, uint64_t offset, PrByteView bytes) {
    Handle* file = static_cast<Handle*>(handle);
    size_t done = 0;
    while (done < bytes.size) {
        ssize_t wrote = pwrite(file->fd, bytes.data + done, bytes.size - done, off_t(offset + done));
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote <= 0)
            return false;
        done += size_t(wrote);
    }
    return true;
}

bool handleResize(PrFileHandle* handle, uint64_t size) {
    Handle* file = static_cast<Handle*>(handle);
    int result;
    do {
        result = ftruncate(file->fd, off_t(size));
    } while (result != 0 && errno == EINTR);
    return result == 0;
}

bool handleFlush(PrFileHandle* handle) {
    Handle* file = static_cast<Handle*>(handle);
    return flushFully(file->fd);
}

bool handleBarrier(PrFileHandle* handle) {
    Handle* file = static_cast<Handle*>(handle);
    return orderWrites(file->fd);
}

PrStatus handleLock(PrFileHandle* handle, PrFileLock lock, bool wait) {
    Handle* file = static_cast<Handle*>(handle);
#if defined(__EMSCRIPTEN__)
    return processLock(file, lock, wait);
#else
#if defined(__linux__)
    int error = descriptionLock(file->fd, lock == PrFileLock_Exclusive ? F_WRLCK : F_RDLCK, wait);
#else
    int error = descriptionLock(file->fd, (lock == PrFileLock_Exclusive ? LOCK_EX : LOCK_SH) | (wait ? 0 : LOCK_NB));
#endif
    if (error == 0)
        return PrStatus_Ok;
    // A change that fails leaves the handle holding no lock: Linux's flock releases a held lock before it tries to
    // change it, and the others keep it, so it is released here for all.
    handleUnlock(handle);
    if (error == EWOULDBLOCK || error == EAGAIN || error == EACCES)
        return PrStatus_InvalidState;
    if (error == ENOLCK || error == EOPNOTSUPP || error == ENOTSUP || error == EINVAL)
        return PrStatus_NotSupported;
    return PrStatus_Io;
#endif
}

void handleUnlock(PrFileHandle* handle) {
    Handle* file = static_cast<Handle*>(handle);
#if defined(__EMSCRIPTEN__)
    processUnlock(file);
#elif defined(__linux__)
    descriptionLock(file->fd, F_UNLCK, false);
#else
    descriptionLock(file->fd, LOCK_UN);
#endif
}

PrStatus handleMap(PrFileHandle* handle, size_t size, void* PR_NULLABLE* PR_NONNULL out) {
    Handle* file = static_cast<Handle*>(handle);
    // Every mapping asks for the same size, so a file that another process grows meanwhile grows to the same size.
    struct stat info;
    if (fstat(file->fd, &info) != 0)
        return PrStatus_Io;
    if (uint64_t(info.st_size) < size && !handleResize(handle, size))
        return PrStatus_Io;
#if defined(__EMSCRIPTEN__)
    ProcessLocks& table = processLocks();
    prMutexLock(&table.mutex);
    ProcessMapping* mapping = table.mappings;
    while (mapping != nullptr && (mapping->device != info.st_dev || mapping->inode != info.st_ino))
        mapping = mapping->next;
    PrStatus status = PrStatus_Ok;
    if (mapping == nullptr) {
        void* memory = prMemoryAllocZeroed(size);
        size_t read = 0;
        if (!handleRead(handle, 0, memory, size, &read)) {
            prMemoryFree(memory);
            status = PrStatus_Io;
        } else {
            mapping = static_cast<ProcessMapping*>(prMemoryAllocZeroed(sizeof(ProcessMapping)));
            *mapping = ProcessMapping{table.mappings, info.st_dev, info.st_ino, memory, size, 0};
            table.mappings = mapping;
        }
    } else if (mapping->size < size) {
        status = PrStatus_Io;
    }
    if (status == PrStatus_Ok) {
        ++mapping->mappings;
        *out = mapping->memory;
    }
    prMutexUnlock(&table.mutex);
    return status;
#else
    void* memory = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, file->fd, 0);
    if (memory == MAP_FAILED)
        return PrStatus_Io;
    *out = memory;
    return PrStatus_Ok;
#endif
}

void handleUnmap(PrFileHandle* handle, void* memory, size_t size) {
#if defined(__EMSCRIPTEN__)
    ProcessLocks& table = processLocks();
    prMutexLock(&table.mutex);
    for (ProcessMapping** link = &table.mappings; *link != nullptr; link = &(*link)->next) {
        ProcessMapping* mapping = *link;
        if (mapping->memory != memory || --mapping->mappings != 0)
            continue;
        handleWrite(handle, 0, PrByteView{static_cast<const uint8_t*>(memory), mapping->size});
        *link = mapping->next;
        prMemoryFree(mapping->memory);
        prMemoryFree(mapping);
        break;
    }
    prMutexUnlock(&table.mutex);
    (void)size;
#else
    (void)handle;
    munmap(memory, size);
#endif
}

#if (defined(__linux__) && !defined(__EMSCRIPTEN__)) || defined(__APPLE__)
void watchDestroy(PrFileWatch* watch);
#endif

PrFileWatch* PR_NULLABLE watchCreate(PrFileSystem*, PrStringView path, PrFileWatchFn fn, void* PR_NULLABLE context) {
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
    char* terminated = prPosixStringCopy(path);
    if (terminated == nullptr)
        return nullptr;
    int notify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    uint32_t mask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_DELETE_SELF |
        IN_MOVE_SELF | IN_ONLYDIR;
    bool watching = notify >= 0 && inotify_add_watch(notify, terminated, mask) >= 0;
    prMemoryFree(terminated);
    int stop[2] = {-1, -1};
    if (!watching || pipe2(stop, O_CLOEXEC) != 0) {
        if (notify >= 0)
            close(notify);
        return nullptr;
    }
    Watch* watch = static_cast<Watch*>(prMemoryAllocZeroed(sizeof(Watch)));
    watch->destroyFn = watchDestroy;
    watch->notify = notify;
    watch->stop[0] = stop[0];
    watch->stop[1] = stop[1];
    watch->fn = fn;
    watch->context = context;
    prThreadStart(&watch->thread, runWatch, watch);
    return watch;
#elif defined(__APPLE__)
    char* terminated = prPosixStringCopy(path);
    if (terminated == nullptr)
        return nullptr;
    // O_EVTONLY asks for events alone, so the descriptor does not keep the directory's volume from unmounting.
    int directory = open(terminated, O_EVTONLY | O_DIRECTORY | O_CLOEXEC);
    prMemoryFree(terminated);
    if (directory < 0)
        return nullptr;
    int queue = kqueue();
    if (queue < 0) {
        close(directory);
        return nullptr;
    }
    // A directory is written when its entries are added, removed or renamed.
    struct kevent events[2];
    EV_SET(&events[0], uintptr_t(directory), EVFILT_VNODE, EV_ADD | EV_CLEAR,
        NOTE_WRITE | NOTE_DELETE | NOTE_RENAME | NOTE_EXTEND | NOTE_ATTRIB | NOTE_REVOKE, 0, nullptr);
    EV_SET(&events[1], kStopEvent, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, nullptr);
    if (kevent(queue, events, 2, nullptr, 0, nullptr) != 0) {
        close(queue);
        close(directory);
        return nullptr;
    }
    Watch* watch = static_cast<Watch*>(prMemoryAllocZeroed(sizeof(Watch)));
    watch->destroyFn = watchDestroy;
    watch->queue = queue;
    watch->directory = directory;
    watch->fn = fn;
    watch->context = context;
    prThreadStart(&watch->thread, runWatch, watch);
    return watch;
#else
    // A target that has no watches.
    (void)path;
    (void)fn;
    (void)context;
    return nullptr;
#endif
}

#if defined(__linux__) && !defined(__EMSCRIPTEN__)
void watchDestroy(PrFileWatch* watched) {
    Watch* watch = static_cast<Watch*>(watched);
    char byte = 0;
    while (write(watch->stop[1], &byte, 1) < 0 && errno == EINTR) {
    }
    prThreadJoin(&watch->thread);
    close(watch->notify);
    close(watch->stop[0]);
    close(watch->stop[1]);
    prMemoryFree(watch);
}
#elif defined(__APPLE__)
void watchDestroy(PrFileWatch* watched) {
    Watch* watch = static_cast<Watch*>(watched);
    struct kevent stop;
    EV_SET(&stop, kStopEvent, EVFILT_USER, 0, NOTE_TRIGGER, 0, nullptr);
    kevent(watch->queue, &stop, 1, nullptr, 0, nullptr);
    prThreadJoin(&watch->thread);
    close(watch->queue);
    close(watch->directory);
    prMemoryFree(watch);
}
#endif

PrRawString locationPath(PrFileSystem*, PrFileLocation location) {
    switch (location) {
        case PrFileLocation_Home: {
            const char* home = getenv("HOME");
            if (home == nullptr || home[0] != '/')
                return prRawStringNull();
            return prRawStringCopy(PrStringView{home, strlen(home)});
        }
        case PrFileLocation_Cache:
#if defined(__APPLE__)
            return userDirectory(nullptr, "/Library/Caches");
#else
            return userDirectory("XDG_CACHE_HOME", "/.cache");
#endif
        case PrFileLocation_Data:
#if defined(__APPLE__)
            return userDirectory(nullptr, "/Library/Application Support");
#else
            return userDirectory("XDG_DATA_HOME", "/.local/share");
#endif
        case PrFileLocation_Temporary: {
            const char* variable = getenv("TMPDIR");
            PrStringView temporary = "/tmp";
            if (variable != nullptr && variable[0] == '/')
                temporary = PrStringView{variable, strlen(variable)};
            while (temporary.size > 1 && temporary.data[temporary.size - 1] == '/')
                --temporary.size;
            return prRawStringCopy(temporary);
        }
        default:
            return prRawStringNull();
    }
}

PrRawString workingDirectory(PrFileSystem*) {
    // getcwd reports ERANGE while the buffer is too small for the directory, so the buffer grows until it fits.
    for (size_t capacity = 256; capacity <= (size_t(1) << 20); capacity *= 2) {
        char* buffer = static_cast<char*>(malloc(capacity));
        if (buffer == nullptr)
            return prRawStringNull();
        if (getcwd(buffer, capacity) != nullptr) {
            PrRawString directory = prRawStringCopy(PrStringView{buffer, strlen(buffer)});
            free(buffer);
            return directory;
        }
        free(buffer);
        if (errno != ERANGE)
            return prRawStringNull();
    }
    return prRawStringNull();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrFileSystem* prFilePosixCreate(void) {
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
