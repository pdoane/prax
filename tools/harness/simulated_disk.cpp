// A simulated disk.

#include "tools/harness/simulated_disk.h"

#include "pr/assert.h"
#include "pr/construct.h"
#include "pr/file.h"
#include "pr/file_path.h"
#include "pr/mem.h"
#include "pr/string_ops.h"

using namespace pr;

namespace harness {

namespace {

constexpr uint64_t kSectorBytes = 512;

// A handle of a file of a disk.
struct Handle : PrFileHandle {
    SimulatedDisk* disk;
    uint32_t file;
    uint32_t number;
    bool exclusive;
    bool shared;
};

SimulatedDisk* diskOf(PrFileSystem* fs) {
    return static_cast<SimulatedDisk*>(fs);
}

Handle* handleOf(PrFileHandle* file) {
    return static_cast<Handle*>(file);
}

SimulatedFile& fileOf(PrFileHandle* file) {
    Handle* handle = handleOf(file);
    return handle->disk->files[handle->file];
}

// Returns true if the directory that holds `path` exists.
bool parentExists(SimulatedDisk* disk, PrStringView path) {
    return disk->directories.contains(String(prFilePathParent(path)));
}

// Counts down to the operation that fails. Returns false if this one fails, or one did before.
bool proceed(SimulatedDisk* disk) {
    ++disk->operations;
    if (disk->failed && !disk->failsOnce)
        return false;
    if (disk->failAfter == 0 || --disk->failAfter != 0)
        return true;
    disk->failed = true;
    if (disk->lossOnFail) {
        // The files as a power loss now would leave them, which the test restores once the run ends.
        SimulatedDisk copy{};
        copy.files = disk->files;
        copy.names = disk->names;
        copy.durableNames = disk->durableNames;
        copy.random = disk->random;
        simulatedDiskLosePower(&copy);
        disk->random = copy.random;
        disk->lost = copy.names;
        disk->lostFiles = copy.files;
    }
    return false;
}

void writeAt(Array<uint8_t>& bytes, uint64_t offset, PrByteView data) {
    if (bytes.count() < offset + data.size) {
        uint32_t old = bytes.count();
        bytes.resize(uint32_t(offset + data.size));
        prMemZero(bytes.data() + old, bytes.count() - old);
    }
    prMemCopy(bytes.data() + offset, data.data, data.size);
}

void unlock(PrFileHandle* file) {
    Handle* handle = handleOf(file);
    SimulatedFile& simulated = fileOf(file);
    if (handle->exclusive)
        simulated.exclusive = 0;
    if (handle->shared)
        --simulated.shared;
    handle->exclusive = handle->shared = false;
}

void close(PrFileHandle* file) {
    unlock(file);
    destroy(handleOf(file));
}

bool size(PrFileHandle* file, uint64_t* out) {
    *out = fileOf(file).current.count();
    return true;
}

bool read(PrFileHandle* file, uint64_t offset, void* out, size_t capacity, size_t* read) {
    const SimulatedDisk* disk = handleOf(file)->disk;
    bool before = disk->unreadableTo != 0 && offset >= disk->unreadableTo;
    if (disk->unreadableFrom != 0 && offset + capacity > disk->unreadableFrom && !before) {
        *read = 0;
        return false;
    }
    const Array<uint8_t>& bytes = fileOf(file).current;
    *read = offset >= bytes.count() ? 0 : size_t(bytes.count() - offset) < capacity ? size_t(bytes.count() - offset) : capacity;
    prMemCopy(out, bytes.data() + (*read != 0 ? offset : 0), *read);
    return true;
}

bool write(PrFileHandle* file, uint64_t offset, PrByteView bytes) {
    SimulatedDisk* disk = handleOf(file)->disk;
    if (disk->beforeWrite != nullptr)
        disk->beforeWrite(disk->beforeWriteContext, handleOf(file)->file);
    bool failing = !disk->failed;
    if (!proceed(disk)) {
        failing = failing && !disk->lossOnFail;
        size_t most = bytes.size == 0 ? 0 : bytes.size - 1;
        bytes.size = failing && disk->failingWriteBytes < most ? disk->failingWriteBytes : most;
        if (!failing || bytes.size == 0)
            return false;
    }
    SimulatedFile& simulated = fileOf(file);
    writeAt(simulated.current, offset, bytes);
    SimulatedWrite pending{offset, Array<uint8_t>(), simulated.epoch, false};
    pending.bytes.append(bytes);
    simulated.pending.push(move(pending));
    return !disk->failed || !failing;
}

void resizeTo(Array<uint8_t>& bytes, uint64_t size) {
    uint32_t old = bytes.count();
    bytes.resize(uint32_t(size));
    if (size > old)
        prMemZero(bytes.data() + old, uint32_t(size) - old);
}

bool resize(PrFileHandle* file, uint64_t size) {
    if (!proceed(handleOf(file)->disk))
        return false;
    SimulatedFile& simulated = fileOf(file);
    resizeTo(simulated.current, size);
    simulated.pending.push(SimulatedWrite{size, Array<uint8_t>(), simulated.epoch, true});
    return true;
}

bool flush(PrFileHandle* file) {
    if (!proceed(handleOf(file)->disk))
        return false;
    SimulatedFile& simulated = fileOf(file);
    simulated.durable = simulated.current;
    simulated.pending.clear();
    simulated.epoch = 0;
    return true;
}

bool barrier(PrFileHandle* file) {
    if (!proceed(handleOf(file)->disk))
        return false;
    ++fileOf(file).epoch;
    return true;
}

PrStatus lock(PrFileHandle* file, PrFileLock kind, bool wait) {
    unlock(file);
    Handle* handle = handleOf(file);
    SimulatedFile& simulated = fileOf(file);
    bool free = simulated.exclusive == 0 && (kind == PrFileLock_Shared || simulated.shared == 0);
    // A test runs on one thread, so a wait could never end.
    PR_ASSERT(free || !wait);
    if (!free)
        return PrStatus_InvalidState;
    if (kind == PrFileLock_Exclusive) {
        simulated.exclusive = handle->number;
        handle->exclusive = true;
    } else {
        ++simulated.shared;
        handle->shared = true;
    }
    return PrStatus_Ok;
}

void destroyDisk(PrFileSystem*) {
}

const PrBlob* PR_NULLABLE openBlob(PrFileSystem* fs, PrStringView path) {
    SimulatedDisk* disk = diskOf(fs);
    uint32_t* found = disk->names.get(path);
    if (found == nullptr)
        return nullptr;
    const Array<uint8_t>& bytes = disk->files[*found].current;
    return prBlobCopy(PrByteView{bytes.data(), bytes.count()});
}

bool info(PrFileSystem* fs, PrStringView path, PrFileInfo* out) {
    SimulatedDisk* disk = diskOf(fs);
    uint32_t* found = disk->names.get(path);
    if (found != nullptr) {
        *out = PrFileInfo{.kind = PrFileKind_Regular, .size = disk->files[*found].current.count()};
        return true;
    }
    if (!disk->directories.contains(String(path)))
        return false;
    *out = PrFileInfo{.kind = PrFileKind_Directory};
    return true;
}

bool same(PrFileSystem* fs, PrStringView a, PrStringView b) {
    SimulatedDisk* disk = diskOf(fs);
    uint32_t* first = disk->names.get(a);
    uint32_t* second = disk->names.get(b);
    if (first != nullptr || second != nullptr)
        return first != nullptr && second != nullptr && *first == *second;
    return a == b && disk->directories.contains(String(a));
}

// Writes a whole file as a file beside it that then takes its name: as one write and, if `durable`, a flush.
bool writeWhole(PrFileSystem* fs, PrStringView path, PrByteView bytes, PrFileWriteFlags flags) {
    SimulatedDisk* disk = diskOf(fs);
    if (!parentExists(disk, path) || disk->directories.contains(String(path)) || !proceed(disk))
        return false;
    SimulatedFile written{};
    written.current.append(bytes);
    SimulatedWrite pending{0, Array<uint8_t>(), 0, false};
    pending.bytes.append(bytes);
    written.pending.push(move(pending));
    if ((flags & PrFileWriteFlag_Durable) != 0) {
        if (!proceed(disk))
            return false;
        written.durable = written.current;
        written.pending.clear();
    }
    disk->names.set(path, disk->files.count());
    disk->files.push(move(written));
    return true;
}

bool remove(PrFileSystem* fs, PrStringView path) {
    return diskOf(fs)->names.erase(path);
}

PrStatus move(PrFileSystem* fs, PrStringView from, PrStringView to) {
    SimulatedDisk* disk = diskOf(fs);
    uint32_t* found = disk->names.get(from);
    if (found == nullptr)
        return PrStatus_NotFound;
    if (disk->names.contains(to) || disk->directories.contains(String(to)))
        return PrStatus_NotAllowed;
    if (!parentExists(disk, to))
        return PrStatus_Io;
    uint32_t file = *found;
    disk->names.erase(from);
    disk->names.set(to, file);
    return PrStatus_Ok;
}

PrStatus replace(PrFileSystem* fs, PrStringView from, PrStringView to) {
    SimulatedDisk* disk = diskOf(fs);
    uint32_t* found = disk->names.get(from);
    if (found == nullptr)
        return PrStatus_NotFound;
    if (disk->directories.contains(String(to)) || !parentExists(disk, to))
        return PrStatus_Io;
    uint32_t file = *found;
    disk->names.erase(from);
    disk->names.set(to, file);
    return PrStatus_Ok;
}

bool directoryCreate(PrFileSystem* fs, PrStringView path, PrFileDirectoryMode) {
    SimulatedDisk* disk = diskOf(fs);
    // Each directory above it is made too.
    for (PrStringView made = path; !made.isEmpty() && !disk->directories.contains(String(made));) {
        if (disk->names.contains(made))
            return false;
        disk->directories.push(String(made));
        PrStringView parent = prFilePathParent(made);
        if (parent.size >= made.size)
            break;
        made = parent;
    }
    return true;
}

bool directorySync(PrFileSystem* fs, PrStringView path) {
    SimulatedDisk* disk = diskOf(fs);
    if (!proceed(disk))
        return false;
    // The entries of the directory become durable: those it has, and none of those it lost.
    Array<String> gone;
    for (const String& name : disk->durableNames.keys())
        if (prFilePathParent(name.view()) == path && !disk->names.contains(name.view()))
            gone.push(name);
    for (const String& name : gone)
        disk->durableNames.erase(name.view());
    for (auto [name, file] : disk->names.entries())
        if (prFilePathParent(name.view()) == path)
            disk->durableNames.set(name.view(), file);
    return true;
}

bool directoryEachEntry(PrFileSystem* fs, PrStringView path, PrFileDirectoryEntryFn fn, void* PR_NULLABLE context) {
    SimulatedDisk* disk = diskOf(fs);
    if (!disk->directories.contains(String(path)))
        return false;
    for (auto [name, file] : disk->names.entries()) {
        if (prFilePathParent(name.view()) != path)
            continue;
        PrFileDirectoryEntry entry{};
        entry.name = prFilePathName(name.view());
        entry.info = PrFileInfo{.kind = PrFileKind_Regular, .size = disk->files[file].current.count()};
        fn(context, &entry);
    }
    for (const String& directory : disk->directories) {
        if (directory.view() == path || prFilePathParent(directory.view()) != path)
            continue;
        PrFileDirectoryEntry entry{};
        entry.name = prFilePathName(directory.view());
        entry.info.kind = PrFileKind_Directory;
        fn(context, &entry);
    }
    return true;
}

// Maps the file's memory, which every handle of the file shares, made zeros at the size that the first mapping asks
// for.
PrStatus map(PrFileHandle* file, size_t size, void* PR_NULLABLE* PR_NONNULL out) {
    Handle* handle = static_cast<Handle*>(file);
    Array<uint8_t>* memory = handle->disk->memories.get(handle->file);
    if (memory == nullptr) {
        Array<uint8_t> made(uint32_t(size), uint8_t(0));
        memory = &handle->disk->memories.set(handle->file, move(made));
    }
    if (memory->count() < size)
        return PrStatus_Io;
    *out = memory->data();
    return PrStatus_Ok;
}

void unmap(PrFileHandle*, void*, size_t) {}

PrStatus handleOpen(PrFileSystem* fs, PrStringView path, PrFileAccess access, PrFileHandle* PR_NULLABLE* PR_NONNULL out) {
    SimulatedDisk* disk = diskOf(fs);
    *out = nullptr;
    if (disk->directories.contains(String(path)))
        return PrStatus_WrongType;
    uint32_t* found = disk->names.get(path);
    uint32_t file = 0;
    if (found != nullptr) {
        file = *found;
    } else if (access == PrFileAccess_Create && parentExists(disk, path)) {
        file = disk->files.count();
        disk->files.push(SimulatedFile{});
        disk->names.set(path, file);
    } else {
        return PrStatus_NotFound;
    }
    Handle* handle = create<Handle>();
    handle->closeFn = close;
    handle->sizeFn = size;
    handle->readFn = read;
    handle->writeFn = write;
    handle->resizeFn = resize;
    handle->flushFn = flush;
    handle->barrierFn = barrier;
    handle->lockFn = lock;
    handle->unlockFn = unlock;
    handle->mapFn = map;
    handle->unmapFn = unmap;
    handle->disk = disk;
    handle->file = file;
    handle->number = ++disk->handles;
    *out = handle;
    return PrStatus_Ok;
}

// Fills the files' mapped memory with garbage, which is what a power loss leaves of what the processes shared.
void loseMemories(SimulatedDisk* disk) {
    for (auto [file, memory] : disk->memories.entries())
        prMemFill(memory.data(), 0xa5, memory.count());
}

} // namespace

void simulatedDiskInit(SimulatedDisk* disk, uint64_t seed) {
    *disk = SimulatedDisk{};
    disk->random.state = seed;
    disk->destroyFn = destroyDisk;
    disk->openFn = openBlob;
    disk->infoFn = info;
    disk->sameFn = same;
    disk->writeFn = writeWhole;
    disk->removeFn = remove;
    disk->moveFn = move;
    disk->replaceFn = replace;
    disk->directoryEachEntryFn = directoryEachEntry;
    disk->directoryCreateFn = directoryCreate;
    disk->directorySyncFn = directorySync;
    disk->handleOpenFn = handleOpen;
}

void simulatedDiskLosePower(SimulatedDisk* disk) {
    for (SimulatedFile& file : disk->files) {
        Array<uint8_t> kept = file.durable;
        uint32_t epochs = file.pending.isEmpty() ? 0 : file.pending.last().epoch + 1;
        // Every write before the epoch that the loss cut, some sectors of the writes in it, and none after.
        uint32_t cut = prRandomU32Below(&disk->random, epochs + 1);
        for (const SimulatedWrite& write : file.pending) {
            if (write.resize) {
                if (write.epoch < cut || (write.epoch == cut && prRandomBool(&disk->random)))
                    resizeTo(kept, write.offset);
            } else if (write.epoch < cut) {
                writeAt(kept, write.offset, write.bytes);
            } else if (write.epoch == cut) {
                for (uint64_t at = 0; at < write.bytes.count(); at += kSectorBytes) {
                    if (!prRandomBool(&disk->random))
                        continue;
                    uint64_t sector = write.bytes.count() - at < kSectorBytes ? write.bytes.count() - at : kSectorBytes;
                    writeAt(kept, write.offset + at, PrByteView{write.bytes.data() + at, size_t(sector)});
                }
            }
        }
        file.current = kept;
        file.durable = move(kept);
        file.pending.clear();
        file.epoch = 0;
        file.exclusive = 0;
        file.shared = 0;
    }
    disk->names = disk->durableNames;
    loseMemories(disk);
}

void simulatedDiskRestoreLoss(SimulatedDisk* disk) {
    PR_ASSERT(disk->failed);
    PR_ASSERT(disk->lossOnFail);
    disk->files = move(disk->lostFiles);
    disk->names = disk->lost;
    loseMemories(disk);
    disk->durableNames = disk->lost;
    disk->failAfter = 0;
    disk->failed = false;
    disk->lossOnFail = false;
}

SimulatedFile* PR_NULLABLE simulatedDiskFile(SimulatedDisk* disk, PrStringView path) {
    uint32_t* found = disk->names.get(path);
    return found != nullptr ? &disk->files[*found] : nullptr;
}

} // namespace harness
