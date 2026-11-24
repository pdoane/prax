// Studio's applications: the run of the platform's application, and what the windows share.

#include "pr/studio_app.h"

#include "pr/alloc.h"
#include "pr/app_select.h"

#include "studio/app/src/studio_app_shared.h"

namespace pr_impl {

namespace {

// Asks for the device, opens the description's window, and calls the application's start. Without a pool, the run fails
// if the device's creation failed. A creation that is still running ends during the frames.
bool start(void* context, PrApp*) {
    PrStudioApp* s = static_cast<PrStudioApp*>(context);
    if (!studioAppMakeDevice(s) && !studioAppCreatingDevice(s) && s->desc.pool == nullptr) {
        s->status = s->deviceStatus;
        return false;
    }
    if (s->desc.window != nullptr) {
        PrStudioWindow* window = nullptr;
        PrStatus status = prStudioWindowCreate(s, s->desc.window, &window);
        if (status != PrStatus_Ok) {
            s->status = status;
            return false;
        }
        window->initial = true;
    }
    if (s->desc.start != nullptr && !s->desc.start(s->desc.context, s)) {
        s->status = PrStatus_InvalidState;
        return false;
    }
    return true;
}

// A wake asks every window for a frame, which takes up what woke the application.
void event(void* context, PrApp*, const PrAppEvent* e) {
    PrStudioApp* s = static_cast<PrStudioApp*>(context);
    if (e->kind == PrAppEventKind_Wake) {
        for (uint32_t i = 0; i < s->windows.count; ++i) {
            if (!s->windows.data[i]->closing)
                prAppWindowRequestFrame(s->windows.data[i]->appWindow);
        }
    }
    if (s->desc.event != nullptr)
        s->desc.event(s->desc.context, s, e);
}

// Calls the application's shutdown callback. Then closes the windows that are still open, newest first. Finally frees
// the device and the texture cache on it.
void shutdown(void* context, PrApp*) {
    PrStudioApp* s = static_cast<PrStudioApp*>(context);
    s->stopping = true;
    if (s->desc.shutdown != nullptr)
        s->desc.shutdown(s->desc.context, s);
    while (s->windows.count != 0)
        prStudioWindowDestroy(s->windows.data[s->windows.count - 1]);
    studioAppClose(s);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStatus prStudioAppRun(const PrStudioAppDesc* desc) {
    PrApp* platform = prAppCreate(PrAppBackend_Default, desc->options);
    if (platform == nullptr)
        return PrStatus_NotSupported;
    PrStudioApp* s = allocZeroed<PrStudioApp>();
    s->desc = *desc;
    s->app = platform;
    s->status = PrStatus_Ok;
    s->shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    s->paths = prPathCacheCreate();
    s->compress = desc->compress;
    s->images = desc->images;
    studioAppOpen(s);
    prAppRun(platform, {.context = s, .start = start, .event = event, .shutdown = shutdown});
    PrStatus status = s->status;
    prAppDestroy(platform);
    s->windows.reset();
    s->deviceObjects.reset();
    prTextShaperDestroy(s->shaper);
    prPathCacheDestroy(s->paths);
    prMemoryFree(s);
    return status;
}

void prStudioAppStop(PrStudioApp* app) {
    prAppStop(app->app);
}

PrApp* prStudioAppApp(const PrStudioApp* app) {
    return app->app;
}

PrFontSet* prStudioAppFonts(const PrStudioApp* app) {
    return app->desc.fonts;
}

PrTextShaper* prStudioAppShaper(const PrStudioApp* app) {
    return app->shaper;
}

PrGpuDevice* PR_NULLABLE prStudioAppDevice(const PrStudioApp* app) {
    return app->renderer != nullptr ? app->device : nullptr;
}

PrDrawRenderer* PR_NULLABLE prStudioAppRenderer(const PrStudioApp* app) {
    return app->renderer;
}

const PrCompressCodecSet* PR_NULLABLE prStudioAppCompress(const PrStudioApp* app) {
    return app->desc.compress;
}

const PrImageCodecSet* PR_NULLABLE prStudioAppImages(const PrStudioApp* app) {
    return app->desc.images;
}

void* PR_NULLABLE prStudioAppDeviceObject(PrStudioApp* app, const PrStudioAppDeviceObjectType* type) {
    if (prStudioAppDevice(app) == nullptr)
        return nullptr;
    for (const StudioAppDeviceObject& made : app->deviceObjects.span()) {
        if (made.type == type)
            return made.object;
    }
    void* object = type->create(app->device, app->textures, app->desc.pool);
    if (object == nullptr)
        return nullptr;
    app->deviceObjects.push(StudioAppDeviceObject{type, object});
    // The window's frame began the objects that it had before this one, so this one begins its frame now.
    if (type->frameBegin != nullptr)
        type->frameBegin(object);
    return object;
}
