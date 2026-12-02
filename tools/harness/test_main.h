// What the main() of the tests gives the tests: the end of their run, where the things that the cases share are torn
// down, and the name of the case that runs.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

// Registers `fn` to be called with `context` when the binary's run of its tests ends, before its statics are destroyed.
// What the tests share, such as a GPU device, then outlives every case that the run chose. The calls go in the reverse
// order of the registrations.
void atTestRunEnd(void (*fn)(void* PR_NULLABLE context), void* PR_NULLABLE context);

// Returns the name of the test case that runs, or an empty name between cases.
const char* currentTestCase();

// Returns the value of type `T` that the binary's cases share: work that costs more than a case, such as a GPU device,
// its pipelines or a renderer, which the first case to ask for it pays once. The first call constructs it, and the end
// of the run destroys it (atTestRunEnd). A case leaves the value as it found it, so a type that a case changes, as a
// device that it creates resources on, holds what every case may rely on and nothing else.
template <typename T>
T& testShared() {
    static T* PR_NULLABLE value = nullptr;
    if (value == nullptr) {
        value = new T();
        atTestRunEnd([](void* PR_NULLABLE) {
            delete value;
            value = nullptr;
        }, nullptr);
    }
    return *value;
}

} // namespace harness

PR_ASSUME_NONNULL_END
