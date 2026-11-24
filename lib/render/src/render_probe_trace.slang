// A probe volume's trace (pr/render_probes.h): a dispatch with a thread for each ray of each probe that the frame
// updates, which traces the ray through the ray scene and shades what it meets with the scene's materials, by the
// functions that every renderer calls, toward the probe. A hit becomes a point of a surface through its geometry's
// triangles (IRenderTriangles::rayInputs), with the derivatives of its texture coordinates from a cone as wide as the
// ray's share of the sphere.
//
// The point is lit by the light set and by its surroundings. Each light is tested with a shadow ray, toward a point of
// its surface chosen at random for a light of an area (ProbeShadowedLights). The surroundings are the volume as it was
// before this round, which carries light that bounced before, with the environment's part of its diffuse light taken by
// a sample of the environment's distribution and a shadow ray, where the environment has one (ProbeHitSurroundings). So
// a wall that a blocker hides from a light, or from the environment's sun, does not pass that light on. A ray that
// meets nothing reads the environment, and one that meets a back face records the face's distance and no light
// (Majercik et al. 2021, section 4.1). pr_render_pass_shaders compiles it with a shader set, for a device with
// bindless, and with RAYS for one with ray queries (render_shaders.cmake).

#include "pr/render_rays.slang"
#include "pr/render_surroundings.slang"

#include "render_probe_uniforms.h"

PR_GPU_UNIFORMS(RenderProbeUniforms, frame);

uint renderFrameMaterials() {
    return frame.materials;
}

