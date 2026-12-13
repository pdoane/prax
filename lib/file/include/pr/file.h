// Files, through a file system: reading a whole file as a blob and writing it whole, reading and writing a file in
// place through a handle, file metadata, directory listings and watches, and the directories that a file system names
// for the user.
//
// A file system is a table of functions (pr/file_backend.h). A program creates the system's own (pr/file_select.h) and
// hands it to what reads and writes files, and a test may hand them one of its own, such as a simulated disk that fails
// and loses power at the moment the test chooses. Every function of a file system, and of the handles and watches that
// it makes, may be called from any number of threads at once, except where its comment says otherwise.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/byte_view.h"
#include "pr/raw_string.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"
#include "pr/time.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// File systems

// A file system: the system's, a part of another, or one of a caller's own.
typedef struct PrFileSystem PrFileSystem;

// Frees the file system. Nothing that it made may be in use: a handle or a watch that it opened is closed first. A blob
// that it opened stays valid.
void prFileSystemDestroy(PrFileSystem* PR_NULLABLE fs);

// What a subtree (prFileSystemCreateSubtree) lets its caller do.
enum {
    PrFileSubtreeAccess_Read,       // read files and list directories
    PrFileSubtreeAccess_Write,      // everything that the file system under it allows
};
typedef uint8_t PrFileSubtreeAccess;

// Creates a file system of the directory `root` of `fs`, which must outlive it. Its paths are relative to `root`, and
// confined to it (prFilePathIsConfined): a path that is not names no file. It names no locations and no working
// directory. With PrFileSubtreeAccess_Read, everything that would change a file fails as it does for a file that the
// file system does not permit to change.
PrFileSystem* prFileSystemCreateSubtree(PrFileSystem* fs, PrStringView root, PrFileSubtreeAccess access);

// ---------------------------------------------------------------------------------------------------------------------
// Whole files

// Returns a blob of the bytes of the file at the UTF-8 `path`, which the caller releases (prBlobRelease). The file
// system either maps the file or reads it, and the blob's bytes are those of the file when it was opened. An empty file
// gives a blob of no bytes. Returns null if the file cannot be opened or is not a regular file.
const PrBlob* PR_NULLABLE prFileOpen(PrFileSystem* fs, PrStringView path);

// What a path names.
enum {
    PrFileKind_None,            // nothing, or something that cannot be read
    PrFileKind_Regular,
    PrFileKind_Directory,
    PrFileKind_Other,           // a device, a pipe or a socket
};
typedef uint8_t PrFileKind;

// What the file system records about a file. A symbolic link is described by the file that it names.
typedef struct PrFileInfo {
    PrFileKind kind;
    uint64_t size;              // the number of bytes of a regular file, and zero for any other kind
    PrTimeSystem modified;      // the time of the last change to the file's contents
} PrFileInfo;

// Reads into `out` what the file system records about the file at the UTF-8 `path`. Returns false, and leaves `out`
// zeroed with kind None, if there is no such file or it cannot be read.
bool prFileInfo(PrFileSystem* fs, PrStringView path, PrFileInfo* out);

// Returns true if the UTF-8 paths `a` and `b` name the same file, however each spells it: through a link, with other
// separators, or in another case on a file system that ignores case. Returns false if either names no file or cannot be
// read.
bool prFileSame(PrFileSystem* fs, PrStringView a, PrStringView b);

// Writes `bytes` as the whole of the file at the UTF-8 `path`, in place of any file there. A reader sees the file that
// was there or the new one, never part of either: the bytes go to a file beside it, which then takes its name. A blob
// of the file that was there stays valid, and a reader that has it open does not stop the write, unless the reader
// refuses its removal, as a Windows reader can. Returns false if the file cannot be written.
bool prFileWrite(PrFileSystem* fs, PrStringView path, PrByteView bytes);

// Writes `bytes` as prFileWrite does, and makes the write durable: the new file's bytes reach the disk before it takes
// the name, and the name before the call returns. A power loss at any moment leaves the file that was there or the new
// one, whole, and once the call returns, the new one. Returns false if the file cannot be written or made durable,
// which leaves either file at `path`.
bool prFileWriteDurable(PrFileSystem* fs, PrStringView path, PrByteView bytes);

