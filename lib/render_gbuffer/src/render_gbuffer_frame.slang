// The deferred renderer's frame, as its shaders read it: its uniforms, and the frame functions of lib/render's shading
// library (pr/render_frame.slang), which read them.

#pragma once

#include "pr/gpu.slang"
#include "pr/render_lights.slang"
#include "pr/render_scene.slang"
#include "pr/render_surroundings.slang"

#include "render_gbuffer_uniforms.h"

PR_GPU_UNIFORMS(RenderGbufferUniforms, frame);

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
RenderClusterLights gbufferLightsAt(float3 position) {
    return renderClusterLightsAt(frame.clusters, position);
}

float renderFrameTime() {
    return frame.time;
}

// Returns the four channels of a target of the G-buffer at a pixel of the view (pr/render_gbuffer.slang).
float4 renderGbufferTarget(uint target, int2 pixel) {
    uint handle = frame.targets[target / 4][target % 4];
    return prGpuGet<Texture2D<float4>>(handle).Load(int3(pixel, 0));
}

// The surroundings of a point that the pass shades, which the eye sees along `toEye`.
RenderSurroundings gbufferSurroundingsAt(RenderSurfaceInputs inputs, float3 toEye) {
    return renderSurroundings(frame.environment, frame.behind, frame.camera, frame.probes, inputs, toEye);
}
