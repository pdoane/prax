// What tools/harness/test.h gives the tests beyond doctest: a folder of each binary's own, a word of its own, and the
// files that tests read. It compiles once, so it may reach the standard library directly, as test.h may not.

#include "tools/harness/test.h"

#include "pr/environment.h"

#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

#if defined(_WIN32)
#include <process.h>
#elif defined(__EMSCRIPTEN__)
#include <emscripten/em_asm.h>
#include <unistd.h>
#else
#include <signal.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

using namespace pr;

namespace {

// The binary's folder, once it is made, which is removed as the binary ends. A file that a program of a test still
// holds open stays, and a later binary of the same process id removes it.
struct Folder {
    std::filesystem::path path;

    ~Folder() {
        std::error_code ignored;
        if (!path.empty())
            std::filesystem::remove_all(path, ignored);
    }
};

Folder gFolder;

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
// The limit on files' sizes and the handler of the signal past it before limitWrites, which endWriteLimit restores.
struct rlimit gHeldLimit{};
void (*gHeldSignal)(int) = nullptr;
#endif

} // namespace

namespace harness {

bool gpuTests() {
#if defined(__EMSCRIPTEN__)
    // A page whose WebGPU has an adapter, which the page asks for before the program starts (page_tests.html). Node.js
    // and a page without an adapter run no GPU tests.
    return EM_ASM_INT({ return Module.hasWebgpuAdapter ? 1 : 0; }) != 0;
#else
    PrRawString value = prEnvironmentVariable("PR_TEST_NO_GPU");
    bool set = !prRawStringIsEmpty(&value);
    prRawStringReset(&value);
    return !set;
#endif
}

void gpuValidation() {
#if defined(__APPLE__)
    setenv("MTL_DEBUG_LAYER", "1", 0);
#endif
}

String runTag() {
#if defined(_WIN32)
    return String(std::to_string(_getpid()).c_str());
#elif defined(__EMSCRIPTEN__)
    // Emscripten's getpid returns the same value in every program. Under Node.js, use the real process ID to
    // distinguish programs that run concurrently. A page has its own file system, so it needs no ID.
    return String(std::to_string(EM_ASM_INT({ return typeof process !== "undefined" ? process.pid : 0; })).c_str());
#else
    return String(std::to_string(getpid()).c_str());
#endif
}

String testFolder() {
    if (gFolder.path.empty()) {
        std::filesystem::path path = std::filesystem::temp_directory_path() / "prax-tests" / runTag().data();
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
        std::filesystem::create_directories(path);
        // The real path: programs that report their directory resolve links, as macOS's /var to /private/var. Under
        // Node.js, Emscripten's paths are POSIX paths, and it resolves a Windows path with a drive as a relative path.
#if defined(__EMSCRIPTEN__)
        gFolder.path = path;
#else
        gFolder.path = std::filesystem::canonical(path);
#endif
    }
    return String(gFolder.path.generic_string().c_str());
}

bool writeLimits() {
#if defined(_WIN32) || defined(__EMSCRIPTEN__)
    return false;
#else
    return true;
#endif
}

void limitWrites(uint64_t bytes) {
#if defined(_WIN32) || defined(__EMSCRIPTEN__)
    (void)bytes;
    FAIL("this platform cannot limit writes");
#else
    REQUIRE(getrlimit(RLIMIT_FSIZE, &gHeldLimit) == 0);
    // A write past the limit fails with EFBIG once the signal that would otherwise end the process is ignored.
    gHeldSignal = signal(SIGXFSZ, SIG_IGN);
    struct rlimit limited = gHeldLimit;
    limited.rlim_cur = rlim_t(bytes);
    REQUIRE(setrlimit(RLIMIT_FSIZE, &limited) == 0);
#endif
}

void endWriteLimit() {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    REQUIRE(setrlimit(RLIMIT_FSIZE, &gHeldLimit) == 0);
    signal(SIGXFSZ, gHeldSignal);
#endif
}

} // namespace harness
