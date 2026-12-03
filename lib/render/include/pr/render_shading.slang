// What lib/render gives a shading model: the scene's lights as they arrive at a point of a surface, with the scene's
// shadow map, the direction to the eye, and the split sum of the library's specular lobe. The file also holds the sum
// over the lights that every model shares, and the shading model that the library ships, which is the Khronos PBR
// material model (pr/render_brdf.slang).
//
// A shading model is a structure that implements IRenderSurface (pr/render_surface.slang): the model's surface, with
// the method that prepares a pixel's context, and the methods that compute the radiance that leaves the surface under
// one light, under its surroundings, and by its own emission. renderShade calls them for any model, so no technique
// names a model or reads a field of its surface but `alpha`. A renderer gives renderShade the lights of the point that
// it shades (IRenderLights, pr/render_lights.slang) and the point's surroundings (IRenderSurroundings).
//
// This file's slot is the shadow map's Texture slot, PR_RENDER_SLOT_SHADOW_MAP (pr/render_scene.slang). A pipeline that
// includes it also gives the slots of the files that it includes.

#pragma once

#include "pr/render_behind.slang"
#include "pr/render_brdf.slang"
#include "pr/render_environment.slang"
#include "pr/render_light_sample.slang"
#include "pr/render_light_shapes.slang"
#include "pr/render_lights.slang"
#include "pr/render_scene.slang"
#include "pr/render_shadow_ranges.slang"
#include "pr/render_surface.slang"
#include "pr/render_surroundings.slang"
#include "pr/render_table.slang"

// ---------------------------------------------------------------------------------------------------------------------
// The split sum

// The library's table, which every shader set has first (prRenderSplitSumTable, pr/render_shaders.h).
static const RenderTable kRenderTableSplitSum = {float2(0, 0), float2(32, 32)};

// Returns the split sum of the library's specular lobe, GGX with the height-correlated Smith visibility and Schlick's
// Fresnel term, for a roughness and the cosine `nv` of the eye's angle to the normal: the scale and the bias that
// renderBrdfReflection takes (pr/render_brdf.slang). The two are read from a table of the lobe's integral over the
// directions of light. The table's second axis is the square root of the cosine, which gives the grazing angles, where
// the split sum changes fastest, more of its rows.
float2 renderSplitSum(uint tables, float roughness, float nv) {
    return renderTableSample(tables, kRenderTableSplitSum, float2(roughness, sqrt(saturate(nv)))).xy;
}

float2 renderSplitSum(float roughness, float nv) {
    return renderSplitSum(renderFrameTables(), roughness, nv);
}

// Returns the directional albedo of glTF's sheen lobe (renderSheenLobe, pr/render_lobes.slang) for a sheen roughness
// and the cosine `nv` of a direction's angle to the normal: the part of an even light that the lobe scatters toward
// that direction, which KHR_materials_sheen's layering takes from what is under the sheen ("Sheen layering", the
// function E). It is the third number of the library's table, beside the split sum, by the same axes.
float renderSheenAlbedo(uint tables, float roughness, float nv) {
    return renderTableSample(tables, kRenderTableSplitSum, float2(roughness, sqrt(saturate(nv)))).z;
}

float renderSheenAlbedo(float roughness, float nv) {
    return renderSheenAlbedo(renderFrameTables(), roughness, nv);
}

// ---------------------------------------------------------------------------------------------------------------------
// Shadows

#if defined(PR_RENDER_SLOTS)

#if !defined(PR_RENDER_SLOT_SHADOW_MAP)
#error "a pipeline defines PR_RENDER_SLOT_SHADOW_MAP, a Texture slot, before pr/render_shading.slang"
#endif
PR_GPU_TEXTURE(Texture2D<float>, renderSlotShadowMap, PR_RENDER_SLOT_SHADOW_MAP);

// Returns the depth that a shadow's map holds at a texel.
float renderShadowDepth(PrRenderShadowRecord shadow, int2 texel) {
    return renderSlotShadowMap.Load(int3(texel, 0));
}

