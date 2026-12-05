// The selector for lib/media's codec backends.

#include "pr/media_select.h"

#if defined(PR_MEDIA_HAS_APPLE)
#include "pr/media_apple.h"
#endif
#if defined(PR_MEDIA_HAS_BUILTIN)
#include "pr/media_builtin.h"
#endif
#if defined(PR_MEDIA_HAS_WEB)
#include "pr/media_web.h"
#endif
#if defined(PR_MEDIA_HAS_WINDOWS)
#include "pr/media_windows.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrMediaCodecBackend_Count] = {"default", "apple", "windows", "web", "builtin"};

// The backends that the build includes, the platform's own first, followed by Default. Default tries them in order
// until a constructor succeeds, so in a build without backends it creates nothing.
constexpr PrMediaCodecBackend kBuilt[] = {
#if defined(PR_MEDIA_HAS_APPLE)
    PrMediaCodecBackend_Apple,
#endif
#if defined(PR_MEDIA_HAS_WINDOWS)
    PrMediaCodecBackend_Windows,
#endif
#if defined(PR_MEDIA_HAS_WEB)
    PrMediaCodecBackend_Web,
#endif
#if defined(PR_MEDIA_HAS_BUILTIN)
    PrMediaCodecBackend_Builtin,
#endif
    PrMediaCodecBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrMediaCodecBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "media",
    .names = kBackendNames,
    .count = PrMediaCodecBackend_Count,
    .built = builtMask(),
};

// Creates a codec with `backend`, which is not Default.
PrMediaCodec* PR_NULLABLE create(PrMediaCodecBackend backend) {
    switch (backend) {
#if defined(PR_MEDIA_HAS_APPLE)
        case PrMediaCodecBackend_Apple: return prMediaAppleCreate();
#endif
#if defined(PR_MEDIA_HAS_WINDOWS)
        case PrMediaCodecBackend_Windows: return prMediaWindowsCreate();
#endif
#if defined(PR_MEDIA_HAS_WEB)
        case PrMediaCodecBackend_Web: {
            // The page reports a video's metadata only after the video has loaded, so Prax's own codec reads it
            // earlier.
            PrMediaCodec* metadata = nullptr;
#if defined(PR_MEDIA_HAS_BUILTIN)
            metadata = prMediaBuiltinCreate();
#endif
            return prMediaWebCreate(metadata);
        }
#endif
#if defined(PR_MEDIA_HAS_BUILTIN)
        case PrMediaCodecBackend_Builtin: return prMediaBuiltinCreate();
#endif
        default: return nullptr;
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prMediaCodecSelectInterface(void) {
    return &kInterface;
}

PrMediaCodec* PR_NULLABLE prMediaCodecCreate(PrMediaCodecBackend backend) {
    if (backend == PrMediaCodecBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = PrMediaCodecBackend(environment);
    }
    if (backend != PrMediaCodecBackend_Default)
        return create(backend);
    // Default uses the first backend whose constructor succeeds. The web backend's succeeds only in a web page.
    for (PrMediaCodecBackend built : kBuilt) {
        if (built == PrMediaCodecBackend_Default)
            break;
        if (PrMediaCodec* codec = create(built))
            return codec;
    }
    return nullptr;
}
