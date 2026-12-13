#include "pr/array.h"
#include "pr/file.h"
#include "pr/file_path.h"
#include "pr/sort.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"
#include "pr/time.h"

#include "tools/harness/harness_files.h"

#include "tools/harness/test.h"

extern "C" int prTestFileCApi(void);

namespace pr_impl {

using namespace harness;

namespace {

String pathOf(PrStringView name) {
    return format("{}/{}", PR_FILE_TEST_DIR, name);
}

PrStringView contentsOf(const PrByteView& mapping) {
    return prStringFromBytes(mapping);
}

PrByteView bytesOf(PrStringView text) {
    return prStringBytes(text);
}

// A directory's entry, as prFileDirectoryEachEntry reports it.
struct ListedEntry {
    String name;
    PrFileInfo info;
};

// Returns the absolute form of `path` under `base`, which prFilePathAbsolute makes.
String absolute(PrStringView path, PrStringView base) {
    return String::adopt(prFilePathAbsolute(path, base));
}

// What the callback of a watch counts, under a lock, and the condition that the callback signals.
struct Watched {
    PrMutex mutex;
    PrCondition changed;
    uint32_t calls;
};

void watchCalled(void* PR_NULLABLE context) {
    Watched& watched = *static_cast<Watched*>(context);
    prMutexLock(&watched.mutex);
    ++watched.calls;
    prConditionSignal(&watched.changed);
    prMutexUnlock(&watched.mutex);
}

// Waits up to five seconds for the watch to call back more than `seen` times, and returns the number of calls.
uint32_t waitForCall(Watched& watched, uint32_t seen) {
    prMutexLock(&watched.mutex);
    PrTimePerf start = prTimePerfNow();
    while (watched.calls <= seen && prTimePerfMilliseconds(start, prTimePerfNow()) < 5000)
        prConditionWaitFor(&watched.changed, &watched.mutex, 100);
    uint32_t calls = watched.calls;
    prMutexUnlock(&watched.mutex);
    return calls;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a directory is made with the directories above it, and making it again succeeds") {
    String nested = pathOf("made/twice/deep");
    CHECK(prFileDirectoryCreate(systemFiles(), nested, PrFileDirectoryMode_Shared));
    CHECK(prFileDirectoryCreate(systemFiles(), nested, PrFileDirectoryMode_Shared));
    // A path that names a file is not a directory.
    REQUIRE(prFileWrite(systemFiles(), pathOf("made/file"), bytesOf("x")));
    CHECK(!prFileDirectoryCreate(systemFiles(), pathOf("made/file"), PrFileDirectoryMode_Shared));
    CHECK(prFileRemove(systemFiles(), pathOf("made/file")));
}

TEST_CASE("a directory made with a sync is made with the directories above it, and making it again succeeds") {
    String nested = pathOf("durable/twice/deep");
    CHECK(prFileDirectoryCreateWithSync(systemFiles(), nested, PrFileDirectoryMode_Private));
    PrFileInfo info{};
    CHECK(prFileInfo(systemFiles(), nested, &info));
    CHECK(prFileDirectoryCreateWithSync(systemFiles(), nested, PrFileDirectoryMode_Private));
    REQUIRE(prFileWrite(systemFiles(), pathOf("durable/file"), bytesOf("x")));
    CHECK(!prFileDirectoryCreateWithSync(systemFiles(), pathOf("durable/file"), PrFileDirectoryMode_Private));
    CHECK(prFileRemove(systemFiles(), pathOf("durable/file")));
}

TEST_CASE("a file is written whole, replaced while a mapping of it stays valid, and removed") {
    REQUIRE(prFileDirectoryCreate(systemFiles(), PR_FILE_TEST_DIR, PrFileDirectoryMode_Shared));
    String path = pathOf("written.txt");
    REQUIRE(prFileWrite(systemFiles(), path, bytesOf("first")));
    const PrBlob* first = prFileOpen(systemFiles(), path);
    REQUIRE(first != nullptr);
    CHECK(contentsOf(prBlobBytes(first)) == "first");

    REQUIRE(prFileWrite(systemFiles(), path, bytesOf("second, and longer")));
    const PrBlob* second = prFileOpen(systemFiles(), path);
    REQUIRE(second != nullptr);
    CHECK(contentsOf(prBlobBytes(second)) == "second, and longer");
    CHECK(contentsOf(prBlobBytes(first)) == "first");
    prBlobRelease(first);
    prBlobRelease(second);

    // An empty file opens as a blob of no bytes.
    REQUIRE(prFileWrite(systemFiles(), path, PrByteView{nullptr, 0}));
    const PrBlob* empty = prFileOpen(systemFiles(), path);
    REQUIRE(empty != nullptr);
    CHECK(prBlobBytes(empty).size == 0);
    prBlobRelease(empty);

    CHECK(prFileRemove(systemFiles(), path));
    CHECK(!prFileRemove(systemFiles(), path));
    CHECK(prFileOpen(systemFiles(), path) == nullptr);
    // A file in a directory that does not exist cannot be written.
    CHECK(!prFileWrite(systemFiles(), pathOf("missing/written.txt"), bytesOf("x")));
}

TEST_CASE("a durable write replaces the file whole, and leaves nothing beside it") {
    String directory = pathOf("durable-write");
    REQUIRE(prFileDirectoryCreate(systemFiles(), directory, PrFileDirectoryMode_Shared));
    String path = pathOf("durable-write/file");
    REQUIRE(prFileWriteDurable(systemFiles(), path, bytesOf("first")));
    REQUIRE(prFileWriteDurable(systemFiles(), path, bytesOf("second")));
    const PrBlob* written = prFileOpen(systemFiles(), path);
    REQUIRE(written != nullptr);
    CHECK(contentsOf(prBlobBytes(written)) == "second");
    prBlobRelease(written);
    uint32_t entries = 0;
    prFileDirectoryEachEntry(systemFiles(), directory, [](void* PR_NULLABLE context, const PrFileDirectoryEntry*) {
        ++*static_cast<uint32_t*>(context);
    }, &entries);
    CHECK(entries == 1);
    CHECK(!prFileWriteDurable(systemFiles(), pathOf("missing/written.txt"), bytesOf("x")));
    CHECK(prFileRemove(systemFiles(), path));
    CHECK(prFileRemove(systemFiles(), directory));
}

TEST_CASE("a handle reads and writes its file in place, at offsets, as another handle sees it") {
    REQUIRE(prFileDirectoryCreate(systemFiles(), PR_FILE_TEST_DIR, PrFileDirectoryMode_Shared));
    String path = pathOf("handle.bin");
    prFileRemove(systemFiles(), path);
    // Without Create, opening a missing file fails, as does a file in a missing directory, and opening a directory
    // always fails, each saying why.
    PrFileHandle* none = nullptr;
    CHECK(prFileHandleOpen(systemFiles(), path, PrFileAccess_Write, &none) == PrStatus_NotFound);
    CHECK(prFileHandleOpen(systemFiles(), path, PrFileAccess_Read, &none) == PrStatus_NotFound);
    CHECK(prFileHandleOpen(systemFiles(), format("{}/missing/file", PR_FILE_TEST_DIR), PrFileAccess_Create, &none) ==
        PrStatus_NotFound);
    CHECK(prFileHandleOpen(systemFiles(), PR_FILE_TEST_DIR, PrFileAccess_Read, &none) != PrStatus_Ok);
    CHECK(none == nullptr);

    PrFileHandle* writer = nullptr;

    prFileHandleOpen(systemFiles(), path, PrFileAccess_Create, &writer);
    REQUIRE(writer != nullptr);
    uint64_t size = 1;
    CHECK(prFileHandleSize(writer, &size));
    CHECK(size == 0);
    CHECK(prFileHandleWrite(writer, 0, bytesOf("hello")));
    // A write past the end fills the gap with zeros.
    CHECK(prFileHandleWrite(writer, 8, bytesOf("world")));
    CHECK(prFileHandleBarrier(writer));
    CHECK(prFileHandleFlush(writer));

    PrFileHandle* reader = nullptr;

    prFileHandleOpen(systemFiles(), path, PrFileAccess_Read, &reader);
    REQUIRE(reader != nullptr);
    CHECK(prFileHandleSize(reader, &size));
    CHECK(size == 13);
    char read[16] = {};
    size_t count = 0;
    CHECK(prFileHandleRead(reader, 0, read, sizeof(read), &count));
    CHECK(count == 13);
    CHECK(PrStringView{read, 13} == PrStringView{"hello\0\0\0world", 13});
    // The other handle sees an in-place write immediately, and a read past the end returns nothing.
    CHECK(prFileHandleWrite(writer, 1, bytesOf("ELL")));
    CHECK(prFileHandleRead(reader, 0, read, 5, &count));
    CHECK(count == 5);
    CHECK(PrStringView{read, 5} == "hELLo");
    CHECK(prFileHandleRead(reader, 13, read, 4, &count));
    CHECK(count == 0);
    CHECK(prFileHandleRead(reader, 100, read, 4, &count));
    CHECK(count == 0);
    // A read-only handle cannot write.
    CHECK(!prFileHandleWrite(reader, 0, bytesOf("x")));

    // Resizing truncates the file, or extends it with zeros.
    CHECK(prFileHandleResize(writer, 3));
    CHECK(prFileHandleSize(reader, &size));
    CHECK(size == 3);
    CHECK(prFileHandleResize(writer, 6));
    CHECK(prFileHandleRead(reader, 0, read, sizeof(read), &count));
    CHECK(count == 6);
    CHECK(PrStringView{read, 6} == PrStringView{"hEL\0\0\0", 6});
    prFileHandleClose(reader);

    // An open file can be removed, and its handle can still read it.
    CHECK(prFileRemove(systemFiles(), path));
    CHECK(prFileHandleRead(writer, 0, read, 3, &count));
    CHECK(count == 3);
    prFileHandleClose(writer);
    CHECK(prFileDirectorySync(systemFiles(), PR_FILE_TEST_DIR));
    CHECK(!prFileDirectorySync(systemFiles(), pathOf("missing")));
}

TEST_CASE("a private file is written whole") {
    REQUIRE(prFileDirectoryCreate(systemFiles(), PR_FILE_TEST_DIR, PrFileDirectoryMode_Shared));
    String path = pathOf("private.txt");
    REQUIRE(prFileWritePrivate(systemFiles(), path, bytesOf("secret")));
    const PrBlob* blob = prFileOpen(systemFiles(), path);
    REQUIRE(blob != nullptr);
    CHECK(PrStringView{reinterpret_cast<const char*>(prBlobBytes(blob).data), prBlobBytes(blob).size} == "secret");
    prBlobRelease(blob);
    CHECK(prFileRemove(systemFiles(), path));
}

TEST_CASE("handles that map a file share its memory, which grows the file to its size") {
    REQUIRE(prFileDirectoryCreate(systemFiles(), PR_FILE_TEST_DIR, PrFileDirectoryMode_Shared));
    String path = pathOf("mapped.bin");
    prFileRemove(systemFiles(), path);
    PrFileHandle* one = nullptr;
    PrFileHandle* two = nullptr;
    REQUIRE(prFileHandleOpen(systemFiles(), path, PrFileAccess_Create, &one) == PrStatus_Ok);
    REQUIRE(prFileHandleOpen(systemFiles(), path, PrFileAccess_Write, &two) == PrStatus_Ok);
    void* first = nullptr;
    PrStatus mapped = prFileHandleMap(one, 8192, &first);
    // A file system whose handles cannot share memory says so.
    if (mapped == PrStatus_NotSupported) {
        CHECK(first == nullptr);
        prFileHandleClose(one);
        prFileHandleClose(two);
        return;
    }
    REQUIRE(mapped == PrStatus_Ok);
    uint64_t size = 0;
    CHECK(prFileHandleSize(one, &size));
    CHECK(size == 8192);
    void* second = nullptr;
    REQUIRE(prFileHandleMap(two, 8192, &second) == PrStatus_Ok);
    // What one mapping writes, the other reads.
    static_cast<uint8_t*>(first)[5000] = 42;
    CHECK(static_cast<uint8_t*>(second)[5000] == 42);
    CHECK(static_cast<uint8_t*>(second)[0] == 0);
    // A handle opened to read maps nothing.
    PrFileHandle* reader = nullptr;
    REQUIRE(prFileHandleOpen(systemFiles(), path, PrFileAccess_Read, &reader) == PrStatus_Ok);
    void* none = nullptr;
    CHECK(prFileHandleMap(reader, 8192, &none) == PrStatus_NotAllowed);
    CHECK(none == nullptr);
    prFileHandleClose(reader);
    prFileHandleUnmap(one, first, 8192);
    prFileHandleUnmap(two, second, 8192);
    prFileHandleClose(one);
    prFileHandleClose(two);
    prFileRemove(systemFiles(), path);
}

TEST_CASE("a file's lock is held alone or shared, by handles of one process as of several") {
    REQUIRE(prFileDirectoryCreate(systemFiles(), PR_FILE_TEST_DIR, PrFileDirectoryMode_Shared));
    String path = pathOf("lock");
    PrFileHandle* first = nullptr;
    prFileHandleOpen(systemFiles(), path, PrFileAccess_Create, &first);
    PrFileHandle* second = nullptr;
    prFileHandleOpen(systemFiles(), path, PrFileAccess_Create, &second);
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);