#else

float renderShadowDepth(PrRenderShadowRecord shadow, int2 texel) {
    return prGpuGet<Texture2D<float>>(shadow.map).Load(int3(texel, 0));
}

// Returns the least and the greatest depth that the shadow's map holds in the texels from `low` to `high`, with the far
// plane's past its edge, as the blocks of its ranges that cover them hold them (pr/render_shadow_ranges.slang). Returns
// the widest range, from 0 to 1, if the shadow has no ranges.
float2 renderShadowRange(PrRenderShadowRecord shadow, int2 low, int2 high) {
    if (shadow.ranges == 0)
        return float2(0, 1);
    // The least level whose blocks are as wide as the texels, so that two blocks along each axis cover them.
    uint size = uint(shadow.size);
    uint extent = uint(max(high.x - low.x, high.y - low.y));
    uint level = clamp(firstbithigh(extent) + 1, kPrRenderShadowRangeFirstLevel, renderShadowRangeLevels(size));
    int2 first = low >> int(level);
    int2 last = high >> int(level);
    // Texels wider than the map's last level, which has one block, span more blocks than are read.
    if (any(last - first > 1))
        return float2(0, 1);
    uint width = renderShadowRangeWidth(size, level);
    uint start = renderShadowRangeFirst(size, level);
    float2 range = float2(1, 0);
    for (uint i = 0; i < 4; ++i) {
        int2 block = first + int2(i & 1, i >> 1);
        float2 held = float2(1, 1);
        if (all(block >= 0) && all(block < int(width)))
            held = prGpuLoad<float2>(shadow.ranges, (start + uint(block.y) * width + uint(block.x)) * 8);
        if (all(block <= last))
            range = float2(min(range.x, held.x), max(range.y, held.y));
    }
    return range;
}

#endif

// Returns the depth that a shadow's map holds at the texel nearest to a place in it, where a texel's center is at whole
// numbers. A texel outside the map holds nothing, which is the far plane's depth.
float renderShadowStored(PrRenderShadowRecord shadow, float2 at) {
    int2 texel = int2(floor(at + 0.5));
    int size = int(shadow.size);
    if (any(texel < 0) || any(texel >= size))
        return 1;
    return renderShadowDepth(shadow, texel);
}

// The numbers of taps with which a point's shadow is found: those that look for what stands between the point and the
// light, and those that weigh how much of the light's source it hides.
static const uint kRenderShadowSearchTaps = 16;
static const uint kRenderShadowFilterTaps = 32;

// The widest that a shadow's edge is filtered for the size of the light's source, as a radius in texels. The taps are
// too few to cover a wider disc evenly.
static const float kRenderShadowMaxRadius = 32;

// The turn between one tap and the next, as its cosine and sine: the golden angle, which spreads any number of taps
// evenly about a disc's middle (Vogel's spiral).
static const float2 kRenderShadowTurn = float2(-0.7373688780783197, 0.6754902942615238);

// Returns the place of tap `index` of `count` on the unit disc, and turns `direction`, the unit direction of the tap,
// to the next tap's. The taps cover equal areas of the disc.
float2 renderShadowTap(uint index, uint count, inout float2 direction) {
    float2 tap = direction * sqrt((float(index) + 0.5) / float(count));
    direction = float2(direction.x * kRenderShadowTurn.x - direction.y * kRenderShadowTurn.y,
        direction.x * kRenderShadowTurn.y + direction.y * kRenderShadowTurn.x);
    return tap;
}

