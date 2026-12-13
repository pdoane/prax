// storage_compare: what lib/storage's database costs beside SQLite's on the same work. ./dev.sh compare storage runs
// it.
//
// Each engine holds a table of kRecords records, with keys of kKeyBytes and values of kValueBytes, in a directory of
// its own: lib/storage as an ordered map of keys to values, and SQLite as a WITHOUT ROWID table keyed by its BLOB key,
// in WAL mode, which lets readers and a writer of other processes run beside each other, as lib/storage does. Each
// engine keeps the same page cache, kCacheBytes.
//
// A commit is ordered or durable. An ordered commit follows the commits before it on the disk, and a power loss may
// lose it but leaves the database as of a commit: lib/storage's PrStorageDurability_Ordered, and SQLite's
// synchronous=NORMAL in WAL mode. A durable commit is on the disk when it returns: PrStorageDurability_Durable, and
// SQLite's synchronous=FULL. Both flush with F_FULLFSYNC where the system has it, since fsync there leaves the data in
// the drive's cache: SQLite with fullfsync and checkpoint_fullfsync on.
//
// Before any case is measured, both engines make the same writes, of one record and of many, and every record must then
// read the same in both. A case that runs beside another process starts a writer of the same engine (--writer), which
// commits one record at a time, ordered, to records of its own (kWriterRecords past the table's), until the case ends.
// A row is one engine's cost of one call of a case, averaged over a span of calls that holds the work each engine does
// only now and then (measureSpan): {"engine", "name", "time", "counts"}, written as a JSON array. lib/storage's rows
// are filed as prax, and SQLite's as sqlite.
//
// Usage: storage_compare --directory DIR [--repeat NAME [--engine NAME]] [NAME...]
//        storage_compare --writer ENGINE DIR
//
// DIR is where the databases are made, emptied first. --repeat runs the case named NAME on the named engine, prax by
// default, over and over for kHarnessRepeatSeconds, so that a profiler can sample it. It prints nothing. Names, if
// given, choose the cases to run. --writer is the writer that a case starts, which commits until it is killed.

#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/random.h"
#include "pr/storage_database.h"

#include "sqlite3.h"
#include "tools/harness/harness.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <signal.h>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern char** environ;

using namespace harness;

