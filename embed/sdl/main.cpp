// lib/draw in an SDL application, on SDL's GPU API: the application's own device of lib/gpu's interface (gpu_sdl.h). It
// links none of lib/gpu's backends, and neither lib/app nor lib/ui. SDL has the window, the events and the GPU.

#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_triangles.h"
#include "pr/float.h"
#include "pr/print.h"

#include "embed/sdl/gpu_sdl.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

using namespace pr;

namespace {

// A ring of dots that turns around the pointer, in points.
void drawScene(PrDrawList* list, PrVec2 center, float seconds) {
    constexpr uint32_t kDots = 12;
    prDrawListEllipse(list, center, PrVec2{70, 70}, 0, {.color = prColorFromHex(0x1b2733)});
    for (uint32_t i = 0; i < kDots; ++i) {
        float turn = float(i) / kDots;
        float angle = (turn + seconds * 0.1f) * 2 * kPrF32Pi;
        PrVec2 at{center.x + prF32Cos(angle) * 100, center.y + prF32Sin(angle) * 100};
        float radius = 8 + 6 * prF32Sin(seconds * 2 + turn * 2 * kPrF32Pi);
        prDrawListEllipse(list, at, PrVec2{radius, radius}, 0, {.color = PrColor{0.18f, 0.49f + turn * 0.4f, 0.96f, 1}});
    }
    PrRect card{center.x - 34, center.y - 34, center.x + 34, center.y + 34};
    prDrawListCornerRect(list, prCornerRectRound(card, 14), {.color = prColorFromHex(0x2f7df6)});
}

int fail(const char* what) {
    printError("draw_sdl: {}: {}\n", what, SDL_GetError());
    return 1;
}

} // namespace

int main(int, char**) {
    if (!SDL_Init(SDL_INIT_VIDEO))
        return fail("SDL does not start");
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    SDL_Window* window = SDL_CreateWindow("lib/draw on SDL_GPU", 640, 480, flags);
    SDL_GPUDevice* sdl = gpuSdlDeviceCreate();
    if (window == nullptr || sdl == nullptr || !SDL_ClaimWindowForGPUDevice(sdl, window))
        return fail("no window that a GPU draws to");
    PrGpuFormat format = gpuSdlFormatFrom(SDL_GetGPUSwapchainTextureFormat(sdl, window));
    PrPixelFormat pixelFormat{};
    if (!prGpuFormatToPixelFormat(format, &pixelFormat))
        return fail("the window's format is not one that lib/draw renders to");

    PrGpuDevice* device = gpuSdlCreate(sdl);
    PrDrawRenderer* renderer = nullptr;
    if (prDrawTrianglesCreate(device, nullptr, &renderer) != PrStatus_Ok)
        return fail("the device runs no renderer");
    PrDrawFrame* frame = prDrawFrameCreate(renderer);
    PrDrawList* list = prDrawListCreate();

    PrVec2 pointer{320, 240};
    for (bool running = true; running;) {
        for (SDL_Event event; SDL_PollEvent(&event);) {
            if (event.type == SDL_EVENT_QUIT)
                running = false;
            if (event.type == SDL_EVENT_MOUSE_MOTION)
                pointer = PrVec2{event.motion.x, event.motion.y};
        }
        PrGpuCommands* commands = nullptr;
        if (!prGpuCommandsBegin(device, nullptr, &commands))
            return fail("no command buffer");
        // SDL presents the texture with the command buffer that acquired it. It gives none to a minimized window.
        SDL_GPUTexture* shown = nullptr;
        Uint32 width = 0;
        Uint32 height = 0;
        SDL_WaitAndAcquireGPUSwapchainTexture(gpuSdlCommandBuffer(commands), window, &shown, &width, &height);
        if (shown != nullptr) {
            float scale = SDL_GetWindowPixelDensity(window);
            prDrawListClear(list);
            prDrawListPushTransformAffine2(list, prAffine2Scale(PrVec2{scale, scale}));
            drawScene(list, pointer, float(SDL_GetTicks()) / 1000);
            prDrawListPopTransform(list);

            PrUVec2 extent{width, height};
            PrDrawTarget target{.extent = extent, .format = pixelFormat, .commands = commands};
            PrGpuTexture texture = gpuSdlTextureOf(device, shown, format, extent);
            PrStatus prepared = prDrawFramePrepare(frame, list, &target);
            PrGpuPassDesc desc = prGpuPassDescColor(texture, PrGpuLoad_Clear, prColorFromHex(0x101820));
            PrGpuPass* pass = prGpuPassBegin(commands, &desc);
            if (prepared == PrStatus_Ok)
                prDrawFrameRender(frame, pass, PrIVec2{0, 0});
            prGpuPassEnd(pass);
            prGpuTextureRelease(device, texture);
        }
        prGpuCommandsSubmit(commands);
    }

    prDrawListRelease(list);
    prDrawFrameDestroy(frame);
    prDrawRendererDestroy(renderer);
    prGpuDeviceDestroy(device);
    SDL_ReleaseWindowFromGPUDevice(sdl, window);
    SDL_DestroyGPUDevice(sdl);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