// Returns the part of a shadow's light that reaches a point of a surface, from 0 to 1, as `camera` sees the point: the
// part of the light's source that the point sees past what the shadow map holds, as a filter of the map estimates it
// (Fernando's "Percentage-Closer Soft Shadows", 2005).
//
// The source is a disc of the light's angular size. From the point, what stands at a distance d toward the light hides
// the source across a disc of the map of radius d times the tangent of that size. So the taps first look for what the
// map holds nearer to the light than the point, across the disc of the nearest that the map can hold. With nothing
// there, the point is lit. Otherwise the mean depth of what was found gives the disc that the second taps cover, and
// the part of them that the map does not hide is the result. A shadow's edge is therefore sharp where the shadow
// touches what casts it, and widens with the distance from it, as the sun's does.
//
// The disc is never smaller than a texel of the map, nor than a pixel of the camera's target at the point, so that an
// edge is never sharper than the picture can show.
//
// Each tap compares the map with the depth of the surface's own plane at the tap, by the surface's normal, since the
// plane of a surface that slants from the light is nearer to the light on one side of the point. The point is first
// moved off its surface by the width of a texel, and each depth by another, so that a surface does not shadow itself. A
// depth past the map's far plane, such as that of ground beyond what casts shadows, is compared as a depth on that
// plane, so that only what the map holds shadows it.
//
// The ranges of the map's depths, where the shadow has them, decide most points without the taps: those whose disc is
// nearer to the light than none of the map, or than all of it.
float renderShadowLight(PrRenderShadowRecord shadow, PrRenderCameraRecord camera, float3 position, float3 normal) {
    float texel = shadow.texel;
    float4 clip = renderClipPoint(shadow.view, position + normal * texel);
    float2 at = float2(clip.x * 0.5 + 0.5, 0.5 - clip.y * 0.5) * shadow.size - 0.5;
    float depth = clip.z;
    float bias = texel / shadow.depth;

    // The change of the plane's depth from one texel to the next. The rows of the light's matrix are its axes over the
    // half width and the depth of its view. A plane that the light grazes, or does not face, slants as one that turns a
    // fifth of the way toward the light.
    float half = texel * shadow.size * 0.5;
    float2 across = float2(dot(shadow.view.viewProjection[0].xyz, normal), dot(shadow.view.viewProjection[1].xyz, normal));
    float along = min(dot(shadow.view.viewProjection[2].xyz, normal) * shadow.depth, -0.2);
    float2 slope = float2(-across.x, across.y) * (half * texel / (along * shadow.depth));

    // A texel's width is the least radius, and a pixel's at the point if it is wider.
    float distance = length(camera.position.xyz - position);
    float least = max(1.0, distance * camera.pixelSpread / texel);
    float spread = shadow.spread * shadow.depth / texel;
    float searchRadius = max(min(max(depth, 0) * spread, kRenderShadowMaxRadius), least);

#if !defined(PR_RENDER_SLOTS)
    // Where the ranges of the texels that the taps can read show that each tap would find what stands in the light's
    // way, or that none would, the answer is the taps' without them. A tap's plane is no further from the point's depth
    // than the slope over the disc's radius.
    float reach = length(slope) * searchRadius;
    float2 range = renderShadowRange(shadow, int2(floor(at - searchRadius + 0.5)), int2(floor(at + searchRadius + 0.5)));
    if (range.x >= min(depth + reach, 1.0) - bias)
        return 1;
    if (range.y < min(depth - reach, 1.0) - bias)
        return 0;
#endif

    float blockers = 0;
    float blockerDepth = 0;
    float2 direction = float2(1, 0);
    for (uint i = 0; i < kRenderShadowSearchTaps; ++i) {
        float2 tap = renderShadowTap(i, kRenderShadowSearchTaps, direction) * searchRadius;
        float stored = renderShadowStored(shadow, at + tap);
        if (stored < min(depth + dot(slope, tap), 1.0) - bias) {
            blockers += 1;
            blockerDepth += stored;
        }
    }
    if (blockers == 0)
        return 1;
    float radius = max(min((depth - blockerDepth / blockers) * spread, searchRadius), least);
    // Where everything about the point stands in the light's way, so it does within the second disc, which is no wider.
    if (blockers == float(kRenderShadowSearchTaps))
        return 0;

    float lit = 0;
    direction = float2(1, 0);
    for (uint i = 0; i < kRenderShadowFilterTaps; ++i) {
        float2 tap = renderShadowTap(i, kRenderShadowFilterTaps, direction) * radius;
        if (renderShadowStored(shadow, at + tap) >= min(depth + dot(slope, tap), 1.0) - bias)
            lit += 1;
    }
    return lit / float(kRenderShadowFilterTaps);
}