namespace {

constexpr uint32_t kRecords = 100000;
constexpr uint32_t kKeyBytes = 16;
constexpr uint32_t kValueBytes = 100;
constexpr uint64_t kCacheBytes = 8 << 20;
constexpr uint32_t kWriterRecords = 1000;

// The key of record `index`: its number, in decimal digits that sort as the numbers do.
std::string keyOf(uint32_t index) {
    char key[kKeyBytes + 1];
    snprintf(key, sizeof key, "record:%09u", index);
    return std::string(key, kKeyBytes);
}

// The value of record `index` as of its write `version`: bytes that differ with both.
std::string valueOf(uint32_t index, uint64_t version) {
    PrRandom random{.state = (uint64_t(index) << 32) ^ version};
    std::string value(kValueBytes, '\0');
    for (uint32_t i = 0; i < kValueBytes; i += 8) {
        uint64_t bits = prRandomU64(&random);
        memcpy(&value[i], &bits, kValueBytes - i < 8 ? kValueBytes - i : 8);
    }
    return value;
}

bool fail(const char* engine, const char* what) {
    fprintf(stderr, "%s: %s failed\n", engine, what);
    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// Engines

// lib/storage's database.
struct Prax {
    PrFileSystem* fs = nullptr;
    std::string path;
    PrStorageDatabase* database = nullptr;
    PrStorageBatch* batch = prStorageBatchCreate();

    ~Prax() {
        close();
        prStorageBatchDestroy(batch);
    }

    bool open() {
        PrStorageDatabaseOptions options = prStorageDatabaseOptionsDefault();
        options.cacheLimit = kCacheBytes;
        return prStorageDatabaseOpen(fs, path, &options, &database) == PrStatus_Ok;
    }

    void close() {
        prStorageDatabaseClose(database);
        database = nullptr;
    }

    // Writes `count` records in one commit: those that `index` gives, each at `version`.
    bool write(uint32_t count, bool durable, const std::function<uint32_t(uint32_t)>& index, uint64_t version) {
        prStorageBatchClear(batch);
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t at = index(i);
            std::string key = keyOf(at);
            std::string value = valueOf(at, version);
            prStorageBatchPut(batch, PrByteView{reinterpret_cast<const uint8_t*>(key.data()), key.size()},
                PrByteView{reinterpret_cast<const uint8_t*>(value.data()), value.size()});
        }
        prStorageBatchSetDurability(batch, durable ? PrStorageDurability_Durable : PrStorageDurability_Ordered);
        return prStorageDatabaseCommit(database, batch) == PrStatus_Ok;
    }

    // Reads the records that `index` gives, `count` of them in one snapshot, and returns a byte of each ORed together,
    // or -1 if a read fails.
    int read(uint32_t count, const std::function<uint32_t(uint32_t)>& index, std::string* value = nullptr) {
        PrStorageSnapshot* snapshot = nullptr;
        if (prStorageDatabaseSnapshot(database, &snapshot) != PrStatus_Ok)
            return -1;
        int bits = 0;
        for (uint32_t i = 0; i < count && bits >= 0; ++i) {
            std::string key = keyOf(index(i));
            PrByteView bytes{};
            if (prStorageSnapshotRead(snapshot, PrByteView{reinterpret_cast<const uint8_t*>(key.data()), key.size()},
                    &bytes) != PrStatus_Ok) {
                bits = -1;
                break;
            }
            bits |= bytes.data[bytes.size - 1];
            if (value != nullptr)
                value->assign(reinterpret_cast<const char*>(bytes.data), bytes.size);
        }
        prStorageSnapshotRelease(snapshot);
        return bits;
    }

    // Reads `count` records in key order from record `first`, and returns a byte of each ORed together, or -1 if the
    // scan fails or ends first.
    int scan(uint32_t first, uint32_t count) {
        PrStorageSnapshot* snapshot = nullptr;
        if (prStorageDatabaseSnapshot(database, &snapshot) != PrStatus_Ok)
            return -1;
        PrStorageCursor* cursor = prStorageCursorCreate(snapshot);
        std::string key = keyOf(first);
        prStorageCursorSeek(cursor, PrByteView{reinterpret_cast<const uint8_t*>(key.data()), key.size()});
        int bits = 0;
        for (uint32_t i = 0; i < count; ++i) {
            PrByteView found{}, value{};
            if (prStorageCursorNext(cursor, &found, &value) != PrStatus_Ok) {
                bits = -1;
                break;
            }
            bits |= value.data[value.size - 1];
        }
        prStorageCursorDestroy(cursor);
        prStorageSnapshotRelease(snapshot);
        return bits;
    }
};

// SQLite, in WAL mode.
struct Sqlite {
    std::string path;
    sqlite3* db = nullptr;
    sqlite3_stmt* get = nullptr;
    sqlite3_stmt* put = nullptr;
    sqlite3_stmt* range = nullptr;
    bool durable = false;

    ~Sqlite() { close(); }

    bool exec(const char* sql) { return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK; }

    bool open() {
        std::filesystem::create_directories(path);
        std::string file = path + "/data.sqlite";
        if (sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK)
            return false;
        sqlite3_busy_timeout(db, 60000);
        char cache[64];
        snprintf(cache, sizeof cache, "PRAGMA cache_size=-%llu", (unsigned long long)(kCacheBytes >> 10));
        durable = false;
        bool ok = exec("PRAGMA journal_mode=WAL") && exec("PRAGMA synchronous=NORMAL") &&
            exec("PRAGMA fullfsync=ON") && exec("PRAGMA checkpoint_fullfsync=ON") && exec(cache) &&
            exec("CREATE TABLE IF NOT EXISTS kv(k BLOB PRIMARY KEY, v BLOB NOT NULL) WITHOUT ROWID");
        ok = ok && sqlite3_prepare_v3(db, "SELECT v FROM kv WHERE k=?", -1, SQLITE_PREPARE_PERSISTENT, &get,
            nullptr) == SQLITE_OK;
        ok = ok && sqlite3_prepare_v3(db, "INSERT OR REPLACE INTO kv(k, v) VALUES(?, ?)", -1,
            SQLITE_PREPARE_PERSISTENT, &put, nullptr) == SQLITE_OK;
        ok = ok && sqlite3_prepare_v3(db, "SELECT v FROM kv WHERE k>=? ORDER BY k LIMIT ?", -1,
            SQLITE_PREPARE_PERSISTENT, &range, nullptr) == SQLITE_OK;
        return ok;
    }

    void close() {
        sqlite3_finalize(get);
        sqlite3_finalize(put);
        sqlite3_finalize(range);
        get = put = range = nullptr;
        sqlite3_close(db);
        db = nullptr;
    }