uint renderFrameView() {
    return kPrRenderViewCamera;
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

float renderFrameTime() {
    return frame.time;
}

// Returns the words of the ray scene's mesh content, which its triangles read (renderMeshRecords).
uint4 probeWords() {
    return uint4(0, frame.rays.scene.instances, frame.rays.scene.draws, frame.rays.scene.parts);
}

// Decides a candidate by the material of its draw: whether a masked or blended material's alpha at the candidate stops
// the ray, as the shadow map decides it (renderAlphaStopsLight), with a number of the ray and the triangle for a
// blended one. A material that reads the scene behind it is not met.
struct ProbeMaskFilter : IPrGpuRayFilter {
    float3 origin;
    float3 direction;

    bool accepts(PrGpuRayHit candidate) {
        uint draw = renderRayDraw(frame.rays, candidate);
        PrRenderDrawRecord record = renderDraw(frame.rays.scene, draw);
        if ((record.flags & (kPrRenderDrawMask | kPrRenderDrawBlend)) == 0)
            return true;
        RenderRayPoint point;
        point.barycentrics = candidate.barycentrics;
        point.isFront = candidate.front;
        point.origin = origin;
        point.direction = direction;
        point.originDx = float3(0, 0, 0);
        point.originDy = float3(0, 0, 0);
        point.directionDx = float3(0, 0, 0);
        point.directionDy = float3(0, 0, 0);
        RenderTriangles0.Corners corners;
        RenderSurfaceInputs inputs = RenderTriangles0.rayInputs(probeWords(), draw, candidate.primitive, point,
            corners);
        PrRenderMaterialRecord material = renderMaterial(inputs.material);
        uint seed = probeHash(asuint(origin.x) ^ probeHash(asuint(direction.y) ^ probeHash(candidate.primitive)));
        float random = float(seed >> 8) / 16777216.0;
        return renderAlphaStopsLight(material, RenderTriangles0.alpha(material, inputs, corners), random);
    }
}

// Returns a hash of a word: Wellons's lowbias32, a mix of multiplications and shifts.
uint probeHash(uint x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

// Returns two numbers from 0 to 1 of the stream `seed`.
float2 probeRandom2(uint seed) {
    uint a = probeHash(seed);
    uint b = probeHash(a ^ 0x68e31da4u);
    return float2(float(a >> 8), float(b >> 8)) / 16777216.0;
}

// Returns three numbers from 0 to 1 of the stream `seed`.
float3 probeRandom3(uint seed) {
    uint c = probeHash(seed ^ 0x2545f491u);
    return float3(probeRandom2(seed), float(c >> 8) / 16777216.0);
}

// Returns a point of a light of an area, chosen for three numbers from 0 to 1 by the samplers that the path tracer and
// the renderers' traced shadows share (renderLightSample), as a point light for a point at `position`. The point
// light's intensity is the sample's radiance over its density times the distance squared, so that its irradiance at
// `position` is an unbiased estimate of the area light's. A sample that adds no light gives a light of no color.
PrRenderLightRecord probeAreaPoint(PrRenderLightRecord light, float3 position, float3 u) {
    RenderLightSample sample = renderLightSample(light, position, u);
    PrRenderLightRecord point;
    point.position = float4(position + sample.toLight * sample.distance, 0);
    point.direction = float4(0, 0, -1, float(kPrRenderLightPoint));
    point.color = float4(sample.valid ? sample.light * (sample.distance * sample.distance) : float3(0, 0, 0), 0);
    point.cone = float4(0, 0, 0, 0);
    return point;
}

// Returns true if nothing that casts a shadow lies between a point of a surface, whose unit normal is `normal`, and the
// point `distance` away along the unit `toLight`.
bool probeLit(float3 position, float3 normal, float3 toLight, float distance) {
    float3 facing = dot(normal, toLight) < 0 ? -normal : normal;
    PrGpuRay ray = {renderRayOffset(position, facing), 0, toLight, distance};
    ProbeMaskFilter filter = {ray.origin, ray.direction};
    return !renderRayScene(frame.rays).anyHit(ray, kRenderRayCasters, 0, filter);
}

// The light set at a point of a surface, each light tested with a ray from the point toward it. A punctual light is
// tested toward its position or along its direction. A light of an area stands as a point light at a point of its
// surface that each ray chooses at random (probeAreaPoint), tested toward that point, so the probe's rays and its
// hysteresis average the light's shadowed irradiance. A light in a shadow arrives with no color.
struct ProbeShadowedLights : IRenderLights {
    RenderLightList lights;
    float3 position;
    float3 normal;              // the surface's own, of unit length
    uint seed;                  // the ray's stream of random numbers

    uint count() {
        return lights.count();
    }

    uint index(uint i) {
        return lights.index(i);
    }

    PrRenderLightRecord light(uint index) {
        PrRenderLightRecord record = lights.light(index);
        uint kind = uint(record.direction.w);
        if (kind >= kPrRenderLightSphere)
            record = probeAreaPoint(record, position, probeRandom3(seed ^ probeHash(index + 1)));
        if (all(record.color.rgb <= 0))
            return record;
        float3 toLight;
        float distance = 3.0e38;
        if (kind == kPrRenderLightDirectional) {
            toLight = -normalize(record.direction.xyz);
        } else {
            float3 offset = record.position.xyz - position;
            distance = length(offset);
            toLight = offset / max(distance, 1e-6);
            // The ray toward a point of a light's surface stops short of the surface.
            if (kind >= kPrRenderLightSphere)
                distance *= 0.999;
        }
        if (!probeLit(position, normal, toLight, distance))
            record.color = float4(0, 0, 0, 0);
        return record;
    }
}

// The surroundings of a point that a probe's ray meets: the volume's light as it was before the frame, with the
// environment's part of it replaced by a sample of the environment's distribution, tested with a ray, where the
// environment has a distribution. The volume's diffuse light splits into the environment's part, V(n) Eenv(n), and the
// scene's (RenderSurroundings). The scene's part is kept, and the environment's is the sample's, so a sun of the
// environment casts its shadows at the point instead of reaching it wherever the probes about it see the sky.
struct ProbeHitSurroundings : IRenderSurroundings {
    RenderSurroundings volume;
    bool sampled;                   // the environment has a distribution, and the sample was taken
    float3 toSample;                // the unit direction of the sample
    float3 sample;                  // its radiance over its density, zero if it is shadowed

    float3 irradiance(float3 normal) {
        if (!sampled)
            return volume.irradiance(normal);
        float3 environment = sample * (max(dot(normal, toSample), 0) / kRenderProbePi);
        if (volume.probes.countX == 0)
            return environment;
        RenderProbeLight light = renderProbeCageRead(volume.probes, volume.cage, normal);
        float3 scene = max(light.irradiance - light.visibility * renderEnvironmentIrradiance(volume.environment,
            normal), 0);
        return scene * light.weight + environment;
    }

    float3 radiance(float3 direction, float roughness) {
        return volume.radiance(direction, roughness);
    }

    float3 behind(float3 point, float3 direction, float roughness) {
        return volume.behind(point, direction, roughness);
    }
}

// Returns the radiance that leaves the point where a ray meets the triangle `triangle` of the draw `draw` toward the
// ray's origin, of a kind of geometry whose triangles are T.
float4 probeShadeOf<T : IRenderTriangles>(uint4 words, uint draw, uint triangle, RenderRayPoint point, uint seed) {
    T.Corners corners;
    RenderSurfaceInputs inputs = T.rayInputs(words, draw, triangle, point, corners);
    PrRenderMaterialRecord material = renderMaterial(inputs.material);
    ProbeShadowedLights lights;
    lights.lights.buffer = frame.clusters.lights;
    lights.lights.lightCount = frame.clusters.lightCount;
    lights.position = inputs.position;
    lights.normal = inputs.geometricNormal;
    lights.seed = seed;
    float3 toEye = -point.direction;
    ProbeHitSurroundings surroundings;
    surroundings.volume = renderSurroundings(frame.environment, frame.behind, frame.camera, frame.volume, inputs,
        toEye);
    surroundings.sampled = false;
    surroundings.toSample = float3(0, 0, 1);
    surroundings.sample = float3(0, 0, 0);
    if (renderEnvironmentSamples(frame.environment)) {
        float pdf;
        float3 toSample = renderEnvironmentSampleDirection(frame.environment, probeRandom3(seed ^ 0x5bd1e995u), pdf);
        surroundings.sampled = true;
        surroundings.toSample = toSample;
        if (pdf > 0 && probeLit(inputs.position, inputs.geometricNormal, toSample, 3.0e38))
            surroundings.sample = renderEnvironmentRadiance(frame.environment, toSample, 0) / pdf;
    }
    return T.radiance(material, inputs, corners, toEye, lights, surroundings);
}

// Returns direction `index` of `count` of a spherical Fibonacci set, which covers the sphere evenly (Marques et al.
// 2013, equation 2).
float3 probeFibonacci(uint index, uint count) {
    float z = 1 - (2 * float(index) + 1) / float(count);
    float r = sqrt(saturate(1 - z * z));
    // The golden angle, 2 pi (1 - 1 / phi).
    float phi = 2.39996322972865 * float(index);
    return float3(cos(phi) * r, sin(phi) * r, z);
}

// Returns the direction of ray `ray` of every probe in this frame: the Fibonacci set, turned by the frame's rotation.
float3 probeRayDirection(uint ray) {
    float3 d = probeFibonacci(ray, frame.rayCount);
    return float3(dot(frame.turn[0].xyz, d), dot(frame.turn[1].xyz, d), dot(frame.turn[2].xyz, d));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void probeTrace(uint3 id : SV_DispatchThreadID) {
    uint ray = id.x;
    uint slot = id.y;
    if (ray >= frame.rayCount || slot >= frame.budget)
        return;
    uint probe = (frame.first + slot) % renderProbeCount(frame.volume);
    PrRenderProbeState state = renderProbeState(frame.volume, probe);
    if (state.kind == kPrRenderProbeAsleep || state.kind == kPrRenderProbeOff)
        return;
    float3 origin = renderProbePosition(frame.volume, renderProbeCoordinates(frame.volume, probe), state);
    float3 direction = probeRayDirection(ray);

    // The ray's cone covers its share of the sphere, 4 pi / rays, whose width is about the square root of that solid
    // angle. Its two steps are perpendicular to the ray.
    float width = sqrt(4 * kRenderProbePi / float(frame.rayCount));
    float3 side = normalize(cross(direction, abs(direction.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
    RenderRayPoint point;
    point.origin = origin;
    point.direction = direction;
    point.originDx = float3(0, 0, 0);
    point.originDy = float3(0, 0, 0);
    point.directionDx = side * width;
    point.directionDy = cross(direction, side) * width;

    PrGpuRay traced = {origin, 0, direction, 3.0e38};
    ProbeMaskFilter filter = {origin, direction};
    PrGpuRayHit hit = renderRayScene(frame.rays).nearestHit(traced, frame.mask, 0, filter);
    float4 result;
    if (!hit.hits()) {
        result = float4(renderEnvironmentRadiance(frame.environment, direction, 0), asfloat(kRenderProbeMissBits));
    } else {
        uint draw = renderRayDraw(frame.rays, hit);
        PrRenderDrawRecord record = renderDraw(frame.rays.scene, draw);
        bool backface = !hit.front && (record.flags & kPrRenderDrawDoubleSided) == 0;
        if (backface) {
            result = float4(0, 0, 0, -hit.t);
        } else {
            point.barycentrics = hit.barycentrics;
            point.isFront = hit.front;
            uint seed = probeHash(probeHash(probe * frame.rayCount + ray) ^ probeHash(frame.update + 0x632be5abu));
            float3 radiance = probeShadeContent(0, probeWords(), draw, hit.primitive, point, seed).rgb;
            result = float4(max(radiance, 0), hit.t);
        }
    }
    RWByteAddressBuffer rays = prGpuGet<RWByteAddressBuffer>(frame.rayBuffer);
    rays.Store<float4>((slot * frame.rayCount + ray) * 16, result);
}
