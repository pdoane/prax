// The Wayland backend's displays: the compositor's outputs, as wl_output and xdg-output describe them.

#include "app/backends/wayland/src/app_wayland_display.h"

#include "pr/hash.h"

#include "app/backends/wayland/src/app_wayland_input.h"
#include "app/backends/wayland/src/app_wayland_window.h"

#include <stdio.h>
#include <string.h>

namespace pr_impl {

namespace {

// The application of each output, which the outputs' listeners reach through the output's own user data.
struct OutputData {
    WaylandApp* app;
    WaylandOutput* output;
};

void setLabel(WaylandOutput* output, const char* text) {
    prRawStringReset(&output->label);
    output->label = prRawStringCopy(PrStringView(text));
    // The id comes from the name, which the compositor keeps for a connector, so that a display keeps its id.
    uint64_t hash = prHashString(prRawStringView(&output->label), 0);
    output->id = hash != kPrAppDisplayNone ? hash : 1;
}

void outputGeometry(void* data, wl_output*, int32_t x, int32_t y, int32_t, int32_t, int32_t, const char* make,
        const char* model, int32_t transform) {
    WaylandOutput* output = static_cast<OutputData*>(data)->output;
    output->x = x;
    output->y = y;
    output->transform = transform;
    // A compositor of wl_output 4 names the output, which replaces this.
    if (prRawStringIsEmpty(&output->label)) {
        char label[256];
        snprintf(label, sizeof(label), "%s %s", make, model);
        setLabel(output, label);
    }
}

void outputMode(void* data, wl_output*, uint32_t flags, int32_t width, int32_t height, int32_t refresh) {
    WaylandOutput* output = static_cast<OutputData*>(data)->output;
    if ((flags & WL_OUTPUT_MODE_CURRENT) == 0)
        return;
    output->width = width;
    output->height = height;
    output->refresh = refresh;
}

void outputDone(void* data, wl_output*) {
    OutputData* outputData = static_cast<OutputData*>(data);
    outputData->output->done = true;
    outputData->app->displaysChanged = true;
    // The windows on the output take its scale.
    for (uint32_t i = 0; i < outputData->app->windows.count; ++i)
        waylandRequestFrame(outputData->app->windows.data[i]);
}

void outputScale(void* data, wl_output*, int32_t factor) {
    static_cast<OutputData*>(data)->output->scale = factor > 0 ? factor : 1;
}

void outputName(void* data, wl_output*, const char* name) {
    setLabel(static_cast<OutputData*>(data)->output, name);
}

void outputDescription(void*, wl_output*, const char*) {
}

constexpr wl_output_listener kOutputListener = {
    .geometry = outputGeometry,
    .mode = outputMode,
    .done = outputDone,
    .scale = outputScale,
    .name = outputName,
    .description = outputDescription,
};

void xdgLogicalPosition(void* data, zxdg_output_v1*, int32_t x, int32_t y) {
    WaylandOutput* output = static_cast<OutputData*>(data)->output;
    output->x = x;
    output->y = y;
}

void xdgLogicalSize(void* data, zxdg_output_v1*, int32_t width, int32_t height) {
    WaylandOutput* output = static_cast<OutputData*>(data)->output;
    output->logicalWidth = width;
    output->logicalHeight = height;
}

void xdgDone(void*, zxdg_output_v1*) {
}

void xdgName(void* data, zxdg_output_v1*, const char* name) {
    setLabel(static_cast<OutputData*>(data)->output, name);
}

void xdgDescription(void*, zxdg_output_v1*, const char*) {
}

constexpr zxdg_output_v1_listener kXdgOutputListener = {
    .logical_position = xdgLogicalPosition,
    .logical_size = xdgLogicalSize,
    .done = xdgDone,
    .name = xdgName,
    .description = xdgDescription,
};

void describe(WaylandApp* app, WaylandOutput* output) {
    if (app->outputManager == nullptr || output->xdgOutput != nullptr)
        return;
    output->xdgOutput = zxdg_output_manager_v1_get_xdg_output(app->outputManager, output->output);
    zxdg_output_v1_add_listener(output->xdgOutput, &kXdgOutputListener, wl_output_get_user_data(output->output));
}

void destroyOutput(WaylandOutput* output) {
    OutputData* data = static_cast<OutputData*>(wl_output_get_user_data(output->output));
    if (output->xdgOutput != nullptr)
        zxdg_output_v1_destroy(output->xdgOutput);
    if (wl_proxy_get_version(reinterpret_cast<wl_proxy*>(output->output)) >= WL_OUTPUT_RELEASE_SINCE_VERSION)
        wl_output_release(output->output);
    else
        wl_output_destroy(output->output);
    prRawStringReset(&output->label);
    prMemoryFree(data);
    prMemoryFree(output);
}

// The extent of an output in logical pixels: xdg-output's, or else its mode at its scale, rotated by its transform.
PrVec2 logicalExtentOf(const WaylandOutput& output) {
    if (output.logicalWidth > 0 && output.logicalHeight > 0)
        return PrVec2{float(output.logicalWidth), float(output.logicalHeight)};
    float scale = float(output.scale > 0 ? output.scale : 1);
    bool turned = (output.transform & 1) != 0;
    float width = float(turned ? output.height : output.width) / scale;
    float height = float(turned ? output.width : output.height) / scale;
    return PrVec2{width, height};
}

PrAppDisplayInfo infoOf(WaylandApp* app, const WaylandOutput& output, bool main) {
    PrAppDisplayInfo info{};
    info.id = output.id;
    info.name = appDisplayListAdd(app->displays, output.id, prRawStringView(&output.label));
    info.display = prAppDisplayDefault();
    info.display.pixelRatio = float(output.scale > 0 ? output.scale : 1);
    info.extent = logicalExtentOf(output);
    // Wayland does not report what the compositor's panels take, so the work area is the whole display.
    info.workArea = prRectAt(PrVec2{0, 0}, info.extent);
    info.refreshRate = output.refresh > 0 ? float(output.refresh) / 1000.0f : 60.0f;
    switch (output.transform & 3) {
        case WL_OUTPUT_TRANSFORM_90: info.orientation = PrAppOrientation_Portrait; break;
        case WL_OUTPUT_TRANSFORM_180: info.orientation = PrAppOrientation_LandscapeFlipped; break;
        case WL_OUTPUT_TRANSFORM_270: info.orientation = PrAppOrientation_PortraitFlipped; break;
        default: info.orientation = PrAppOrientation_Landscape; break;
    }
    info.main = main;
    return info;
}

} // namespace

void waylandOutputAdded(WaylandApp* app, uint32_t name, uint32_t version) {
    WaylandOutput* output = allocZeroed<WaylandOutput>();
    OutputData* data = allocZeroed<OutputData>();
    data->app = app;
    data->output = output;
    output->name = name;
    output->scale = 1;
    output->output = static_cast<wl_output*>(wl_registry_bind(app->registry, name, &wl_output_interface, version));
    wl_output_add_listener(output->output, &kOutputListener, data);
    app->outputs.push(output);
    describe(app, output);
}

void waylandOutputRemoved(WaylandApp* app, uint32_t name) {
    for (uint32_t i = 0; i < app->outputs.count; ++i) {
        WaylandOutput* output = app->outputs.data[i];
        if (output->name != name)
            continue;
        // The windows on the output leave it.
        for (uint32_t j = 0; j < app->windows.count; ++j)
            static_cast<WaylandWindow*>(app->windows.data[j])->entered.removeFirst(output);
        app->outputs.erase(i);
        destroyOutput(output);
        app->displaysChanged = true;
        return;
    }
}

void waylandOutputsDescribe(WaylandApp* app) {
    for (uint32_t i = 0; i < app->outputs.count; ++i)
        describe(app, app->outputs.data[i]);
}

WaylandOutput* PR_NULLABLE waylandOutputOf(WaylandApp* app, wl_output* output) {
    for (uint32_t i = 0; i < app->outputs.count; ++i) {
        if (app->outputs.data[i]->output == output)
            return app->outputs.data[i];
    }
    return nullptr;
}

void waylandOutputsReset(WaylandApp* app) {
    for (uint32_t i = 0; i < app->outputs.count; ++i)
        destroyOutput(app->outputs.data[i]);
    app->outputs.reset();
}

uint32_t waylandDisplays(const PrApp* base, PrAppDisplayInfo* PR_NULLABLE out, uint32_t capacity) {
    WaylandApp* app = const_cast<WaylandApp*>(waylandAppOf(base));
    uint32_t count = 0;
    for (uint32_t i = 0; i < app->outputs.count; ++i) {
        const WaylandOutput& output = *app->outputs.data[i];
        if (!output.done)
            continue;
        // The main display is the first that the compositor announced.
        if (out != nullptr && count < capacity)
            out[count] = infoOf(app, output, count == 0);
        ++count;
    }
    return count;
}

bool waylandDisplayInfo(const PrApp* base, PrAppDisplayId id, PrAppDisplayInfo* out) {
    WaylandApp* app = const_cast<WaylandApp*>(waylandAppOf(base));
    bool first = true;
    for (uint32_t i = 0; i < app->outputs.count; ++i) {
        const WaylandOutput& output = *app->outputs.data[i];
        if (!output.done)
            continue;
        if (output.id == id) {
            *out = infoOf(app, output, first);
            return true;
        }
        first = false;
    }
    return false;
}

} // namespace pr_impl