    bool setDurable(bool wanted) {
        if (wanted == durable)
            return true;
        durable = wanted;
        return exec(wanted ? "PRAGMA synchronous=FULL" : "PRAGMA synchronous=NORMAL");
    }

    bool write(uint32_t count, bool wantDurable, const std::function<uint32_t(uint32_t)>& index, uint64_t version) {
        if (!setDurable(wantDurable) || !exec("BEGIN IMMEDIATE"))
            return false;
        bool ok = true;
        for (uint32_t i = 0; i < count && ok; ++i) {
            uint32_t at = index(i);
            std::string key = keyOf(at);
            std::string value = valueOf(at, version);
            sqlite3_bind_blob(put, 1, key.data(), int(key.size()), SQLITE_TRANSIENT);
            sqlite3_bind_blob(put, 2, value.data(), int(value.size()), SQLITE_TRANSIENT);
            ok = sqlite3_step(put) == SQLITE_DONE;
            sqlite3_reset(put);
        }
        if (!ok) {
            exec("ROLLBACK");
            return false;
        }
        return exec("COMMIT");
    }

    int read(uint32_t count, const std::function<uint32_t(uint32_t)>& index, std::string* value = nullptr) {
        // Several reads share one read transaction, as they share one snapshot in lib/storage.
        bool many = count > 1;
        if (many && !exec("BEGIN"))
            return -1;
        int bits = 0;
        for (uint32_t i = 0; i < count && bits >= 0; ++i) {
            std::string key = keyOf(index(i));
            sqlite3_bind_blob(get, 1, key.data(), int(key.size()), SQLITE_STATIC);
            if (sqlite3_step(get) == SQLITE_ROW) {
                const uint8_t* bytes = static_cast<const uint8_t*>(sqlite3_column_blob(get, 0));
                int size = sqlite3_column_bytes(get, 0);
                bits |= bytes[size - 1];
                if (value != nullptr)
                    value->assign(reinterpret_cast<const char*>(bytes), size_t(size));
            } else {
                bits = -1;
            }
            sqlite3_reset(get);
        }
        if (many && !exec("COMMIT"))
            return -1;
        return bits;
    }

    int scan(uint32_t first, uint32_t count) {
        std::string key = keyOf(first);
        sqlite3_bind_blob(range, 1, key.data(), int(key.size()), SQLITE_STATIC);
        sqlite3_bind_int(range, 2, int(count));
        int bits = 0;
        uint32_t found = 0;
        while (sqlite3_step(range) == SQLITE_ROW) {
            const uint8_t* bytes = static_cast<const uint8_t*>(sqlite3_column_blob(range, 0));
            bits |= bytes[sqlite3_column_bytes(range, 0) - 1];
            ++found;
        }
        sqlite3_reset(range);
        return found == count ? bits : -1;
    }
};

// ---------------------------------------------------------------------------------------------------------------------
// Writers in other processes

// Commits one record at a time, ordered, to the database of `engine` in `directory`, until the process is killed. Says
// "ready" on standard output once it has committed.
template <typename Engine>
int runWriter(Engine& engine) {
    if (!engine.open())
        return 1;
    PrRandom random{.state = 0x5eed0001};
    bool told = false;
    for (uint64_t version = 1u << 30;; ++version) {
        uint32_t at = kRecords + prRandomU32Below(&random, kWriterRecords);
        if (!engine.write(1, false, [&](uint32_t) { return at; }, version))
            return 1;
        if (!told) {
            fputs("ready\n", stdout);
            fflush(stdout);
            told = true;
        }
    }
}

// A writer that a case starts in another process (--writer), which it stops.
struct Writer {
    pid_t pid = 0;

    bool start(const char* program, const char* engine, const std::string& directory) {
        int pipes[2];
        if (pipe(pipes) != 0)
            return false;
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, pipes[1], STDOUT_FILENO);
        posix_spawn_file_actions_addclose(&actions, pipes[0]);
        std::string dir = directory;
        char* argv[] = {
            const_cast<char*>(program),
            const_cast<char*>("--writer"),
            const_cast<char*>(engine),
            dir.data(),
            nullptr,
        };
        int spawned = posix_spawn(&pid, program, &actions, nullptr, argv, environ);
        posix_spawn_file_actions_destroy(&actions);
        ::close(pipes[1]);
        char line[8] = {};
        bool ready = spawned == 0 && read(pipes[0], line, 6) == 6 && strncmp(line, "ready\n", 6) == 0;
        ::close(pipes[0]);
        if (!ready)
            stop();
        return ready;
    }