// Writes `bytes` as prFileWrite does, readable and writable by its owner alone, as a file that holds a secret must be.
// On Windows, the file takes the access of its directory, so a secret goes in a directory of the user's.
bool prFileWritePrivate(PrFileSystem* fs, PrStringView path, PrByteView bytes);

// Removes the file or the empty directory at the UTF-8 `path`. A blob of the file stays valid. Returns false if there
// is no such file, or it cannot be removed, as a directory that holds files cannot.
bool prFileRemove(PrFileSystem* fs, PrStringView path);

// Moves the regular file at `from` to `to`. Both paths are UTF-8. The call never replaces a file at `to`.
//
// On one volume, the file is renamed. Across volumes, the file is copied as prFileCopy copies it, and the original is
// removed only after the copy is complete. A failure therefore leaves the original in place and no partial copy.
//
// Returns Ok once the file is at `to` and gone from `from`. Returns NotFound if there is no regular file at `from`,
// NotAllowed if something already exists at `to`, and Io for any other failure.
PrStatus prFileMove(PrFileSystem* fs, PrStringView from, PrStringView to);

// Renames the regular file at `from` to `to`, in place of any file there, in one step: a reader sees the file that was
// at `to` or the one from `from`, never neither, and a power loss leaves one of them once the directory is synced
// (prFileDirectorySync). Both paths are UTF-8, on one volume. Returns Ok once the file is at `to`, NotFound if there is
// no regular file at `from`, and Io for any other failure, such as a reader that refuses the replaced file's removal,
// as a Windows reader can.
PrStatus prFileReplace(PrFileSystem* fs, PrStringView from, PrStringView to);

// Copies the regular file at `from` to `to`. Both paths are UTF-8. The copy has the file's contents and its
// modification time. The call never replaces a file at `to`. A copy that fails is removed, so `to` holds the whole copy
// or nothing.
//
// Returns Ok once the copy is complete. Returns NotFound if there is no regular file at `from`, NotAllowed if something
// already exists at `to`, and Io for any other failure.
PrStatus prFileCopy(PrFileSystem* fs, PrStringView from, PrStringView to);

// ---------------------------------------------------------------------------------------------------------------------
// Directories

// An entry of a directory: the name of a file in it, which is UTF-8 and has no separator, and what the file system
// records about that file.
typedef struct PrFileDirectoryEntry {
    PrStringView name;
    PrFileInfo info;
} PrFileDirectoryEntry;

// Called with each entry of a directory. The entry is valid only during the call.
typedef void (*PrFileDirectoryEntryFn)(void* PR_NULLABLE context, const PrFileDirectoryEntry* entry);

// Calls `fn` with each entry of the directory at the UTF-8 `path`, in no particular order. The directory's links to
// itself and to its parent are not entries. A name that is not valid UTF-8 is skipped. Returns false if the path is not
// a directory or cannot be read. The callback must not change the directory.
bool prFileDirectoryEachEntry(PrFileSystem* fs, PrStringView path, PrFileDirectoryEntryFn fn, void* PR_NULLABLE context);

// Who may read a directory that prFileDirectoryCreate makes, where the file system has permissions.
enum {
    PrFileDirectoryMode_Shared,         // others too, as the process's umask allows
    PrFileDirectoryMode_Private,        // its owner alone, as for a store of the user's mail
};
typedef uint8_t PrFileDirectoryMode;

// Creates the directory at the UTF-8 `path`, and each directory above it that is missing. The directory, whether it is
// made or already exists, takes `mode`; the directories above it are shared. Returns true if the directory exists after
// the call.
bool prFileDirectoryCreate(PrFileSystem* fs, PrStringView path, PrFileDirectoryMode mode);

// Creates the directory at the UTF-8 `path` as prFileDirectoryCreate does, and syncs the parent of each directory that
// the call makes (prFileDirectorySync), so that the directories it makes stay made, ahead of whatever is later synced
// in them. Returns true if the directory exists after the call, and the parent of each directory that the call made was
// synced.
bool prFileDirectoryCreateWithSync(PrFileSystem* fs, PrStringView path, PrFileDirectoryMode mode);

