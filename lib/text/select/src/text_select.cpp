// The selector for lib/text's backends.

#include "pr/text_select.h"

#if defined(PR_TEXT_HAS_HARFBUZZ)
#include "pr/text_harfbuzz.h"
#endif
#if defined(PR_TEXT_HAS_KB)
#include "pr/text_kb.h"
#endif
#if defined(PR_TEXT_HAS_CORETEXT)
#include "pr/text_coretext.h"
#endif
#if defined(PR_TEXT_HAS_BUILTIN)
#include "pr/text_builtin.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrTextShaperBackend_Count] = {"default", "harfbuzz", "kb", "coretext", "builtin"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrTextShaperBackend kBuilt[] = {
#if defined(PR_TEXT_HAS_BUILTIN)
    PrTextShaperBackend_Builtin,
#endif
#if defined(PR_TEXT_HAS_HARFBUZZ)
    PrTextShaperBackend_HarfBuzz,
#endif
#if defined(PR_TEXT_HAS_KB)
    PrTextShaperBackend_Kb,
#endif
#if defined(PR_TEXT_HAS_CORETEXT)
    PrTextShaperBackend_CoreText,
#endif
    PrTextShaperBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrTextShaperBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "text",
    .names = kBackendNames,
    .count = PrTextShaperBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prTextShaperSelectInterface(void) {
    return &kInterface;
}

PrTextShaper* PR_NULLABLE prTextShaperCreate(PrTextShaperBackend backend) {
    if (backend == PrTextShaperBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrTextShaperBackend_Default ? PrTextShaperBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_TEXT_HAS_HARFBUZZ)
        case PrTextShaperBackend_HarfBuzz: return prTextHarfBuzzCreate();
#endif
#if defined(PR_TEXT_HAS_KB)
        case PrTextShaperBackend_Kb: return prTextKbCreate();
#endif
#if defined(PR_TEXT_HAS_CORETEXT)
        case PrTextShaperBackend_CoreText: return prTextCoreTextCreate();
#endif
#if defined(PR_TEXT_HAS_BUILTIN)
        case PrTextShaperBackend_Builtin: return prTextBuiltinCreate();
#endif
        default: return nullptr;
    }
}