    CHECK(prFileHandleLock(first, PrFileLock_Exclusive, false) == PrStatus_Ok);
    CHECK(prFileHandleLock(second, PrFileLock_Exclusive, false) == PrStatus_InvalidState);
    CHECK(prFileHandleLock(second, PrFileLock_Shared, false) == PrStatus_InvalidState);
    // The lock is advisory: the other handle can still write and read.
    CHECK(prFileHandleWrite(second, 0, bytesOf("data")));
    char read[4] = {};
    size_t count = 0;
    CHECK(prFileHandleRead(first, 0, read, 4, &count));
    CHECK(count == 4);

    // Shared locks coexist, and block an exclusive lock.
    CHECK(prFileHandleLock(first, PrFileLock_Shared, false) == PrStatus_Ok);
    CHECK(prFileHandleLock(second, PrFileLock_Shared, false) == PrStatus_Ok);
    CHECK(prFileHandleLock(first, PrFileLock_Exclusive, false) == PrStatus_InvalidState);
    // The failed change left the first handle with no lock.
    prFileHandleUnlock(second);
    CHECK(prFileHandleLock(second, PrFileLock_Exclusive, false) == PrStatus_Ok);
    prFileHandleUnlock(second);
    CHECK(prFileHandleLock(first, PrFileLock_Exclusive, false) == PrStatus_Ok);

