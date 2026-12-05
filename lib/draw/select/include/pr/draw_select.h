// The selector for lib/draw's backends: it reports which renderers and writers the build includes, and creates either
// with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/draw_renderer.h"
#include "pr/draw_writer.h"
#include "pr/gpu.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Renderers

// The renderer backends. The fragment and triangles renderers need a device that runs their shaders. The Canvas 2D
// renderer needs a device whose textures are web page canvases, and the CPU renderer needs a memory device. Default
// uses the backend that the PR_BACKEND_RENDERER environment variable names (pr/backend.h), or, if the variable is unset
// or empty, the first of these that the build includes and the device can run, in the order fragment, triangles, Canvas
// 2D, CPU.
enum {
    PrDrawRendererBackend_Default,
    PrDrawRendererBackend_Cpu,
    PrDrawRendererBackend_Canvas,
    PrDrawRendererBackend_Triangles,
    PrDrawRendererBackend_Fragment,
    PrDrawRendererBackend_Count,
};
typedef uint8_t PrDrawRendererBackend;

// Returns the descriptor of the renderer backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prDrawRendererSelectInterface(void);

// Creates a renderer with `backend` on `device`, which must outlive it. Null options mean the defaults. Returns
// NotSupported if the build does not include the backend or the device cannot run it, as the CPU renderer runs only on
// a device whose texels are in memory. Returns Lost if the device is lost. For Default, it also fails as
// prBackendFromEnvironment does. On failure, `*out` is null.
PrStatus prDrawRendererCreate(PrDrawRendererBackend backend, PrGpuDevice* device,
    const PrDrawRendererOptions* PR_NULLABLE options, PrDrawRenderer* PR_NULLABLE* PR_NONNULL out);

// ---------------------------------------------------------------------------------------------------------------------
// Writers

// The writer backends. Default uses the backend that the PR_BACKEND_WRITER environment variable names (pr/backend.h),
// or, if the variable is unset or empty, the first backend that the build includes.
enum {
    PrDrawWriterBackend_Default,
    PrDrawWriterBackend_Svg,
    PrDrawWriterBackend_Pdf,
    PrDrawWriterBackend_Count,
};
typedef uint8_t PrDrawWriterBackend;

// Returns the descriptor of the writer backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prDrawWriterSelectInterface(void);

// Creates a writer with `backend`. Null options mean the defaults (prDrawWriterOptionsDefault). Returns NotSupported if
// the build does not include the backend. For Default, it also fails as prBackendFromEnvironment does. On failure,
// `*out` is null.
PrStatus prDrawWriterCreate(PrDrawWriterBackend backend, const PrDrawWriterOptions* PR_NULLABLE options,
    PrDrawWriter* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