// Makes the entries of the directory at the UTF-8 `path` durable, as prFileHandleFlush makes a file's contents, so that
// files created, renamed or removed in it stay that way. Returns false if the directory cannot be synced. On a file
// system that has no way to sync a directory's entries, the call does what it can, and returns true.
bool prFileDirectorySync(PrFileSystem* fs, PrStringView path);

// A watch on the entries of a directory.
typedef struct PrFileWatch PrFileWatch;

// Called when the entries of the watched directory may have changed. It runs on the watch's own thread, and it must not
// call the watch.
//
// A change is a file that was added, removed or renamed. That includes a file that was replaced whole, as prFileWrite
// replaces it. A file that was written in place is reported only if the file system reports it. Apple's platforms do
// not.
//
// One call may stand for several changes, and a call may come when nothing changed. The caller reads the directory
// again to learn what changed.
typedef void (*PrFileWatchFn)(void* PR_NULLABLE context);

// Watches the directory at the UTF-8 `path`, and calls `fn` with `context` when its entries change. The directories
// under it are not watched. Returns null if the directory cannot be watched. A file system without watches, or a build
// without threads, always returns null.
PrFileWatch* PR_NULLABLE prFileWatchCreate(PrFileSystem* fs, PrStringView path, PrFileWatchFn fn, void* PR_NULLABLE context);

// Stops the watch and frees it. The callback does not run after this returns.
void prFileWatchDestroy(PrFileWatch* PR_NULLABLE watch);

// ---------------------------------------------------------------------------------------------------------------------
// Handles

// An open file, read and written in place at offsets, as a database uses its files. Other processes and handles may
// read, write, rename and remove the file while it is open. A handle's reads, writes, size, resizes and syncs may run
// on any number of threads at once, since each names its own offset; its locks and its close run on one thread at a
// time, with no other call on the handle.
typedef struct PrFileHandle PrFileHandle;

// How a handle opens its file.
enum {
    PrFileAccess_Read,          // read an existing file
    PrFileAccess_Write,         // read and write an existing file
    PrFileAccess_Create,        // read and write the file, creating it empty if it does not exist
};
typedef uint8_t PrFileAccess;

// Opens the regular file at the UTF-8 `path` with `access`, and writes the handle to `*out`. Returns Ok; NotFound if it
// does not exist and `access` does not create it, or a directory on its path does not exist; NotAllowed if the file
// system does not permit the access; WrongType if `path` names something other than a regular file, such as a
// directory; or Io if it cannot be opened otherwise. Writes null unless it returns Ok.
PrStatus prFileHandleOpen(PrFileSystem* fs, PrStringView path, PrFileAccess access,
    PrFileHandle* PR_NULLABLE* PR_NONNULL out);

// Closes the handle and releases its lock.
void prFileHandleClose(PrFileHandle* PR_NULLABLE file);

// Reads the file's current size, including the latest writes of any handle or process, into `*out`. Returns false, with
// `*out` set to zero, if the size cannot be read.
bool prFileHandleSize(PrFileHandle* file, uint64_t* out);

// Reads up to `capacity` bytes of the file at `offset` into `out`, and writes how many it read to `*read`, which is
// fewer than `capacity` only at the end of the file. Returns false if a read fails, with `*read` set to the bytes read
// before the failure.
bool prFileHandleRead(PrFileHandle* file, uint64_t offset, void* out, size_t capacity, size_t* read);

// Writes all of `bytes` to the file at `offset`, extending the file if they end past it. A gap between the old end and
// `offset` reads as zeros. Returns false if not all bytes can be written, having written a prefix of them at most. The
// bytes are durable only after prFileHandleFlush returns.
bool prFileHandleWrite(PrFileHandle* file, uint64_t offset, PrByteView bytes);

// Sets the file's size to `size`, truncating it or extending it with zeros. Returns false if it fails.
bool prFileHandleResize(PrFileHandle* file, uint64_t size);

// Makes the file's contents and size durable: what the file holds when the call returns survives a power loss. This
// waits for the drive to store the bytes, past any cache of its own, which takes a millisecond or more. A handle opened
// only for reading may flush or fail, as the file system decides. Returns false if the flush fails, after which the
// file's state on disk is unknown.
bool prFileHandleFlush(PrFileHandle* file);