    void stop() {
        if (pid <= 0)
            return;
        kill(pid, SIGKILL);
        int status = 0;
        waitpid(pid, &status, 0);
        pid = 0;
    }

    ~Writer() { stop(); }
};

// ---------------------------------------------------------------------------------------------------------------------
// Cases

// A case: what one call does to an engine, and whether another process writes meanwhile.
struct Case {
    const char* name;
    bool contended;
};

// The cases. None measures a commit beside a writer: the processes' commits share work that falls to whichever reaches
// it, as SQLite's checkpoint falls to the commit that fills the WAL, so one call's cost would say more of the other
// process than of the engine.
const std::vector<Case>& cases() {
    static const std::vector<Case> all = {
        {"read 1", false},
        {"read 100, one snapshot", false},
        {"scan 1000", false},
        {"write 1, ordered", false},
        {"write 1, durable", false},
        {"write 100, ordered", false},
        {"open and read 1", false},
        {"load 100000", false},
        {"read 1, beside a writer", true},
    };
    return all;
}

// What a call of the case named `name` does to `engine`, whose records `random` and `version` choose and number.
template <typename Engine>
std::function<bool()> callOf(const char* name, Engine& engine, PrRandom& random, uint64_t& version) {
    auto any = [&random](uint32_t) { return prRandomU32Below(&random, kRecords); };
    std::string n = name;
    if (n == "read 1" || n == "read 1, beside a writer")
        return [&engine, any] { return engine.read(1, any) >= 0; };
    if (n == "read 100, one snapshot")
        return [&engine, any] { return engine.read(100, any) >= 0; };
    if (n == "scan 1000")
        return [&engine, &random] { return engine.scan(prRandomU32Below(&random, kRecords - 1000), 1000) >= 0; };
    if (n == "write 1, ordered")
        return [&engine, any, &version] { return engine.write(1, false, any, ++version); };
    if (n == "write 1, durable")
        return [&engine, any, &version] { return engine.write(1, true, any, ++version); };
    if (n == "write 100, ordered")
        return [&engine, any, &version] { return engine.write(100, false, any, ++version); };
    if (n == "open and read 1") {
        return [&engine, any] {
            engine.close();
            return engine.open() && engine.read(1, any) >= 0;
        };
    }
    // Load: the table made anew, every record written in one commit.
    return [&engine, &version] {
        engine.close();
        std::filesystem::remove_all(engine.path);
        return engine.open() && engine.write(kRecords, true, [](uint32_t i) { return i; }, ++version);
    };
}

// Makes the engine's table of kRecords records, from nothing.
template <typename Engine>
bool load(Engine& engine) {
    engine.close();
    std::filesystem::remove_all(engine.path);
    return engine.open() && engine.write(kRecords, true, [](uint32_t i) { return i; }, 0);
}

// Makes the same writes in both engines, through each kind of commit, and returns true if every record of the table
// then reads the same in both.
bool agree(Prax& prax, Sqlite& sqlite) {
    for (const char* name : {"write 1, ordered", "write 1, durable", "write 100, ordered"}) {
        PrRandom ourRandom{.state = 0xa9ee};
        PrRandom theirRandom{.state = 0xa9ee};
        uint64_t ourVersion = 1u << 20;
        uint64_t theirVersion = 1u << 20;
        std::function<bool()> ours = callOf(name, prax, ourRandom, ourVersion);
        std::function<bool()> theirs = callOf(name, sqlite, theirRandom, theirVersion);
        for (uint32_t i = 0; i < 20; ++i) {
            if (!ours() || !theirs())
                return fail("both", name);
        }
    }
    for (uint32_t i = 0; i < kRecords; ++i) {
        std::string ours;
        std::string theirs;
        if (prax.read(1, [i](uint32_t) { return i; }, &ours) < 0 ||
                sqlite.read(1, [i](uint32_t) { return i; }, &theirs) < 0 || ours != theirs) {
            fprintf(stderr, "record %u reads differently in the engines\n", i);
            return false;
        }
    }
    return true;
}

void writeRow(bool first, const char* engine, const char* name, const HarnessCounters& cost) {
    PrTextBuffer row{};
    prTextBufferAppend(&row, first ? "\n  {\"engine\": " : ",\n  {\"engine\": ");
    harnessWriteString(&row, engine);
    prTextBufferAppend(&row, ", \"name\": ");
    harnessWriteString(&row, name);
    harnessAppendFormat(&row, ", \"time\": %.9g", cost.millis);
    HarnessCounts counts{};
    harnessCountsAdd(&counts, "time", cost);
    harnessCountsWrite(&counts, &row);
    prTextBufferAppend(&row, "}");
    printf("%.*s", int(row.size), row.data);
    prTextBufferReset(&row);
}

