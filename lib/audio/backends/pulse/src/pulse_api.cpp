// The loading of libpulse.

#include "audio/backends/pulse/src/pulse_api.h"

#include <dlfcn.h>

namespace pr_impl {

namespace {

// The library's functions, and whether it has them all.
struct Loaded {
    PulseApi api;
    bool found;
};

Loaded load() {
    Loaded loaded{};
    void* library = dlopen("libpulse.so.0", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr)
        return loaded;
    loaded.found = true;
#define PR_PULSE_LOAD(name) \
    loaded.api.name = reinterpret_cast<decltype(loaded.api.name)>(dlsym(library, "pa_" #name)); \
    loaded.found = loaded.found && loaded.api.name != nullptr;
    PR_PULSE_FUNCTIONS(PR_PULSE_LOAD)
#undef PR_PULSE_LOAD
    if (!loaded.found)
        dlclose(library);
    return loaded;
}

} // namespace

const PulseApi* PR_NULLABLE pulseApi() {
    static const Loaded loaded = load();
    return loaded.found ? &loaded.api : nullptr;
}

} // namespace pr_impl
