// The selector for lib/font's backends.

#include "pr/font_select.h"

#if defined(PR_FONT_HAS_ANDROID)
#include "pr/font_android.h"
#endif
#if defined(PR_FONT_HAS_CORETEXT)
#include "pr/font_coretext.h"
#endif
#if defined(PR_FONT_HAS_DIRECTWRITE)
#include "pr/font_directwrite.h"
#endif
#if defined(PR_FONT_HAS_FONTCONFIG)
#include "pr/font_fontconfig.h"
#endif
#if defined(PR_FONT_HAS_FREETYPE)
#include "pr/font_freetype.h"
#endif

namespace pr_impl {

namespace {

// Returns the bitmask of the backends that the build includes, from a list terminated by Default.
template <typename Backend, size_t N>
constexpr uint64_t builtMask(const Backend (&built)[N]) {
    uint64_t mask = 0;
    for (Backend backend : built)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrStringView kSystemNames[PrFontSystemBackend_Count] = {"default", "coretext", "directwrite", "fontconfig", "android"};

// The font system backends that the build includes, in order of preference, followed by Default. Default creates the
// first entry, so in a build without backends it creates nothing.
constexpr PrFontSystemBackend kSystemsBuilt[] = {
#if defined(PR_FONT_HAS_CORETEXT)
    PrFontSystemBackend_CoreText,
#endif
#if defined(PR_FONT_HAS_DIRECTWRITE)
    PrFontSystemBackend_DirectWrite,
#endif
#if defined(PR_FONT_HAS_FONTCONFIG)
    PrFontSystemBackend_Fontconfig,
#endif
#if defined(PR_FONT_HAS_ANDROID)
    PrFontSystemBackend_Android,
#endif
    PrFontSystemBackend_Default,
};

constexpr PrBackendInterface kSystemInterface{
    .name = "font_system",
    .names = kSystemNames,
    .count = PrFontSystemBackend_Count,
    .built = builtMask(kSystemsBuilt),
};

constexpr PrStringView kHinterNames[PrFontHinterBackend_Count] = {"default", "freetype"};

// The hinter backends that the build includes, in order of preference, followed by Default. Default creates the first
// entry, so in a build without backends it creates nothing.
constexpr PrFontHinterBackend kHintersBuilt[] = {
#if defined(PR_FONT_HAS_FREETYPE)
    PrFontHinterBackend_FreeType,
#endif
    PrFontHinterBackend_Default,
};

constexpr PrBackendInterface kHinterInterface{
    .name = "font_hinter",
    .names = kHinterNames,
    .count = PrFontHinterBackend_Count,
    .built = builtMask(kHintersBuilt),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prFontSystemSelectInterface(void) {
    return &kSystemInterface;
}

PrFontSystem* PR_NULLABLE prFontSystemCreate(PrFontSystemBackend backend, PrFileSystem* fs) {
    // A build without a font system has no use for the file system.
    (void)fs;
    if (backend == PrFontSystemBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kSystemInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrFontSystemBackend_Default ? PrFontSystemBackend(environment) : kSystemsBuilt[0];
    }
    switch (backend) {
#if defined(PR_FONT_HAS_CORETEXT)
        case PrFontSystemBackend_CoreText: return prFontCoreTextCreate(fs);
#endif
#if defined(PR_FONT_HAS_DIRECTWRITE)
        case PrFontSystemBackend_DirectWrite: return prFontDirectWriteCreate(fs);
#endif
#if defined(PR_FONT_HAS_FONTCONFIG)
        case PrFontSystemBackend_Fontconfig: return prFontFontconfigCreate(fs);
#endif
#if defined(PR_FONT_HAS_ANDROID)
        case PrFontSystemBackend_Android: return prFontAndroidCreate(fs);
#endif
        default: return nullptr;
    }
}

const PrBackendInterface* prFontHinterSelectInterface(void) {
    return &kHinterInterface;
}

PrFontHinter* PR_NULLABLE prFontHinterCreate(PrFontHinterBackend backend) {
    if (backend == PrFontHinterBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kHinterInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrFontHinterBackend_Default ? PrFontHinterBackend(environment) : kHintersBuilt[0];
    }
    switch (backend) {
#if defined(PR_FONT_HAS_FREETYPE)
        case PrFontHinterBackend_FreeType: return prFontFreeTypeCreate();
#endif
        default: return nullptr;
    }
}
