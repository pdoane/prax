// The environment of lib/render's scene, as shaders read it: the light that arrives from every direction around the
// scene (PrRenderEnvironmentRecord). A cube holds its radiance, filtered at each level for the specular lobe of a
// rougher surface, and the record holds its diffuse light as spherical harmonics. A shading model lights surfaces with
// both, and a renderer draws the first level as a view's background.
//
// On a device without bindless the cube is a Texture slot, whose number the pipeline gives as
// PR_RENDER_SLOT_ENVIRONMENT (pr/render_scene.slang).

#pragma once

#include "pr/render_scene.slang"

#if defined(PR_RENDER_SLOTS)

#if !defined(PR_RENDER_SLOT_ENVIRONMENT)
#error "a pipeline defines PR_RENDER_SLOT_ENVIRONMENT, a Texture slot, before pr/render_environment.slang"
#endif
PR_GPU_TEXTURE(TextureCube<float4>, renderSlotEnvironment, PR_RENDER_SLOT_ENVIRONMENT);

// Returns the radiance that the environment's cube holds along a direction of the environment's space, at a level of
// detail.
float3 renderEnvironmentSample(PrRenderEnvironmentRecord environment, float3 direction, float level) {
    return renderSlotEnvironment.SampleLevel(renderSlotEnvironmentSampler, direction, level).rgb;
}

#else

float3 renderEnvironmentSample(PrRenderEnvironmentRecord environment, float3 direction, float level) {
    TextureCube<float4> cube = prGpuGet<TextureCube<float4>>(environment.cube);
    return cube.SampleLevel(prGpuGet<SamplerState>(environment.sampler), direction, level).rgb;
}

#endif

// Returns the direction of the environment's space that a direction in the world shows.
float3 renderEnvironmentDirection(PrRenderEnvironmentRecord environment, float3 direction) {
    return float3(dot(environment.rotation[0].xyz, direction), dot(environment.rotation[1].xyz, direction),
        dot(environment.rotation[2].xyz, direction));
}

// Returns the environment's radiance from a direction in the world, as a specular lobe of `roughness` gathers it about
// that direction. A roughness of 0 gives the environment itself.
float3 renderEnvironmentRadiance(PrRenderEnvironmentRecord environment, float3 direction, float roughness) {
    float level = saturate(roughness) * environment.lastLevel;
    return renderEnvironmentSample(environment, renderEnvironmentDirection(environment, direction), level) *
        environment.scale.xyz;
}

// Returns the radiance that a white surface without gloss leaves under the environment: the irradiance of a plane with
// the unit normal `normal`, in the world, divided by pi. The harmonics of three bands hold a light with one bright spot
// only roughly, and their sum can fall below zero opposite the spot, where the result is zero.
float3 renderEnvironmentIrradiance(PrRenderEnvironmentRecord environment, float3 normal) {
    float3 n = renderEnvironmentDirection(environment, normal);
    float3 sum = environment.irradiance[0].rgb + environment.irradiance[1].rgb * n.y +
        environment.irradiance[2].rgb * n.z + environment.irradiance[3].rgb * n.x +
        environment.irradiance[4].rgb * (n.x * n.y) + environment.irradiance[5].rgb * (n.y * n.z) +
        environment.irradiance[6].rgb * (3 * n.z * n.z - 1) + environment.irradiance[7].rgb * (n.x * n.z) +
        environment.irradiance[8].rgb * (n.x * n.x - n.y * n.y);
    return max(sum, 0);
}

#if !defined(PR_RENDER_SLOTS)

// ---------------------------------------------------------------------------------------------------------------------
// Sampling, for a tracer on a device with bindless
//
// The environment's distribution divides each face of the cube into cells (PrRenderEnvironmentRecord::sampling). A
// sample chooses a cell by its probability, and a point evenly across the cell's square of the face. Its density per
// unit solid angle is the cell's probability over the cell's area on the face, times the change of area to solid angle
// at the point, (1 + u^2 + v^2)^(3/2) for the point (u, v) of a face from -1 to 1.

// Returns the direction, not of unit length, through the point (u, v) of a face, as lib/gpu lays out a cube's faces.
float3 renderEnvironmentFaceDirection(uint face, float2 uv) {
    float u = uv.x;
    float v = uv.y;
    switch (face) {
        case 0:
            return float3(1, -v, -u);
        case 1:
            return float3(-1, -v, u);
        case 2:
            return float3(u, 1, v);
        case 3:
            return float3(u, -1, -v);
        case 4:
            return float3(u, -v, 1);
        default:
            return float3(-u, -v, -1);
    }
}

// Returns the face that a direction of the environment's space points through, and writes the point of the face.
uint renderEnvironmentFace(float3 d, out float2 uv) {
    float3 a = abs(d);
    if (a.x >= a.y && a.x >= a.z) {
        uv = d.x > 0 ? float2(-d.z, -d.y) / a.x : float2(d.z, -d.y) / a.x;
        return d.x > 0 ? 0 : 1;
    }
    if (a.y >= a.z) {
        uv = d.y > 0 ? float2(d.x, d.z) / a.y : float2(d.x, -d.z) / a.y;
        return d.y > 0 ? 2 : 3;
    }
    uv = d.z > 0 ? float2(d.x, -d.y) / a.z : float2(-d.x, -d.y) / a.z;
    return d.z > 0 ? 4 : 5;
}