// Orders the file's writes: the writes made before the call reach the disk before any write made after it. A power loss
// may lose the writes before the call, but never keeps a later write without them. Where the file system offers no
// cheaper way to order writes, this flushes the file (prFileHandleFlush). Returns false if it fails, after which the
// file's state on disk is unknown.
bool prFileHandleBarrier(PrFileHandle* file);

// The kinds of file lock.
enum {
    PrFileLock_Shared,          // may be held by several handles at once
    PrFileLock_Exclusive,       // held by one handle only
};
typedef uint8_t PrFileLock;

// Locks the file with the kind `lock` and returns Ok. If another handle, in this process or another, holds a
// conflicting lock, waits for it to be released if `wait` is true, and otherwise returns InvalidState. An exclusive
// lock needs a handle that can write: one opened with PrFileAccess_Read returns NotAllowed. Returns NotSupported if the
// file system cannot lock files, and Io if the lock fails otherwise. A handle that already holds the lock may change
// its kind, but another handle may take the lock during the change, and a change that fails leaves the handle holding
// no lock. The lock is advisory: it excludes only other handles that lock the file, not reads and writes. It is
// released when the handle is closed or its process exits for any reason. In a build without threads, waiting for a
// lock is a fatal error, since nothing could release it meanwhile.
PrStatus prFileHandleLock(PrFileHandle* file, PrFileLock lock, bool wait);

// Releases the handle's lock, if it holds one.
void prFileHandleUnlock(PrFileHandle* file);

// Maps the first `size` bytes of the file into memory that every mapping of the file shares, in this process and in
// others, growing the file to `size` with zeros if it is smaller, and writes the memory's start to `*out`. What one
// mapping writes, every other reads at once, ordered by atomic operations and fences as memory that threads share is.
// What reaches the disk, and when, is unknown: the memory holds what running processes share, not what a power loss
// keeps. Returns NotAllowed for a handle opened to read, NotSupported if the file system cannot share memory between
// its handles, and Io if the mapping fails otherwise. Writes null unless it returns Ok. Unmap the memory
// (prFileHandleUnmap) before closing the handle.
PrStatus prFileHandleMap(PrFileHandle* file, size_t size, void* PR_NULLABLE* PR_NONNULL out);

// Unmaps memory that prFileHandleMap mapped of the handle's file, with the size that it mapped.
void prFileHandleUnmap(PrFileHandle* file, void* memory, size_t size);

// ---------------------------------------------------------------------------------------------------------------------
// Locations

// The directories that a file system names for the user and the program. Applications share the cache and data
// directories, and each application keeps its files in a directory of its own under them.
enum {
    // The user's home directory: $HOME on Unix-like platforms, and %USERPROFILE% on Windows.
    PrFileLocation_Home,

    // The user's caches: ~/Library/Caches on Apple's platforms, %LOCALAPPDATA% on Windows, and $XDG_CACHE_HOME or
    // ~/.cache on other Unix-like platforms.
    PrFileLocation_Cache,

    // The data that applications keep for the user: ~/Library/Application Support on Apple's platforms, %APPDATA% on
    // Windows, and $XDG_DATA_HOME or ~/.local/share on other Unix-like platforms.
    PrFileLocation_Data,

    // The directory for temporary files: $TMPDIR on Unix-like platforms, or /tmp if $TMPDIR is not an absolute path,
    // and %TEMP% on Windows. It does not end in a separator.
    PrFileLocation_Temporary,

    PrFileLocation_Count,
};
typedef uint8_t PrFileLocation;

// Returns the directory that the file system names for `location`, or the null string if it names none. The caller
// releases the string with prRawStringReset.
PrRawString prFileLocationPath(PrFileSystem* fs, PrFileLocation location);

// Returns the directory against which the file system reads a relative path, or the null string if it has none or it
// cannot be read. The caller releases the string with prRawStringReset.
PrRawString prFileWorkingDirectory(PrFileSystem* fs);

// ---------------------------------------------------------------------------------------------------------------------
// Blob sources

// Returns a source of the file at `path` of `fs`, which must outlive it. Each read opens the file again (prFileOpen)
// and completes during the call. A read fails with Io if the file cannot be opened.
const PrBlobSource* prFileSource(PrFileSystem* fs, PrStringView path);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
