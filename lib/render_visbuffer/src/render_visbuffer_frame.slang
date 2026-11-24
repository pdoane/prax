// The visibility buffer renderer's frame, as its shaders read it: its uniforms, and the frame functions of lib/render's
// shading library (pr/render_frame.slang), which read them.

#pragma once

#include "pr/gpu.slang"
#include "pr/render_lights.slang"
#include "pr/render_scene.slang"
#include "pr/render_surroundings.slang"

#include "render_visbuffer_uniforms.h"

PR_GPU_UNIFORMS(RenderVisbufferUniforms, frame);

uint renderFrameMaterials() {
    return frame.materials;
}

uint renderFrameView() {
    return frame.view;
}

PrRenderCameraRecord renderFrameCamera() {
    return frame.camera;
}

PrRenderShadowRecord renderFrameShadow() {
    return frame.shadow;
}

uint renderFrameTables() {
    return frame.tables;
}

// The lights of a point of the view: those of its cluster.
RenderClusterLights visbufferLightsAt(float3 position) {
    return renderClusterLightsAt(frame.clusters, position);
}

// The lights of a point of the view that the pixel `pixel` shows, with the visibility of the lights of an area that the
// view's traced shadows give the pixel.
RenderClusterLights visbufferShadowedLightsAt(float3 position, int2 pixel) {
    RenderClusterLights lights = renderClusterLightsAt(frame.clusters, position);
    if (frame.areaShadows != 0)
        lights.areaVisibility = prGpuGet<Texture2D<float>>(frame.areaShadows).Load(int3(pixel, 0));
    return lights;
}

float renderFrameTime() {
    return frame.time;
}

// The surroundings of a point that the pass shades, which the eye sees along `toEye`.
RenderSurroundings visbufferSurroundingsAt(RenderSurfaceInputs inputs, float3 toEye) {
    return renderSurroundings(frame.environment, frame.behind, frame.camera, frame.probes, inputs, toEye);
}