// ---------------------------------------------------------------------------------------------------------------------
// Lights

// Returns the unit direction from a point of a surface toward a camera.
float3 renderShadingToEye(PrRenderCameraRecord camera, RenderSurfaceInputs inputs) {
    return normalize(camera.position.xyz - inputs.position);
}

// Returns the angle from the middle of a light's source to its edge, as a point sees it, in radians: the light's own
// for a directional light, and for a point or spot light the angle that the radius of its source spans at the point.
float renderLightAngularRadius(PrRenderLightRecord light, float3 position) {
    float size = light.cone.z;
    if (uint(light.direction.w) == kPrRenderLightDirectional || size <= 0)
        return size;
    return asin(saturate(size / max(length(light.position.xyz - position), 1e-4)));
}

// Returns a light as it arrives at a point of a surface, which `camera` sees, in `shadow` if `shadowed`. The point's
// own normal, not its material's, places it in the light's shadow, on the side of the surface that faces the light: a
// surface that a light reaches from behind, as one that transmits light passes it, does not shadow the light that
// passes through it.
//
// A light of an area casts no shadow here: a renderer that traces its shadows gives its visibility through the lights
// (IRenderLights::visibility). Its direction is toward the middle of its surface. Its irradiance is that of the plane
// that faces that direction, as the solid angle of its surface times its luminance: exact for a sphere, and the area
// that the surface shows over the distance squared for the others, which is exact far from the light. The angular
// radius is that of the cone of the same solid angle. Without `areas`, the light is taken to have none
// (IRenderLights::areas), and the code of an area is not compiled where the argument is a constant.
RenderShadingLight renderShadingLight(PrRenderLightRecord record, bool shadowed, PrRenderShadowRecord shadow,
    PrRenderCameraRecord camera, RenderSurfaceInputs inputs, bool areas) {
    RenderShadingLight light;
    light.visibility = 1;
    if (!areas) {
        light.surface.kind = kRenderLightSurfaceNone;
        light.surface.center = record.position.xyz - inputs.position;
        light.surface.axisX = float3(0, 0, 0);
        light.surface.axisY = float3(0, 0, 0);
        light.surface.luminance = float3(0, 0, 0);
    } else {
        light.surface = renderLightSurface(record, inputs.position);
    }
    if (areas && uint(record.direction.w) >= kPrRenderLightSphere) {
        float3 offset = record.position.xyz - inputs.position;
        float length2 = dot(offset, offset);
        light.toLight = length2 > 0 ? offset * rsqrt(length2) : inputs.normal;
        light.irradiance = float3(0, 0, 0);
        light.angularRadius = 0;
        RenderLightSurface surface = light.surface;
        if (surface.kind != kRenderLightSurfaceNone) {
            // The surface's area as the point sees it, over its distance squared: the projected solid angle of the cone
            // of the same solid angle, sin^2 of its half angle, which is at most 1.
            float3 normal = cross(surface.axisX, surface.axisY);
            float area = length(normal) * (surface.kind == kRenderLightSurfaceQuad ? 4.0 : kRenderPi);
            float distance2 = max(dot(surface.center, surface.center), 1e-12);
            float shown = abs(dot(normal, surface.center)) / max(length(normal) * sqrt(distance2), 1e-12);
            float sine2 = min(area * shown / (kRenderPi * distance2), 1);
            light.irradiance = surface.luminance * (kRenderPi * sine2);
            light.angularRadius = asin(sqrt(sine2));
        }
        return light;
    }
    light.irradiance = renderLightIrradiance(record, inputs.position, light.toLight);
    light.angularRadius = renderLightAngularRadius(record, inputs.position);
    if (shadowed) {
        float3 facing = dot(inputs.normal, light.toLight) < 0 ? -inputs.normal : inputs.normal;
        light.visibility = renderShadowLight(shadow, camera, inputs.position, facing);
    }
    return light;
}

