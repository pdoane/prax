// The selector for lib/draw_writer's backends.

#include "pr/draw_writer_select.h"

#if defined(PR_DRAW_WRITER_HAS_PDF)
#include "pr/draw_writer_pdf.h"
#endif
#if defined(PR_DRAW_WRITER_HAS_SVG)
#include "pr/draw_writer_svg.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kNames[PrDrawWriterBackend_Count] = {"default", "svg", "pdf"};

// The writers that the build includes, in order of preference. Default creates the first.
constexpr PrDrawWriterBackend kBuilt[] = {
#if defined(PR_DRAW_WRITER_HAS_PDF)
    PrDrawWriterBackend_Pdf,
#endif
#if defined(PR_DRAW_WRITER_HAS_SVG)
    PrDrawWriterBackend_Svg,
#endif
    PrDrawWriterBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrDrawWriterBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "writer",
    .names = kNames,
    .count = PrDrawWriterBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prDrawWriterSelectInterface(void) {
    return &kInterface;
}

PrStatus prDrawWriterCreateBackend(PrDrawWriterBackend backend, const PrDrawWriterOptions* PR_NULLABLE options,
        PrDrawWriter* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (backend == PrDrawWriterBackend_Default) {
        uint32_t chosen = 0;
        PrStatus status = prBackendFromEnvironment(&kInterface, &chosen, nullptr);
        if (status != PrStatus_Ok)
            return status;
        backend = chosen != PrDrawWriterBackend_Default ? PrDrawWriterBackend(chosen) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_DRAW_WRITER_HAS_PDF)
        case PrDrawWriterBackend_Pdf: *out = prDrawWriterPdfCreate(options); return PrStatus_Ok;
#endif
#if defined(PR_DRAW_WRITER_HAS_SVG)
        case PrDrawWriterBackend_Svg: *out = prDrawWriterSvgCreate(options); return PrStatus_Ok;
#endif
        default: return PrStatus_NotSupported;
    }
}
