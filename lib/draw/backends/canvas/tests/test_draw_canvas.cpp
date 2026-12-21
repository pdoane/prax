// The tests of the Canvas 2D executor that run without a page, under Node.js. What it draws is checked in a browser, by
// the page tests (test_draw_canvas_page.cpp).

#include "pr/draw_canvas.h"
#include "pr/draw_select.h"
#include "pr/gpu.h"
#include "pr/gpu_memory.h"

#include "tools/harness/test.h"

extern "C" int prTestDrawCanvasCApi(void);

TEST_CASE("the canvas executor's header compiles as C") {
    CHECK(prTestDrawCanvasCApi() == 0);
}

TEST_CASE("a canvas executor needs a canvas device, and no executor stands in for the device's") {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrDrawExecutor* executor = nullptr;
    CHECK(prDrawCanvasCreate(device, nullptr, &executor) == PrStatus_NotSupported);
    CHECK(executor == nullptr);
    PrDrawRenderer* renderer = nullptr;
    CHECK(prDrawRendererCreateForDevice(device, nullptr, &renderer) == PrStatus_NotSupported);
    CHECK(renderer == nullptr);
    prGpuDeviceDestroy(device);
}