// Returns the cost of one call of `run`, averaged over a span of at least kSpanCalls calls and kSpanMillis, after one
// call that fills the caches. Each engine does some of its work only now and then, as SQLite checkpoints its log and
// lib/storage makes ordered commits durable once enough wait, so one call, or a short batch, may or may not hold it: a
// span long enough holds its share.
template <typename Run>
HarnessCounters measureSpan(Run run) {
    constexpr uint32_t kSpanCalls = 64;
    constexpr double kSpanMillis = 1500;
    run();
    HarnessCounters from = harnessCounters();
    uint32_t calls = 0;
    HarnessCounters spent{};
    while (calls < kSpanCalls || spent.millis < kSpanMillis) {
        run();
        ++calls;
        spent = harnessSpent(from, harnessCounters());
    }
    return harnessEach(spent, calls);
}

// Measures the case `c` on `engine`, with a writer of the engine in another process if the case has one. Returns false
// if a call failed.
template <typename Engine>
bool measure(const char* program, const char* engineName, Engine& engine, const Case& c, const std::string& directory,
        bool repeat, HarnessCounters* cost) {
    Writer writer;
    if (c.contended && !writer.start(program, engineName, directory))
        return fail(engineName, "starting the writer");
    PrRandom random{.state = 0x5eed};
    uint64_t version = 1;
    std::function<bool()> call = callOf(c.name, engine, random, version);
    bool ok = true;
    auto run = [&] { ok = call() && ok; };
    if (repeat)
        harnessRepeat(run);
    else
        *cost = measureSpan(run);
    return ok || fail(engineName, c.name);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    if (argc == 4 && strcmp(argv[1], "--writer") == 0) {
        if (strcmp(argv[2], "sqlite") == 0) {
            Sqlite sqlite{.path = std::string(argv[3]) + "/sqlite"};
            return runWriter(sqlite);
        }
        Prax prax{.fs = prFileSystemCreate(PrFileBackend_Default), .path = std::string(argv[3]) + "/prax"};
        return runWriter(prax);
    }
    const char* directory = nullptr;
    const char* repeated = nullptr;
    const char* repeatedEngine = "prax";
    std::vector<const char*> chosen;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--directory") == 0 && i + 1 < argc)
            directory = argv[++i];
        else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc)
            repeated = argv[++i];
        else if (strcmp(argv[i], "--engine") == 0 && i + 1 < argc)
            repeatedEngine = argv[++i];
        else
            chosen.push_back(argv[i]);
    }
    if (directory == nullptr) {
        fprintf(stderr, "usage: storage_compare --directory DIR [--repeat NAME [--engine NAME]] [NAME...]\n");
        return 2;
    }
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    Prax prax{.fs = prFileSystemCreate(PrFileBackend_Default), .path = std::string(directory) + "/prax"};
    Sqlite sqlite{.path = std::string(directory) + "/sqlite"};
    if (!load(prax) || !load(sqlite)) {
        fprintf(stderr, "making the tables failed\n");
        return 1;
    }
    if (!agree(prax, sqlite))
        return 1;
    bool failed = false;
    bool first = true;
    printf(repeated != nullptr ? "" : "[");
    for (const Case& c : cases()) {
        bool named = chosen.empty();
        for (const char* name : chosen)
            named = named || strncmp(c.name, name, strlen(name)) == 0;
        if (!named || (repeated != nullptr && strcmp(c.name, repeated) != 0))
            continue;
        if (repeated != nullptr) {
            HarnessCounters unused{};
            bool ok = false;
            if (strcmp(repeatedEngine, "sqlite") == 0)
                ok = measure(argv[0], "sqlite", sqlite, c, directory, true, &unused);
            else
                ok = measure(argv[0], "prax", prax, c, directory, true, &unused);
            return ok ? 0 : 1;
        }
        HarnessCounters ours{}, theirs{};
        bool ok = measure(argv[0], "prax", prax, c, directory, false, &ours);
        ok = measure(argv[0], "sqlite", sqlite, c, directory, false, &theirs) && ok;
        if (!ok) {
            failed = true;
            continue;
        }
        writeRow(first, "prax", c.name, ours);
        writeRow(false, "sqlite", c.name, theirs);
        first = false;
    }
    if (repeated != nullptr) {
        fprintf(stderr, "no case named %s\n", repeated);
        return 1;
    }
    printf("\n]\n");
    return failed ? 1 : 0;
}