    // Closing the holding handle releases the lock.
    prFileHandleClose(first);
    CHECK(prFileHandleLock(second, PrFileLock_Exclusive, false) == PrStatus_Ok);
    prFileHandleClose(second);

    // A handle that only reads may share the lock, but not hold it alone.
    PrFileHandle* reading = nullptr;
    REQUIRE(prFileHandleOpen(systemFiles(), path, PrFileAccess_Read, &reading) == PrStatus_Ok);
    CHECK(prFileHandleLock(reading, PrFileLock_Exclusive, false) == PrStatus_NotAllowed);
    CHECK(prFileHandleLock(reading, PrFileLock_Shared, false) == PrStatus_Ok);
    prFileHandleClose(reading);
    CHECK(prFileRemove(systemFiles(), path));
}

TEST_CASE("a lock that a handle waits for is taken once its holder closes" * doctest::skip(!prThreadSupported())) {
    REQUIRE(prFileDirectoryCreate(systemFiles(), PR_FILE_TEST_DIR, PrFileDirectoryMode_Shared));
    String path = pathOf("lock-wait");
    PrFileHandle* first = nullptr;
    prFileHandleOpen(systemFiles(), path, PrFileAccess_Create, &first);
    PrFileHandle* second = nullptr;
    prFileHandleOpen(systemFiles(), path, PrFileAccess_Create, &second);
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    REQUIRE(prFileHandleLock(first, PrFileLock_Exclusive, false) == PrStatus_Ok);
    struct Waiter {
        PrFileHandle* file;
        bool locked;
    } waiter{second, false};
    PrThread thread;
    prThreadStart(&thread, [](void* PR_NULLABLE context) {
        Waiter& w = *static_cast<Waiter*>(context);
        w.locked = prFileHandleLock(w.file, PrFileLock_Exclusive, true) == PrStatus_Ok;
    }, &waiter);
    prThreadSleep(20);
    prFileHandleClose(first);
    prThreadJoin(&thread);
    CHECK(waiter.locked);
    prFileHandleClose(second);
    CHECK(prFileRemove(systemFiles(), path));
}

TEST_CASE("a file's info is its kind, its size and when it changed") {
    REQUIRE(prFileDirectoryCreate(systemFiles(), pathOf("info"), PrFileDirectoryMode_Shared));
    String path = pathOf("info/sized.txt");
    PrTimeSystem before = prTimeSystemNow();
    REQUIRE(prFileWrite(systemFiles(), path, bytesOf("12345")));
    PrFileInfo info{};
    REQUIRE(prFileInfo(systemFiles(), path, &info));
    CHECK(info.kind == PrFileKind_Regular);
    CHECK(info.size == 5);
    // File systems record times more coarsely than the system time reads them.
    CHECK(prTimeSystemMilliseconds(before, info.modified) > -2000.0);
    CHECK(prTimeSystemMilliseconds(info.modified, prTimeSystemNow()) > -2000.0);
    REQUIRE(prFileInfo(systemFiles(), pathOf("info"), &info));
    CHECK(info.kind == PrFileKind_Directory);
    CHECK(info.size == 0);
    CHECK(!prFileInfo(systemFiles(), pathOf("info/missing"), &info));
    CHECK(info.kind == PrFileKind_None);
    CHECK(prFileRemove(systemFiles(), path));
}

TEST_CASE("two spellings of a path name the same file, and two files are not the same") {
    REQUIRE(prFileDirectoryCreate(systemFiles(), pathOf("same/inner"), PrFileDirectoryMode_Shared));
    String path = pathOf("same/inner/file.txt");
    REQUIRE(prFileWrite(systemFiles(), path, bytesOf("x")));
    REQUIRE(prFileWrite(systemFiles(), pathOf("same/other.txt"), bytesOf("x")));
    CHECK(prFileSame(systemFiles(), path, path));
    CHECK(prFileSame(systemFiles(), path, pathOf("same/inner/../inner/./file.txt")));
#if defined(_WIN32)
    String backslashed;
    for (char c : path)
        backslashed.append(c == '/' ? '\\' : c);
    CHECK(prFileSame(systemFiles(), path, backslashed));
#endif
    CHECK(prFileSame(systemFiles(), pathOf("same/inner"), pathOf("same/inner/")));
    CHECK(!prFileSame(systemFiles(), path, pathOf("same/other.txt")));
    CHECK(!prFileSame(systemFiles(), path, pathOf("same/missing.txt")));
    CHECK(!prFileSame(systemFiles(), pathOf("same/missing.txt"), pathOf("same/missing.txt")));
    CHECK(prFileRemove(systemFiles(), path));
    CHECK(prFileRemove(systemFiles(), pathOf("same/other.txt")));
}

TEST_CASE("a directory's entries are its files and directories, without its links to itself and its parent") {
    REQUIRE(prFileDirectoryCreate(systemFiles(), pathOf("listed/inner"), PrFileDirectoryMode_Shared));
    REQUIRE(prFileWrite(systemFiles(), pathOf("listed/a.txt"), bytesOf("a")));
    REQUIRE(prFileWrite(systemFiles(), pathOf("listed/b.txt"), bytesOf("bb")));
    Array<ListedEntry> entries;
    auto collect = [](void* context, const PrFileDirectoryEntry* entry) {
        static_cast<Array<ListedEntry>*>(context)->push(ListedEntry{.name = String(entry->name), .info = entry->info});
    };
    REQUIRE(prFileDirectoryEachEntry(systemFiles(), pathOf("listed"), collect, &entries));
    sortItems(entries.span(), [](const ListedEntry& a, const ListedEntry& b) { return prStringCompare(a.name, b.name) < 0; });
    REQUIRE(entries.count() == 3);
    CHECK(entries[0].name == "a.txt");
    CHECK(entries[0].info.kind == PrFileKind_Regular);
    CHECK(entries[1].name == "b.txt");
    CHECK(entries[1].info.size == 2);
    CHECK(entries[2].name == "inner");
    CHECK(entries[2].info.kind == PrFileKind_Directory);
    CHECK(!prFileDirectoryEachEntry(systemFiles(), pathOf("listed/a.txt"), collect, &entries));
    CHECK(!prFileDirectoryEachEntry(systemFiles(), pathOf("listed/missing"), collect, &entries));
    CHECK(prFileRemove(systemFiles(), pathOf("listed/a.txt")));
    // A directory that holds files stays, and an empty one is removed.
    CHECK(!prFileRemove(systemFiles(), pathOf("listed")));
    CHECK(prFileRemove(systemFiles(), pathOf("listed/b.txt")));
    CHECK(prFileRemove(systemFiles(), pathOf("listed/inner")));
    CHECK(prFileRemove(systemFiles(), pathOf("listed")));
    PrFileInfo removed{};
    CHECK(!prFileInfo(systemFiles(), pathOf("listed"), &removed));
}

TEST_CASE("the platform names each of the user's directories, and they differ") {
    PrRawString directories[PrFileLocation_Count];
    for (uint32_t i = 0; i < PrFileLocation_Count; ++i)
        directories[i] = prFileLocationPath(systemFiles(), PrFileLocation(i));
#if defined(__EMSCRIPTEN__)
    // The web keeps no directories for the user, unless the host that runs the program names its home.
    if (prRawStringIsEmpty(&directories[PrFileLocation_Cache]) && prRawStringIsEmpty(&directories[PrFileLocation_Data]))
        return;
#endif
    for (PrRawString& directory : directories) {
        PrStringView view = prRawStringView(&directory);
        REQUIRE(view.size != 0);
#if defined(_WIN32)
        CHECK(view.size > 2);
        CHECK(view.data[1] == ':');
#else
        CHECK(view.data[0] == '/');
#endif
    }
    for (uint32_t i = 0; i < PrFileLocation_Count; ++i) {
        for (uint32_t j = i + 1; j < PrFileLocation_Count; ++j)
            CHECK(prRawStringView(&directories[i]) != prRawStringView(&directories[j]));
    }
    for (PrRawString& directory : directories)
        prRawStringReset(&directory);
}

TEST_CASE("the working directory is absolute, and a relative path under it names the file that the path names") {
    PrRawString working = prFileWorkingDirectory(systemFiles());
    REQUIRE(prFilePathIsAbsolute(prRawStringView(&working)));
    REQUIRE(prFileDirectoryCreate(systemFiles(), pathOf("working"), PrFileDirectoryMode_Shared));
    String file = pathOf("working/named.txt");
    REQUIRE(prFileWrite(systemFiles(), file, bytesOf("named")));
    String resolved = absolute(file, prRawStringView(&working));
    prRawStringReset(&working);
    CHECK(prFileSame(systemFiles(), resolved, file));
    CHECK(prFileRemove(systemFiles(), file));
}

TEST_CASE("a file moves or copies to an unused name with its contents, and never replaces an existing file") {
    REQUIRE(prFileDirectoryCreate(systemFiles(), pathOf("moved/into"), PrFileDirectoryMode_Shared));
    String original = pathOf("moved/original.txt");
    String moved = pathOf("moved/into/moved.txt");
    String copied = pathOf("moved/copied.txt");
    String taken = pathOf("moved/taken.txt");
    REQUIRE(prFileWrite(systemFiles(), original, bytesOf("contents")));
    REQUIRE(prFileWrite(systemFiles(), taken, bytesOf("other")));

    CHECK(prFileCopy(systemFiles(), original, copied) == PrStatus_Ok);
    CHECK(prFileCopy(systemFiles(), original, taken) == PrStatus_NotAllowed);
    CHECK(prFileCopy(systemFiles(), pathOf("moved/missing.txt"), pathOf("moved/never.txt")) == PrStatus_NotFound);
    CHECK(prFileCopy(systemFiles(), pathOf("moved/into"), pathOf("moved/never.txt")) == PrStatus_NotFound);
    PrFileInfo source{};
    PrFileInfo copy{};
    REQUIRE(prFileInfo(systemFiles(), original, &source));
    REQUIRE(prFileInfo(systemFiles(), copied, &copy));
    CHECK(copy.size == source.size);
    // The copy keeps the time of the original's last change, as coarsely as the file system records it.
    double apart = prTimeSystemMilliseconds(source.modified, copy.modified);
    CHECK(apart > -2000.0);
    CHECK(apart < 2000.0);

    CHECK(prFileMove(systemFiles(), original, taken) == PrStatus_NotAllowed);
    CHECK(prFileMove(systemFiles(), original, pathOf("moved/into")) == PrStatus_NotAllowed);
    CHECK(prFileMove(systemFiles(), original, moved) == PrStatus_Ok);
    CHECK(prFileMove(systemFiles(), original, pathOf("moved/again.txt")) == PrStatus_NotFound);
    PrFileSystem* fs = systemFiles();
    const PrBlob* blobs[3] = {prFileOpen(fs, moved), prFileOpen(fs, copied), prFileOpen(fs, taken)};
    PrStringView expected[3] = {"contents", "contents", "other"};
    for (uint32_t i = 0; i < 3; ++i) {
        REQUIRE(blobs[i] != nullptr);
        CHECK(contentsOf(prBlobBytes(blobs[i])) == expected[i]);
        prBlobRelease(blobs[i]);
    }

    CHECK(prFileRemove(systemFiles(), moved));
    CHECK(prFileRemove(systemFiles(), copied));
    CHECK(prFileRemove(systemFiles(), taken));
    CHECK(prFileRemove(systemFiles(), pathOf("moved/into")));
    CHECK(prFileRemove(systemFiles(), pathOf("moved")));
}

TEST_CASE("a watch calls back when a file is added to its directory, renamed in it or removed from it") {
    REQUIRE(prFileDirectoryCreate(systemFiles(), pathOf("watched"), PrFileDirectoryMode_Shared));
    Watched watched{};
    prMutexInit(&watched.mutex);
    prConditionInit(&watched.changed);
    PrFileWatch* watch = prFileWatchCreate(systemFiles(), pathOf("watched"), watchCalled, &watched);
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__EMSCRIPTEN__))
    REQUIRE(watch != nullptr);