// Returns true if the environment has a distribution to sample.
bool renderEnvironmentSamples(PrRenderEnvironmentRecord environment) {
    return environment.samplingCells != 0;
}

// Returns the density per unit solid angle with which renderEnvironmentSampleDirection chooses the unit direction
// `direction` of the world.
float renderEnvironmentDirectionPdf(PrRenderEnvironmentRecord environment, float3 direction) {
    uint cells = environment.samplingCells;
    if (cells == 0)
        return 0;
    float2 uv;
    uint face = renderEnvironmentFace(renderEnvironmentDirection(environment, direction), uv);
    uint2 cell = min(uint2((uv * 0.5 + 0.5) * float(cells)), cells - 1);
    uint count = 6 * cells * cells;
    uint index = (face * cells + cell.y) * cells + cell.x;
    float probability = prGpuLoad<float>(environment.sampling, (count + index) * 4);
    float length2 = 1 + dot(uv, uv);
    return probability * float(cells * cells) * 0.25 * length2 * sqrt(length2);
}

// Returns a unit direction of the world that the distribution chooses for three numbers from 0 to 1, and writes its
// density per unit solid angle.
float3 renderEnvironmentSampleDirection(PrRenderEnvironmentRecord environment, float3 random, out float pdf) {
    uint cells = environment.samplingCells;
    uint count = 6 * cells * cells;
    // The first cell whose sum of probabilities exceeds the number, by a search of a fixed number of steps.
    uint low = 0;
    uint high = count - 1;
    for (uint step = 0; step < 24; ++step) {
        uint middle = (low + high) / 2;
        bool above = prGpuLoad<float>(environment.sampling, middle * 4) > random.z;
        high = above ? middle : high;
        low = above ? low : min(middle + 1, high);
    }
    uint face = low / (cells * cells);
    uint within = low - face * cells * cells;
    float2 cell = float2(float(within % cells), float(within / cells));
    float2 uv = (cell + random.xy) / float(cells) * 2 - 1;
    float3 local = renderEnvironmentFaceDirection(face, uv);
    float3 d = normalize(local);
    float3 world = environment.rotation[0].xyz * d.x + environment.rotation[1].xyz * d.y +
        environment.rotation[2].xyz * d.z;
    float probability = prGpuLoad<float>(environment.sampling, (count + low) * 4);
    float length2 = 1 + dot(uv, uv);
    pdf = probability * float(cells * cells) * 0.25 * length2 * sqrt(length2);
    return world;
}

#endif

// How much darker the sun's disc is at its edge than at its middle, as a part of the middle's radiance. The radiance at
// the cosine c of the angle between the sun's surface and the line of sight is the middle's times 1 - k (1 - c): the
// linear law of limb darkening, with one constant for every color. The constant gives the disc the mean that the Sun's
// has at 550 nm, 0.8 of its middle, by the law of degree 2 that Allen's Astrophysical Quantities gives (Cox, 2000):
// 0.30 + 0.93 c - 0.23 c^2, whose mean is 0.805. That law's edge is darker, 0.30 of the middle against this one's 0.4.
static const float kRenderSunLimbDarkening = 0.6;

// The largest radiance that a pixel of the disc is given, which a half float holds.
static const float kRenderSunMaxRadiance = 60000;

// Returns the radiance of the sun's disc of the environment along a unit direction of the environment's space, as a
// pixel that spans the angle `pixelAngle` shows it: the part of the pixel that the disc covers, to within the pixel's
// width at the disc's edge. Nothing below the horizon shows the disc.
float3 renderEnvironmentSun(PrRenderEnvironmentRecord environment, float3 direction, float pixelAngle) {
    float3 sun = environment.sun.xyz;
    float size = environment.sun.w;
    if (size <= 0 || direction.y < 0 || dot(direction, sun) <= 0)
        return float3(0, 0, 0);
    // The sine of the angle from the disc's middle, which is the angle itself this near to it.
    float away = length(cross(direction, sun));
    float covered = saturate((size - away) / max(pixelAngle, 1e-9) + 0.5);
    if (covered <= 0)
        return float3(0, 0, 0);
    float cosine = sqrt(saturate(1 - (away * away) / (size * size)));
    // The law's mean over the disc is 1 - k / 3, and the radiance in the record is the disc's mean.
    float limb = (1 - kRenderSunLimbDarkening * (1 - cosine)) / (1 - kRenderSunLimbDarkening / 3);
    return min(environment.sunRadiance.rgb * (limb * covered), kRenderSunMaxRadiance);
}

// Returns the environment's radiance behind a pixel of a camera's view, which is the view's background, with the sun's
// disc if the environment has one. `pixel` is the pixel's center in the camera's target.
float3 renderEnvironmentBackground(PrRenderEnvironmentRecord environment, PrRenderCameraRecord camera, float2 pixel) {
    // The target's y runs down, and the ray's runs up.
    float3 p = float3(pixel.x / camera.targetExtent.x * 2 - 1, 1 - pixel.y / camera.targetExtent.y * 2, 1);
    float3 ray = float3(dot(camera.backgroundRay[0].xyz, p), dot(camera.backgroundRay[1].xyz, p),
        dot(camera.backgroundRay[2].xyz, p));
    float3 direction = renderEnvironmentDirection(environment, ray);
    float3 radiance = renderEnvironmentSample(environment, direction, 0) * environment.scale.xyz;
    return radiance + renderEnvironmentSun(environment, normalize(direction), camera.pixelSpread);
}
