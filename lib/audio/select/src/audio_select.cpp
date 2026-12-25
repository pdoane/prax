// The selector for lib/audio's backends.

#include "pr/audio_select.h"

#include "pr/assert.h"

#if defined(PR_AUDIO_HAS_AAUDIO)
#include "pr/audio_aaudio.h"
#endif
#if defined(PR_AUDIO_HAS_APPLE)
#include "pr/audio_apple.h"
#endif
#if defined(PR_AUDIO_HAS_MEMORY)
#include "pr/audio_memory.h"
#endif
#if defined(PR_AUDIO_HAS_WINDOWS)
#include "pr/audio_windows.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrAudioOutputBackend_Count] = {"default", "apple", "windows", "aaudio", "memory"};

// The backends that the build includes, the platform's own first, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrAudioOutputBackend kBuilt[] = {
#if defined(PR_AUDIO_HAS_APPLE)
    PrAudioOutputBackend_Apple,
#endif
#if defined(PR_AUDIO_HAS_WINDOWS)
    PrAudioOutputBackend_Windows,
#endif
#if defined(PR_AUDIO_HAS_AAUDIO)
    PrAudioOutputBackend_AAudio,
#endif
#if defined(PR_AUDIO_HAS_MEMORY)
    PrAudioOutputBackend_Memory,
#endif
    PrAudioOutputBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrAudioOutputBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "audio",
    .names = kBackendNames,
    .count = PrAudioOutputBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prAudioOutputSelectInterface(void) {
    return &kInterface;
}

PrAudioOutput* PR_NULLABLE prAudioOutputCreate(PrAudioOutputBackend backend, PrAudioFormat format, const PrClock* clock) {
    PR_ASSERT(format.sampleRate != 0 && format.channels != 0 && format.channels <= kPrAudioMaxChannels);
    if (backend == PrAudioOutputBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrAudioOutputBackend_Default ? PrAudioOutputBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_AUDIO_HAS_APPLE)
        case PrAudioOutputBackend_Apple: return prAudioAppleCreate(format, clock);
#endif
#if defined(PR_AUDIO_HAS_WINDOWS)
        case PrAudioOutputBackend_Windows: return prAudioWindowsCreate(format, clock);
#endif
#if defined(PR_AUDIO_HAS_AAUDIO)
        case PrAudioOutputBackend_AAudio: return prAudioAAudioCreate(format);
#endif
#if defined(PR_AUDIO_HAS_MEMORY)
        case PrAudioOutputBackend_Memory: return prAudioMemoryCreate(format, PrAudioMemoryPace_System, clock);
#endif
        default: return nullptr;
    }
}