#endif
    CHECK(prFileWatchCreate(systemFiles(), pathOf("watched/missing"), watchCalled, &watched) == nullptr);
    if (watch != nullptr) {
        REQUIRE(prFileWrite(systemFiles(), pathOf("watched/added.txt"), bytesOf("x")));
        uint32_t added = waitForCall(watched, 0);
        CHECK(added > 0);
        REQUIRE(prFileMove(systemFiles(), pathOf("watched/added.txt"), pathOf("watched/renamed.txt")) == PrStatus_Ok);
        uint32_t renamed = waitForCall(watched, added);
        CHECK(renamed > added);
        REQUIRE(prFileRemove(systemFiles(), pathOf("watched/renamed.txt")));
        CHECK(waitForCall(watched, renamed) > renamed);
        prFileWatchDestroy(watch);
    }
    prFileWatchDestroy(nullptr);
    prConditionReset(&watched.changed);
    prMutexReset(&watched.mutex);
    CHECK(prFileRemove(systemFiles(), pathOf("watched")));
}

TEST_CASE("a file replaces another in one rename, and a missing file replaces nothing") {
    REQUIRE(prFileDirectoryCreate(systemFiles(), pathOf("replaced"), PrFileDirectoryMode_Shared));
    String from = pathOf("replaced/new.txt");
    String to = pathOf("replaced/old.txt");
    REQUIRE(prFileWrite(systemFiles(), from, bytesOf("new")));
    REQUIRE(prFileWrite(systemFiles(), to, bytesOf("old")));
    CHECK(prFileReplace(systemFiles(), from, to) == PrStatus_Ok);
    PrFileInfo info{};
    CHECK(!prFileInfo(systemFiles(), from, &info));
    const PrBlob* blob = prFileOpen(systemFiles(), to);
    REQUIRE(blob != nullptr);
    CHECK(prStringFromBytes(prBlobBytes(blob)) == "new");
    prBlobRelease(blob);
    CHECK(prFileReplace(systemFiles(), from, to) == PrStatus_NotFound);
    CHECK(prFileRemove(systemFiles(), to));
}