// Returns the radiance that leaves a point of a surface toward `toEye`, the unit direction toward the eye, by the
// surface's shading model: the light of `surroundings`, that of each of `lights`, both of which the renderer gives for
// the point, and what the surface emits times `emission`, the factor that takes the emission to luminance
// (renderMaterialEmission). The model prepares its context once, and every term reads it. The light of the frame's
// shadow is shadowed by the map, and every light by the visibility that `lights` gives it.
float3 renderShade<S : IRenderSurface, L : IRenderLights, A : IRenderSurroundings>(S surface,
    RenderSurfaceInputs inputs, float3 toEye, float emission, L lights, A surroundings) {
    S.Context context = surface.prepare(toEye);
    float3 color = surface.indirectRadiance(context, toEye, surroundings);
    PrRenderShadowRecord shadow = renderFrameShadow();
    PrRenderCameraRecord camera = renderFrameCamera();
    uint count = lights.count();
    for (uint i = 0; i < count; ++i) {
        uint index = lights.index(i);
        PrRenderLightRecord record = lights.light(index);
        RenderShadingLight light = renderShadingLight(record, index == shadow.light, shadow, camera, inputs,
            lights.areas());
        light.visibility *= lights.visibility(index, record);
        color += surface.directRadiance(context, toEye, light);
    }
    return color + surface.emittedRadiance(context, toEye) * emission;
}

// Returns the radiance that leaves a point of a surface toward the camera, as scene-referred linear sRGB, and in alpha
// the surface's alpha. It is inlined so that the compiled code has no function for it beside renderShade's.
[ForceInline]
float4 renderShadeAlpha<S : IRenderSurface, L : IRenderLights, A : IRenderSurroundings>(S surface,
    RenderSurfaceInputs inputs, float3 toEye, float emission, L lights, A surroundings) {
    return float4(renderShade(surface, inputs, toEye, emission, lights, surroundings), surface.alpha);
}

// ---------------------------------------------------------------------------------------------------------------------
// The surroundings, as the layers of the Khronos PBR model gather them

// Returns the radiance of a point's surroundings as glTF's sheen lobe of a roughness gathers it, for a surface with the
// unit normal `normal` seen from `toEye`.
//
// The reference filters a second cube for the Charlie distribution (getIBLRadianceCharlie of ibl.glsl). The scene has
// one cube, filtered for GGX, and a second would take a texture slot that the smallest device does not have. The sheen
// lobe is wide at every roughness: its distribution is a power of the sine of the half vector's angle, so it gathers
// light from most of the hemisphere, with more from the side opposite the eye for a low roughness. So the sheen reads
// the cube's level of a roughness of 1 about the mirror direction, mixed with the environment's diffuse light about the
// normal by the sheen's roughness. It is exact in an even environment, and it has no highlight of a small source.
float3 renderSurroundingsSheen<A : IRenderSurroundings>(A surroundings, float3 normal, float3 toEye, float roughness) {
    float3 about = surroundings.radiance(reflect(-toEye, normal), 1);
    return lerp(about, surroundings.irradiance(normal), saturate(roughness) * 0.5);
}

