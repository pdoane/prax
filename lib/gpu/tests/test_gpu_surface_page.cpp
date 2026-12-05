// Tests web device swap chains in a page. Each draws into a page element (PrSurfaceKind_HtmlElement), which is either a
// canvas or contains a canvas that the swap chain adds.

#include "pr/gpu.h"
#include "pr/gpu_select.h"

#include "tools/harness/harness_gpu.h"

#include "tools/harness/test.h"

#include <emscripten/em_asm.h>

using namespace harness;

namespace pr_impl {

namespace {

// Adds an element of type `tag` with ID `id` to the page.
void addElement(const char* tag, const char* id) {
    EM_ASM({ document.body.appendChild(document.createElement(UTF8ToString($0))).id = UTF8ToString($1); }, tag, id);
}

void removeElement(const char* id) {
    EM_ASM({ document.getElementById(UTF8ToString($0)).remove(); }, id);
}

// Returns the number of canvases inside the element with ID `id`.
int canvasesIn(const char* id) {
    return EM_ASM_INT({ return document.getElementById(UTF8ToString($0)).getElementsByTagName("canvas").length; }, id);
}

// Returns the width of the element with ID `id` if it is a canvas, or otherwise of the canvas inside it.
int canvasWidth(const char* id) {
    return EM_ASM_INT({ const e = document.getElementById(UTF8ToString($0)); return (e.firstChild || e).width; }, id);
}

// Draws a frame of `extent` through the swap chain, cleared to red.
void present(PrGpuDevice* device, PrGpuSwapChain* swapChain, PrUVec2 extent) {
    PrGpuSwapChainFrame frame{};
    REQUIRE(prGpuSwapChainAcquire(swapChain, extent, &frame) == PrStatus_Ok);
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
    PrGpuPassDesc desc = prGpuPassDescColor(frame.color, PrGpuLoad_Clear, PrColor{1, 0, 0, 1});
    prGpuPassEnd(prGpuPassBegin(commands, &desc));
    prGpuSwapChainPresent(swapChain, commands);
    prGpuDeviceWait(device, prGpuCommandsSubmit(commands));
}

// Checks that the device's swap chain draws directly into a canvas element, adds a canvas to any other element and
// removes it when destroyed, and rejects an ID that matches no element.
void checkSurfaces(PrGpuDevice* device) {
    PrGpuSwapChainDesc desc{};
    PrGpuSwapChain* swapChain = nullptr;
    PrSurface missing{.kind = PrSurfaceKind_HtmlElement, .handle = const_cast<char*>("surface-missing")};
    CHECK(prGpuSwapChainCreate(device, missing, &desc, &swapChain) == PrStatus_NotSupported);
    CHECK(swapChain == nullptr);

    addElement("canvas", "surface-canvas");
    PrSurface canvas{.kind = PrSurfaceKind_HtmlElement, .handle = const_cast<char*>("surface-canvas")};
    REQUIRE(prGpuSwapChainCreate(device, canvas, &desc, &swapChain) == PrStatus_Ok);
    present(device, swapChain, PrUVec2{6, 3});
    CHECK(canvasWidth("surface-canvas") == 6);
    CHECK(canvasesIn("surface-canvas") == 0);
    prGpuSwapChainDestroy(swapChain);
    removeElement("surface-canvas");

    addElement("div", "surface-div");
    PrSurface div{.kind = PrSurfaceKind_HtmlElement, .handle = const_cast<char*>("surface-div")};
    REQUIRE(prGpuSwapChainCreate(device, div, &desc, &swapChain) == PrStatus_Ok);
    CHECK(canvasesIn("surface-div") == 1);
    present(device, swapChain, PrUVec2{5, 4});
    CHECK(canvasWidth("surface-div") == 5);
    prGpuSwapChainDestroy(swapChain);
    CHECK(canvasesIn("surface-div") == 0);
    removeElement("surface-div");
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a canvas2d swap chain draws into a page's element, or into a canvas that it places there") {
    PrGpuDevice* device = nullptr;
    REQUIRE(gpuDeviceCreate(PrGpuBackend_Canvas2d, nullptr, &device) == PrStatus_Ok);
    checkSurfaces(device);
    prGpuDeviceDestroy(device);
}

TEST_CASE("a webgpu swap chain draws into a page's element, or into a canvas that it places there") {
    if (!gpuTests())
        return;
    PrGpuDevice* device = nullptr;
    REQUIRE(gpuDeviceCreate(PrGpuBackend_Webgpu, nullptr, &device) == PrStatus_Ok);
    checkSurfaces(device);
    prGpuDeviceDestroy(device);
}