TEST_CASE("a blob source of a file reads the file's current contents each time") {
    String path = pathOf("blob_source.txt");
    REQUIRE(prFileDirectoryCreate(systemFiles(), PR_FILE_TEST_DIR, PrFileDirectoryMode_Shared));
    REQUIRE(prFileWrite(systemFiles(), path, bytesOf("first")));
    const PrBlobSource* file = prFileSource(systemFiles(), path);
    const PrBlob* read = nullptr;
    REQUIRE(prBlobSourceRead(file, prBlobRangeWhole(), &read) == PrStatus_Ok);
    CHECK(prStringFromBytes(prBlobBytes(read)) == "first");
    prBlobRelease(read);
    REQUIRE(prFileWrite(systemFiles(), path, bytesOf("second")));
    REQUIRE(prBlobSourceRead(file, prBlobRangeWhole(), &read) == PrStatus_Ok);
    CHECK(prStringFromBytes(prBlobBytes(read)) == "second");
    prBlobRelease(read);
    REQUIRE(prFileRemove(systemFiles(), path));
    CHECK(prBlobSourceRead(file, prBlobRangeWhole(), &read) == PrStatus_Io);
    CHECK(read == nullptr);
    prBlobSourceRelease(file);
}

TEST_CASE("a subtree reads and writes only the files under its root, and a read-only one writes none") {
    REQUIRE(prFileDirectoryCreate(systemFiles(), pathOf("subtree/inner"), PrFileDirectoryMode_Shared));
    REQUIRE(prFileWrite(systemFiles(), pathOf("outside.txt"), bytesOf("outside")));
    PrFileSystem* subtree = prFileSystemCreateSubtree(systemFiles(), pathOf("subtree"), PrFileSubtreeAccess_Write);
    CHECK(prFileWrite(subtree, "inner/made.txt", bytesOf("made")));
    const PrBlob* blob = prFileOpen(systemFiles(), pathOf("subtree/inner/made.txt"));
    REQUIRE(blob != nullptr);
    CHECK(prStringFromBytes(prBlobBytes(blob)) == "made");
    prBlobRelease(blob);
    // A path that could reach outside the root names nothing.
    CHECK(prFileOpen(subtree, "../outside.txt") == nullptr);
    CHECK(!prFileWrite(subtree, "../outside.txt", bytesOf("changed")));
    CHECK(!prFileWrite(subtree, pathOf("outside.txt"), bytesOf("changed")));
    PrRawString location = prFileLocationPath(subtree, PrFileLocation_Home);
    CHECK(prRawStringIsNull(&location));

    PrFileSystem* reader = prFileSystemCreateSubtree(systemFiles(), pathOf("subtree"), PrFileSubtreeAccess_Read);
    blob = prFileOpen(reader, "inner/made.txt");
    REQUIRE(blob != nullptr);
    prBlobRelease(blob);
    CHECK(!prFileWrite(reader, "inner/made.txt", bytesOf("changed")));
    CHECK(!prFileRemove(reader, "inner/made.txt"));
    PrFileHandle* handle = nullptr;
    CHECK(prFileHandleOpen(reader, "inner/made.txt", PrFileAccess_Write, &handle) == PrStatus_NotAllowed);
    CHECK(handle == nullptr);
    REQUIRE(prFileHandleOpen(reader, "inner/made.txt", PrFileAccess_Read, &handle) == PrStatus_Ok);
    prFileHandleClose(handle);
    prFileSystemDestroy(reader);

    CHECK(prFileRemove(subtree, "inner/made.txt"));
    prFileSystemDestroy(subtree);
    CHECK(prFileRemove(systemFiles(), pathOf("outside.txt")));
}

TEST_CASE("the public headers compile as C") {
    CHECK(prTestFileCApi() == 0);
}