// Returns the light that a surface at `position` transmits toward the eye from behind it, with the volume's attenuation
// along the path of the eye's ray through the surface's thickness (KHR_materials_transmission and KHR_materials_volume;
// getIBLVolumeRefraction and getVolumeTransmissionRay of the reference).
//
// The eye's ray bends into the surface by its index of refraction and leaves it after the surface's thickness. The
// light is what the scene behind the surface shows at the point where the ray leaves, which is the reference's rule: it
// does not bend the ray again where it leaves, and it reads the scene as the camera sees it, so what is not on screen
// is not refracted. A surface without thickness is a thin wall, which does not bend the ray at all. Dispersion refracts
// each channel by an index of its own (KHR_materials_dispersion, "Implementation": the indices spread about the
// surface's by (ior - 1) * 0.025 * dispersion).
float3 renderPbrTransmitted<A : IRenderSurroundings>(RenderPbrSurface surface, float3 position, float3 toEye,
    A surroundings) {
    float ior = max(surface.ior, 1e-3);
    float roughness = renderBrdfTransmissionRoughness(surface.roughness, ior);
    float3 light;
    float path = surface.thickness;
    if (surface.dispersion > 0) {
        float spread = (ior - 1) * 0.025 * surface.dispersion;
        float3 iors = float3(ior - spread, ior, ior + spread);
        for (uint i = 0; i < 3; ++i) {
            float3 direction = refract(-toEye, surface.normal, 1 / iors[i]);
            if (dot(direction, direction) <= 0)
                direction = -toEye;
            light[i] = surroundings.behind(position + direction * surface.thickness, direction, roughness)[i];
        }
    } else {
        float3 direction = refract(-toEye, surface.normal, 1 / ior);
        if (dot(direction, direction) <= 0)
            direction = -toEye;
        light = surroundings.behind(position + direction * surface.thickness, direction, roughness);
    }
    return light * renderBrdfAttenuation(path, surface.attenuationColor, surface.attenuationDistance);
}

// ---------------------------------------------------------------------------------------------------------------------
// The Khronos PBR model

// The lobes of a surface of the Khronos PBR model under a light: the diffuse lobe, the specular lobe, the diffuse lobe
// of the transmission through the surface, and the clearcoat's lobe.
struct RenderPbrRequests : IRenderLightRequests {
    RenderPbrSurface surface;
    RenderPbrContext context;

    RenderLightRequest request(uint lobe) {
        float3 n = surface.normal;
        if (lobe == 1 && context.layered && surface.anisotropy > 0)
            return renderLightRequestGgxAnisotropic(n, context.anisotropic);
        if (lobe == 1)
            return renderLightRequestGgx(n, context.lobe);
        if (lobe == 2)
            return renderLightRequestDiffuse(-n);
        if (lobe == 3)
            return renderLightRequestGgx(surface.clearcoatNormal, context.clearcoatLobe);
        return renderLightRequestDiffuse(n);
    }
};

// Returns a light as the lobes of a surface of the Khronos PBR model see it, for the eye along `toEye`. It asks only
// for the lobes that the surface has.
RenderPbrLight renderPbrLight(RenderPbrSurface surface, RenderPbrContext context, float3 toEye,
    RenderShadingLight light) {
    RenderPbrRequests requests = {surface, context};
    // The lobes that the surface lacks are not integrated, and gather nothing.
    uint asked = 3;
    if (context.layered && (surface.diffuseTransmission > 0 || surface.transmission > 0))
        asked |= 4;
    if (context.layered && surface.clearcoat > 0)
        asked |= 8;
    RenderLightLobe lobes[kRenderLightMaxLobes];
    renderLightLobes(light, toEye, requests, asked, lobes);
    RenderPbrLight gathered;
    gathered.diffuse = lobes[0];
    gathered.specular = lobes[1];
    gathered.behind = lobes[2];
    gathered.coat = lobes[3];
    return gathered;
}

// The shading model of a RenderPbrSurface, which the library's material types compute, and any type of an application
// that names it as its Surface.
//
// The model shades a light by its lobes (renderPbrLight), so a light of an area lights it as an area, and the source of
// a punctual light widens its GGX lobe (renderLightWidened). A lobe is never narrower than renderBrdfAlpha allows.
extension RenderPbrSurface : IRenderSurface {
    typedef RenderPbrContext Context;

    // What every light of the pixel shares: the specular lobe's terms for the eye, the surface's reflection, and what
    // each layer reflects toward the eye.
    Context prepare(float3 toEye) {
        float sheen = 0;
        if (any(sheenColor > 0))
            sheen = renderSheenAlbedo(sheenRoughness, dot(normal, toEye));
        return renderBrdfPrepare(this, toEye, sheen);
    }

