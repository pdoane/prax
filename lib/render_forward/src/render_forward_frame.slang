// The forward renderer's frame, as its shaders read it: its uniforms, and the frame functions of lib/render's shading
// library (pr/render_frame.slang), which read them.

#pragma once

// The uniforms' header numbers the slots, before lib/render's files declare them.
#include "render_forward_uniforms.h"

#include "pr/gpu.slang"
#include "pr/render_lights.slang"
#include "pr/render_scene.slang"
#include "pr/render_surroundings.slang"

PR_GPU_UNIFORMS(RenderForwardUniforms, frame);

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

// The lights of a point: those of its cluster.
RenderClusterLights forwardLightsAt(float3 position) {
    return renderClusterLightsAt(frame.clusters, position);
}

float renderFrameTime() {
    return frame.time;
}

// The surroundings of a point that the pass shades, which the eye sees along `toEye`.
RenderSurroundings forwardSurroundingsAt(RenderSurfaceInputs inputs, float3 toEye) {
    return renderSurroundings(frame.environment, frame.behind, frame.camera, frame.probes, inputs, toEye);
}
