// A simulated disk: a file system (pr/file.h) that loses power, damages bytes and fails operations as a test asks.
//
// The disk keeps, for each file, what its readers see and what a power loss keeps. A write reaches the disk only when a
// flush makes it durable, or when a power loss lets it survive: the writes since the last flush survive in order of
// barriers, every write before some barrier, then any subset of the 512-byte sectors of the writes after it and before
// the next, then nothing. A resize is such a write, which survives whole or not at all. A whole file's write is a file
// that takes the name once it is written, and with prFileWriteDurable, once it is flushed. A directory's entries, the
// files it gains, loses and renames, survive only once it is synced. A directory, once made, stays.

#pragma once

#include "pr/array.h"
#include "pr/file_backend.h"
#include "pr/map.h"
#include "pr/random.h"
#include "pr/string.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

using namespace pr;

// A write or resize that a flush has not made durable: where it is, its bytes, and the barriers before it since the
// last flush.
struct SimulatedWrite {
    uint64_t offset;            // a resize's size
    Array<uint8_t> bytes;
    uint32_t epoch;             // barriers before it since the last flush
    bool resize;
};

// A file: what its readers see, what survives a power loss, the writes that may survive one, and its lock.
struct SimulatedFile {
    Array<uint8_t> current;     // what reads see
    Array<uint8_t> durable;     // what a power loss keeps for certain
    Array<SimulatedWrite> pending;
    uint32_t epoch;
    uint32_t exclusive;         // the handle that holds the lock, or zero
    uint32_t shared;            // handles that hold it shared
};

// A disk, which is the file system that its tests hand to what they test: its files, by the paths that the processes
// see and that a power loss keeps, and its directories; and the operation that fails or loses power. The test owns the
// disk, so destroying the file system does nothing. Its paths are absolute, and it names no locations.
struct SimulatedDisk : PrFileSystem {
    Array<SimulatedFile> files;
    Map<String, uint32_t> names;        // each path's file, as the processes see it
    Map<String, uint32_t> durableNames; // as a power loss keeps them
    Array<String> directories;
    uint32_t handles;                   // handles made, which numbers each one

    // The memory that each file's handles map (prFileHandleMap), by file, which a power loss leaves holding garbage.
    Map<uint32_t, Array<uint8_t>> memories;

    // The operation that fails or loses power: the count of writes, barriers, flushes and directory syncs until it,
    // which each of them counts down. Zero disables it.
    uint64_t failAfter;
    bool lossOnFail;                    // the operation loses power rather than failing
    bool failed;                        // it happened: every later write, barrier and flush fails, unless `failsOnce`
    bool failsOnce;                     // only that operation fails, as a disk that fails for now
    uint32_t failingWriteBytes;         // the bytes that a write which fails so writes first, as one may that fails
                                        // part way (prFileHandleWrite): a prefix, short of all of them
    uint64_t unreadableFrom;            // reads of any file that reach [unreadableFrom, unreadableTo) fail, as of a
    uint64_t unreadableTo;              // part of the disk that cannot be read for now; zero `to` is the end, and zero
                                        // `from` disables it
    uint64_t operations;                // the writes, barriers, flushes and directory syncs so far
    PrRandom random;                    // chooses the sectors that a power loss keeps
    Map<String, uint32_t> lost;         // the names as the power loss left them
    Array<SimulatedFile> lostFiles;     // the files as the power loss left them

    // Called before each write through a handle, with the index of its file in `files`, on the writing thread, as to
    // hold a write back while another thread goes on. Null calls nothing.
    void (*PR_NULLABLE beforeWrite)(void* PR_NULLABLE context, uint32_t file);
    void* PR_NULLABLE beforeWriteContext;
};

// Makes `disk` empty, with the functions of a file system.
void simulatedDiskInit(SimulatedDisk* disk, uint64_t seed);

// Loses power now: the files become what the loss keeps, and their handles are gone. The callers' databases must be
// closed first, as their process would be gone.
void simulatedDiskLosePower(SimulatedDisk* disk);

// Replaces the files with those that the power loss that ended the run left, after the failing operation.
void simulatedDiskRestoreLoss(SimulatedDisk* disk);

// Returns the file at `path`, or null.
SimulatedFile* PR_NULLABLE simulatedDiskFile(SimulatedDisk* disk, PrStringView path);

} // namespace harness

PR_ASSUME_NONNULL_END
