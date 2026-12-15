// The selector for lib/surface's session backends.

#include "pr/surface_select.h"

#include "pr/assert.h"

#if defined(PR_SURFACE_HAS_COMPOSITOR_SERVICES)
#include "pr/surface_compositor_services.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrSurfaceSessionBackend_Count] = {"default", "compositor_services"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrSurfaceSessionBackend kBuilt[] = {
#if defined(PR_SURFACE_HAS_COMPOSITOR_SERVICES)
    PrSurfaceSessionBackend_CompositorServices,
#endif
    PrSurfaceSessionBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrSurfaceSessionBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "surface",
    .names = kBackendNames,
    .count = PrSurfaceSessionBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prSurfaceSessionSelectInterface(void) {
    return &kInterface;
}

PrStatus prSurfaceSessionCreate(PrSurfaceSessionBackend backend, const PrSurfaceSessionDesc* desc,
        PrSurfaceSession* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PR_ASSERT(desc->nearDistance > 0 && desc->farDistance > desc->nearDistance);
    if (backend == PrSurfaceSessionBackend_Default) {
        uint32_t environment = 0;
        PrStatus chosen = prBackendFromEnvironment(&kInterface, &environment, nullptr);
        if (chosen != PrStatus_Ok)
            return chosen;
        backend = environment != PrSurfaceSessionBackend_Default ? PrSurfaceSessionBackend(environment) : kBuilt[0];
    }
#if defined(PR_SURFACE_HAS_COMPOSITOR_SERVICES)
    if (backend == PrSurfaceSessionBackend_CompositorServices)
        return prSurfaceCompositorServicesCreate(desc, out);
#endif
    return PrStatus_NotSupported;
}