    // The model's lobes under one light.
    float3 directRadiance(Context context, float3 toEye, RenderShadingLight light) {
        RenderPbrLight lobes = renderPbrLight(this, context, toEye, light);
        float sheen = 0;
        if (context.layered && context.sheenScale > 0)
            sheen = renderSheenAlbedo(sheenRoughness, dot(normal, lobes.diffuse.toLight));
        return renderBrdfDirect(this, context, toEye, lobes, sheen) * light.visibility;
    }

    // The diffuse light of the surroundings, dimmed by the surface's occlusion, and their radiance about the direction
    // that the surface mirrors toward the eye, filtered for the surface's roughness and dimmed by the specular
    // occlusion of the same occlusion and by the surface's horizon. Each layer gathers the surroundings for itself.
    float3 indirectRadiance<A : IRenderSurroundings>(Context context, float3 toEye, A surroundings) {
        float nv = saturate(dot(normal, toEye));
        float2 split = renderSplitSum(roughness, nv);
        float reflected = renderSpecularOcclusion(nv, occlusion, roughness);
        if (!context.layered) {
            float3 mirrored = reflect(-toEye, normal);
            float3 radiance = surroundings.radiance(mirrored, roughness) *
                (reflected * renderHorizonOcclusion(mirrored, geometricNormal));
            return renderBrdfIndirect(this, toEye, radiance, surroundings.irradiance(normal) * occlusion, split);
        }
        RenderPbrEnvironment environment;
        float3 mirrored = renderBrdfMirrored(this, toEye);
        environment.radiance = surroundings.radiance(mirrored, roughness) *
            (reflected * renderHorizonOcclusion(mirrored, geometricNormal));
        environment.irradiance = surroundings.irradiance(normal) * occlusion;
        environment.behind = float3(0, 0, 0);
        environment.coat = float3(0, 0, 0);
        environment.sheen = float3(0, 0, 0);
        environment.transmitted = float3(0, 0, 0);
        if (diffuseTransmission > 0)
            environment.behind = surroundings.irradiance(-normal) * occlusion;
        if (clearcoat > 0) {
            float3 coated = reflect(-toEye, clearcoatNormal);
            float coatNv = saturate(dot(clearcoatNormal, toEye));
            environment.coat = surroundings.radiance(coated, clearcoatRoughness) *
                (renderSpecularOcclusion(coatNv, occlusion, clearcoatRoughness) *
                    renderHorizonOcclusion(coated, geometricNormal));
        }
        if (context.sheenScale > 0)
            environment.sheen = renderSurroundingsSheen(surroundings, normal, toEye, sheenRoughness) * occlusion;
        if (transmission > 0)
            environment.transmitted = renderPbrTransmitted(this, this.position, toEye, surroundings) * occlusion;
        return renderBrdfIndirectLayered(this, context, environment, split);
    }

    override float3 emittedRadiance(Context context, float3 toEye) {
        return renderBrdfEmitted(this, context);
    }

    // The model's scattering (pr/render_brdf.slang): the reflection of directRadiance from one direction, and the
    // extensions' own transmission.
    override float3 scatterValue(Context context, float3 toEye, float3 toLight, bool inside) {
        float sheen = 0;
        if (context.layered && context.sheenScale > 0)
            sheen = renderSheenAlbedo(sheenRoughness, abs(dot(normal, toLight)));
        return renderBrdfScatter(this, context, toEye, toLight, inside, sheen);
    }

    override float scatterPdf(Context context, float3 toEye, float3 toLight, bool inside) {
        return renderBrdfScatterPdf(this, context, toEye, toLight, inside);
    }

    override float3 scatterDirection(Context context, float3 toEye, float3 random, bool inside) {
        return renderBrdfScatterDirection(this, context, toEye, random, inside);
    }

    override float3 scatterThrough(Context context, float3 toEye, bool inside) {
        return renderBrdfScatterThrough(this, context, toEye, inside);
    }

    override RenderScatterMedium scatterMedium(Context context) {
        return renderBrdfScatterMedium(this);
    }
}
