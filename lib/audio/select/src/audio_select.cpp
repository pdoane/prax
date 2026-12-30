// The selector for lib/audio's backends.

#include "pr/audio_select.h"

#include "pr/assert.h"

#if defined(PR_AUDIO_HAS_ANDROID)
#include "pr/audio_android.h"
#endif
#if defined(PR_AUDIO_HAS_APPLE)
#include "pr/audio_apple.h"
#endif
#if defined(PR_AUDIO_HAS_MEMORY)
#include "pr/audio_memory.h"
#endif
#if defined(PR_AUDIO_HAS_PULSE)
#include "pr/audio_pulse.h"
#endif
#if defined(PR_AUDIO_HAS_WINDOWS)
#include "pr/audio_windows.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrAudioOutputBackend_Count] = {"default", "apple", "windows", "android", "pulse", "memory"};

// The backends that the build includes, the platform's own first, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrAudioOutputBackend kBuilt[] = {
#if defined(PR_AUDIO_HAS_APPLE)
    PrAudioOutputBackend_Apple,
#endif
#if defined(PR_AUDIO_HAS_WINDOWS)
    PrAudioOutputBackend_Windows,
#endif
#if defined(PR_AUDIO_HAS_ANDROID)
    PrAudioOutputBackend_Android,
#endif
#if defined(PR_AUDIO_HAS_PULSE)
    PrAudioOutputBackend_Pulse,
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

PrAudioOutput* PR_NULLABLE prAudioOutputCreate(PrAudioOutputBackend backend, PrAudioFormat format, PrAudioUsage usage,
        const PrClock* clock) {
    // Only Android and PulseAudio tell usages apart.
    (void)usage;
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
#if defined(PR_AUDIO_HAS_ANDROID)
        case PrAudioOutputBackend_Android: return prAudioAndroidCreate(format, usage, clock);
#endif
#if defined(PR_AUDIO_HAS_PULSE)
        case PrAudioOutputBackend_Pulse: return prAudioPulseCreate(format, usage, clock);
#endif
#if defined(PR_AUDIO_HAS_MEMORY)
        case PrAudioOutputBackend_Memory: return prAudioMemoryCreate(format, PrAudioMemoryPace_System, clock);
#endif
        default: return nullptr;
    }
}
