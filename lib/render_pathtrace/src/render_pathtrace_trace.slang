// The path tracer's pass: a dispatch that traces paths through each pixel of a view and adds their radiance to the
// view's accumulation. It shades every surface with the scene's materials through their shading models' scattering
// (IRenderSurface, pr/render_surface.slang), so a difference from a rasterizer is the rasterizer's approximation.
//
// The integrator is unidirectional path tracing with next-event estimation, whose light sample and scattering sample
// are combined by multiple importance sampling with the power heuristic (Veach, "Robust Monte Carlo Methods for Light
// Transport Simulation", 1997, chapter 9). A sample of next-event estimation chooses one of the light set's lights or
// the environment, with equal probability:
//
// - A punctual light is sampled at its position, a directional light over the cone of its angular size, and neither
//   is met by a ray, so neither takes part in the weighting.
// - A rectangle and a disk are sampled evenly over their area, a cylinder over its side, and a sphere over the cone
//   that it fills. A ray that a surface's scattering chose meets each of them, from the side that it emits toward,
//   and the weighting takes the density with which the light's sampling chooses that direction. A light hides
//   nothing: a ray passes the back of a light, and a shadow ray every light.
// - The environment is sampled by its distribution (pr/render_environment.slang), and a ray that meets nothing meets
//   it. A camera's ray shows the sun's disc. A scattered ray does not, since the directional light carries the sun.
// - The triangles that emit are sampled by their power, and a point evenly over a triangle's area ("Emitters" below). A
//   ray that a surface's scattering chose meets them as it meets any surface, and the weighting takes the density with
//   which the emitters' sampling chooses that direction. An emissive triangle that the sampling never chooses is met by
//   rays alone, and its light is not weighted.
//
// The frame's estimator may instead gather the light of a source that is both sampled and met by the light samples
// alone or by the rays alone (PrRenderPathtraceEstimator), which converge to the same image and serve to test the
// weights. Every weight comes from pathtraceSampleWeight and pathtraceRayWeight.
//
// A shadow ray passes a surface that transmits specularly, which a glass is, colored by the part that the surface
// passes straight through it (IRenderSurface::scatterThrough), and absorbed by the medium between the faces of a
// volume. So glass tints the light that passes it, as a filter that does not bend light: the approximation of the
// caustics of a filter's shadow. The path that the shadow ray stands for is then not counted again: a path that leaves
// a surface without specular transmission, and then only transmits through such surfaces, gathers no light from a
// source that next-event estimation samples. A shadow ray from a surface that transmits specularly is stopped by every
// surface, so a light seen through glass from the camera is the refracted image of it.
//
// A path ends after the most bounces that the frame gives, or by Russian roulette after the bounces that the frame lets
// pass, by the largest channel of its throughput. A sample's light past the camera's ray may be clamped to a luminance,
// which the frame does not do by default, as clamping biases.
//
// The numbers of each sample are a Sobol' sequence, scrambled by Owen's nested scrambling for each pixel and each four
// dimensions, after Burley, "Practical Hash-based Owen Scrambling" (JCGT 2020): the sample's index is shuffled, the
// first four dimensions of the sequence are taken at it, and each is scrambled, by the hash of Laine and Karras
// ("Stratified Sampling for Stochastic Transparency", 2011). A pixel's sequence depends on the frame's seed and the
// sample's index alone, so a render is the same each time.
//
// The texture footprint of a camera's ray is its ray differentials (Igehy, "Tracing Ray Differentials", 1999), and of a
// later ray a ray cone (Akenine-Moller et al., "Texture Level of Detail Strategies for Real-Time Ray Tracing", Ray
// Tracing Gems, 2019): its width at the surface it leaves, which widens by the pixel's angle, without the surfaces'
// curvature.
//
// The camera's pixel filter is a tent of one pixel's radius, sampled by its own distribution (Ernst et al., "Filter
// Importance Sampling", 2006), and a lens of a radius gives a depth of field by the thin-lens model.
//
// pr_render_pass_shaders compiles it with a shader set, for a device with bindless that traces the scene in buffers,
// and with RAYS for one with ray queries (render_pathtrace_shaders.cmake).

#include "pr/render_light_sample.slang"
#include "pr/render_mesh.slang"
#include "pr/render_rays.slang"

#include "render_pathtrace_uniforms.h"

PR_GPU_UNIFORMS(RenderPathtraceUniforms, frame);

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
uint4 pathtraceWords() {
    return uint4(0, frame.rays.scene.instances, frame.rays.scene.draws, frame.rays.scene.parts);
}

// ---------------------------------------------------------------------------------------------------------------------
// Numbers

// The four dimensions of a sample that each use takes: the camera's, and for each bounce, the light's and the
// scattering's, after them.
static const uint kPathtraceCameraDimensions = 0;
static const uint kPathtraceBounceDimensions = 1;

// Returns the seed of four dimensions of a pixel's sequence (renderNumbers).
uint pathtraceSeed(uint pixel, uint group) {
    return renderHash(pixel ^ renderHash(group * 0x9e3779b9u + frame.seed));
}

// Returns a number from 0 to 1 that is not part of the sequence, for a decision that needs no stratification.
float pathtraceRandom(uint pixel, uint index, uint use) {
    return float(renderHash(pathtraceSeed(pixel, use) ^ renderHash(index)) >> 8) / 16777216.0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Lights

// A sample of a light for a point (RenderLightSample), with the probability of choosing the light in its `light` and
// its `pdf`. A sample of an emitter names the triangle that it reached, which its shadow ray does not count as a
// blocker.
struct PathtraceLightSample {
    float3 toLight;
    float distance;
    float3 light;
    float pdf;
    bool valid;
    uint targetDraw;            // kPathtraceNoTarget for a sample of a light or the environment
    uint targetTriangle;
};

// The target of a sample that reached no triangle.
static const uint kPathtraceNoTarget = 0xffffffffu;

// Returns the sample of the tracer for a sample of a light or the environment.
PathtraceLightSample pathtraceLightSampleOf(RenderLightSample light) {
    PathtraceLightSample sample;
    sample.toLight = light.toLight;
    sample.distance = light.distance;
    sample.light = light.light;
    sample.pdf = light.pdf;
    sample.valid = light.valid;
    sample.targetDraw = kPathtraceNoTarget;
    sample.targetTriangle = kPathtraceNoTarget;
    return sample;
}

// Returns a sample of one light for a point at `position`, for three numbers from 0 to 1, by the light's sampling
// (renderLightSample). `chosen` is the probability with which the light was chosen.
PathtraceLightSample pathtraceSampleLight(PrRenderLightRecord light, float3 position, float3 u, float chosen) {
    PathtraceLightSample sample = pathtraceLightSampleOf(renderLightSample(light, position, u));
    sample.light /= chosen;
    sample.pdf *= chosen;
    return sample;
}

// Returns the number of choices of next-event estimation: each light of the set, the environment if it has a
// distribution, and the emitters if there are any.
uint pathtraceLightChoices() {
    return frame.lightCount + (renderEnvironmentSamples(frame.environment) ? 1 : 0) +
        (pathtraceEmitterCount() != 0 ? 1 : 0);
}

// Returns the probability with which next-event estimation takes each of its choices.
float pathtraceLightChoice() {
    uint count = pathtraceLightChoices();
    return count != 0 ? 1.0 / float(count) : 0;
}

// Returns a sample of next-event estimation for a point at `position`, for four numbers from 0 to 1, the first of which
// chooses the light. The choices are the light set's lights, then the environment, then the emitters.
PathtraceLightSample pathtraceSampleLights(float3 position, float4 u) {
    uint lights = frame.lightCount;
    bool environment = renderEnvironmentSamples(frame.environment);
    uint count = pathtraceLightChoices();
    if (count == 0)
        return pathtraceLightSampleOf(renderLightNoSample());
    float chosen = 1.0 / float(count);
    uint index = min(uint(u.x * float(count)), count - 1);
    if (index < lights)
        return pathtraceSampleLight(renderLightLoad(frame.lights, index), position, u.yzw, chosen);
    if (index == lights + (environment ? 1 : 0))
        return pathtraceSampleEmitters(position, u.yzw);
    PathtraceLightSample sample = pathtraceLightSampleOf(renderLightNoSample());
    float pdf;
    sample.toLight = renderEnvironmentSampleDirection(frame.environment, u.yzw, pdf);
    sample.distance = 3.0e38;
    sample.pdf = pdf * chosen;
    if (sample.pdf > 0) {
        sample.light = renderEnvironmentRadiance(frame.environment, sample.toLight, 0) / sample.pdf;
        sample.valid = true;
    }
    return sample;
}

// What a ray meets of the light set's lights of an area: the nearest light, the distance to it, its radiance toward the
// ray, and the density with which next-event estimation chooses the ray's direction toward it.
struct PathtraceLightHit {
    bool hits;
    float t;
    float3 radiance;
    float pdf;
};

// Returns the light of an area that a ray meets first, nearer than `tMax`.
PathtraceLightHit pathtraceLightHit(float3 origin, float3 direction, float tMax) {
    PathtraceLightHit hit;
    hit.hits = false;
    hit.t = tMax;
    hit.radiance = float3(0, 0, 0);
    hit.pdf = 0;
    float chosen = pathtraceLightChoice();
    for (uint i = 0; i < frame.lightCount; ++i) {
        PrRenderLightRecord light = renderLightLoad(frame.lights, i);
        if (uint(light.direction.w) < kPrRenderLightSphere)
            continue;
        float pdf;
        float t = renderLightDistance(light, origin, direction, hit.t, pdf);
        if (t < hit.t) {
            hit.hits = true;
            hit.t = t;
            hit.radiance = light.color.rgb;
            hit.pdf = pdf * chosen;
        }
    }
    return hit;
}

// ---------------------------------------------------------------------------------------------------------------------
// Emitters

// The emitters are the triangles of the ray scene's draws that emit, which next-event estimation samples as it samples
// a light. A triangle is chosen in proportion to its power, and a point evenly over its area. The power is the
// triangle's area times the luminance that its material emits at its centroid toward each side, through a ray footprint
// as large as the triangle, so that a texture is read at the level whose texel covers the triangle: the mean of the
// texture over it, approximately. The power only steers the choice. The light of a sample, and its density, are the
// material's emission at the point and the triangle's area there, as a ray that met the point would find them, so an
// estimate is unbiased whatever the powers are. A triangle whose power is zero is never chosen, and a ray that meets it
// counts its light with a weight of one.
//
// The tracer computes the powers and the list in passes of their own (pathtraceEmitterPowers to pathtraceEmitterList)
// when the renderer's revision or the scene changes, from the triangles where the draws hold them then: the deformed
// vertices of an instance that deforms.
//
// The buffers, each by its storage handle in the frame's uniforms:
//
//     emitterFirsts   by draw, the index of the draw's first triangle among the scene's, and after the last draw the
//                     number of triangles
//     emitterPowers   by triangle, its power, a float
//     emitterBlocks   by block of kPathtraceEmitterBlock triangles, the sum of its powers and its emitters, and
//                     after the scan the sums of the blocks before it
//     emitters        the sum of every power, a float, and the number of emitters, in 16 bytes; then by emitter, its
//                     triangle and the sum of the powers of the emitters up to it and with it, a float

// The triangles of a block of the powers' sums.
static const uint kPathtraceEmitterBlock = 256;

// The threads of a row of a dispatch over the triangles, whose groups of 64 threads would exceed a dimension's limit in
// one row.
static const uint kPathtraceEmitterRow = 65536;

RWByteAddressBuffer pathtraceEmitterBuffer(uint handle) {
    return prGpuGet<RWByteAddressBuffer>(handle);
}

// Returns the number of emitters, or zero if the frame samples none.
uint pathtraceEmitterCount() {
    if (frame.emitters == 0)
        return 0;
    return pathtraceEmitterBuffer(frame.emitters).Load(4);
}

// Returns the index among the scene's triangles of the first triangle of the draw `draw`.
uint pathtraceEmitterFirst(uint draw) {
    return pathtraceEmitterBuffer(frame.emitterFirsts).Load(draw * 4);
}

// Returns the draw that holds a triangle by its index among the scene's: the last draw whose first triangle is at or
// before it.
uint pathtraceEmitterDraw(uint triangle) {
    uint low = 0;
    uint high = frame.drawCount;
    while (high - low > 1) {
        uint middle = (low + high) / 2;
        if (pathtraceEmitterFirst(middle) <= triangle)
            low = middle;
        else
            high = middle;
    }
    return low;
}

// The corners of a triangle of a draw, in the world, and whether its draw's instance reverses its winding.
struct PathtraceEmitterTriangle {
    float3 position[3];
    bool mirrored;
    uint flags;                 // the draw's
    uint visibility;            // the instance's
};

PathtraceEmitterTriangle pathtraceEmitterTriangle(uint draw, uint triangle) {
    uint4 words = pathtraceWords();
    PrRenderSceneRecord scene = renderMeshRecords(words.y, words.z, words.w);
    PrRenderDrawRecord record = renderDraw(scene, draw);
    PrRenderInstanceRecord instance = renderInstance(scene, record.instance);
    RenderMeshTriangle corners = renderMeshTriangle(instance, renderPart(scene, record.part), triangle);
    PathtraceEmitterTriangle out;
    out.position = corners.position;
    out.mirrored = (record.flags & kPrRenderDrawMirrored) != 0;
    out.flags = record.flags;
    out.visibility = instance.visibility;
    return out;
}

// What a ray finds of a surface's emission: the radiance toward the eye, and the surface's coverage there.
struct PathtraceEmit {
    float3 radiance;
    float alpha;
    float alphaCutoff;
};

// The work of finding a surface's emission toward `toEye`.
struct PathtraceEmitVisitor : IRenderSurfaceVisitor {
    typedef PathtraceEmit Result;

    float3 toEye;

    PathtraceEmit visit<S : IRenderSurface>(S surface, RenderSurfaceInputs inputs, float emission) {
        PathtraceEmit result;
        S.Context context = surface.prepare(toEye);
        result.radiance = surface.emittedRadiance(context, toEye) * emission;
        result.alpha = surface.alpha;
        result.alphaCutoff = renderMaterial(inputs.material).alphaCutoff;
        return result;
    }
}

PathtraceEmit pathtraceEmitOf<T : IRenderTriangles>(uint4 words, uint draw, uint triangle, RenderRayPoint point,
    PathtraceEmitVisitor visitor) {
    T.Corners corners;
    RenderSurfaceInputs inputs = T.rayInputs(words, draw, triangle, point, corners);
    return T.visit(renderMaterial(inputs.material), inputs, corners, visitor);
}

// Returns the radiance that a ray from `origin` along the unit `direction` finds where it meets a triangle at the
// weights `barycentrics` of its second and third corners, as the ray's surface would show it: zero where a masked
// material cuts the surface away, and a blended material's radiance times its coverage, which is the chance that a ray
// stops there. `footprint` scales the ray's differentials to the triangle's edges.
float3 pathtraceEmitterRadiance(uint draw, uint triangle, PathtraceEmitterTriangle corners, float2 barycentrics,
    float3 origin, float3 direction, float footprint) {
    float3 across = cross(corners.position[1] - corners.position[0], corners.position[2] - corners.position[0]);
    RenderRayPoint point;
    point.barycentrics = barycentrics;
    // A ray meets the front face from the side away from which the corners run counterclockwise in the mesh.
    point.isFront = (dot(direction, across) < 0) != corners.mirrored;
    point.origin = origin;
    point.direction = direction;
    point.originDx = (corners.position[1] - corners.position[0]) * footprint;
    point.originDy = (corners.position[2] - corners.position[0]) * footprint;
    point.directionDx = float3(0, 0, 0);
    point.directionDy = float3(0, 0, 0);
    PathtraceEmitVisitor visitor = {-direction};
    PathtraceEmit emit = pathtraceEmitContent(0, pathtraceWords(), draw, triangle, point, visitor);
    if ((corners.flags & kPrRenderDrawMask) != 0 && emit.alpha < emit.alphaCutoff)
        return float3(0, 0, 0);
    if ((corners.flags & kPrRenderDrawBlend) != 0)
        return emit.radiance * saturate(emit.alpha);
    return emit.radiance;
}

// Returns the power of a triangle: its area times the luminance that it emits toward each side at its centroid.
float pathtraceEmitterPower(uint draw, uint triangle) {
    PathtraceEmitterTriangle corners = pathtraceEmitterTriangle(draw, triangle);
    float3 across = cross(corners.position[1] - corners.position[0], corners.position[2] - corners.position[0]);
    float length2 = dot(across, across);
    if (!(length2 > 0))
        return 0;
    float3 normal = across * rsqrt(length2);
    float3 centroid = (corners.position[0] + corners.position[1] + corners.position[2]) / 3;
    float2 middle = float2(1.0 / 3, 1.0 / 3);
    float luminance = 0;
    for (uint side = 0; side < 2; ++side) {
        float3 direction = side == 0 ? -normal : normal;
        float3 origin = centroid - direction;
        luminance += pathtraceLuminance(pathtraceEmitterRadiance(draw, triangle, corners, middle, origin, direction, 1));
    }
    float power = luminance * 0.5 * sqrt(length2);
    return power > 0 && power < 3.0e38 ? power : 0;
}

// Returns the index of the emitter whose share of the sum of the powers holds `target`, among `count`: the first whose
// running sum exceeds it.
uint pathtraceEmitterFind(float target, uint count) {
    RWByteAddressBuffer emitters = pathtraceEmitterBuffer(frame.emitters);
    uint low = 0;
    uint high = count - 1;
    while (low < high) {
        uint middle = (low + high) / 2;
        if (asfloat(emitters.Load(16 + middle * 8 + 4)) > target)
            high = middle;
        else
            low = middle + 1;
    }
    return low;
}

// Returns the probability with which next-event estimation's choice among the emitters takes the triangle `triangle` of
// the draw `draw`.
float pathtraceEmitterChance(uint draw, uint triangle) {
    float total = asfloat(pathtraceEmitterBuffer(frame.emitters).Load(0));
    float power = asfloat(pathtraceEmitterBuffer(frame.emitterPowers).Load((pathtraceEmitterFirst(draw) + triangle) * 4));
    return total > 0 ? power / total : 0;
}

// Returns the area of a triangle.
float pathtraceEmitterArea(PathtraceEmitterTriangle corners) {
    return 0.5 * length(cross(corners.position[1] - corners.position[0], corners.position[2] - corners.position[0]));
}

// Returns the density per unit solid angle with which next-event estimation chooses the direction from a point toward a
// point of the triangle `triangle` of the draw `draw`, whose corners are `corners`, at `distance` along the unit
// `direction`. A light sample and a ray that meets the triangle both take their density from here, so that their
// weights sum to 1.
float pathtraceEmitterTrianglePdf(uint draw, uint triangle, PathtraceEmitterTriangle corners, float3 direction,
    float distance) {
    float chance = pathtraceEmitterChance(draw, triangle);
    if (!(chance > 0))
        return 0;
    float3 across = cross(corners.position[1] - corners.position[0], corners.position[2] - corners.position[0]);
    float cosine = abs(dot(direction, normalize(across)));
    return renderLightAreaPdf(pathtraceEmitterArea(corners), distance, cosine) * chance * pathtraceLightChoice();
}

// Returns the density per unit solid angle with which next-event estimation chooses the direction from `origin` toward
// a point of the triangle `triangle` of the draw `draw`, at `distance` along the unit `direction`.
float pathtraceEmitterPdf(uint draw, uint triangle, float3 direction, float distance) {
    if (pathtraceEmitterCount() == 0)
        return 0;
    return pathtraceEmitterTrianglePdf(draw, triangle, pathtraceEmitterTriangle(draw, triangle), direction, distance);
}

// Returns a sample of the emitters for a point at `position`, for three numbers from 0 to 1.
PathtraceLightSample pathtraceSampleEmitters(float3 position, float3 u) {
    PathtraceLightSample sample = pathtraceLightSampleOf(renderLightNoSample());
    uint count = pathtraceEmitterCount();
    float total = asfloat(pathtraceEmitterBuffer(frame.emitters).Load(0));
    if (count == 0 || !(total > 0))
        return sample;
    RWByteAddressBuffer emitters = pathtraceEmitterBuffer(frame.emitters);
    uint index = pathtraceEmitterFind(u.x * total, count);
    uint flat = emitters.Load(16 + index * 8);
    uint draw = pathtraceEmitterDraw(flat);
    uint triangle = flat - pathtraceEmitterFirst(draw);
    PathtraceEmitterTriangle corners = pathtraceEmitterTriangle(draw, triangle);
    // A ray of the frame's mask never meets an instance that it does not see, so neither does a sample.
    if (((corners.visibility & 0x7fu) & frame.mask) == 0)
        return sample;
    // A point evenly over the triangle: the weights of its second and third corners.
    float root = sqrt(u.y);
    float2 barycentrics = float2(root * (1 - u.z), root * u.z);
    float3 p = corners.position[0] * (1 - barycentrics.x - barycentrics.y) + corners.position[1] * barycentrics.x +
        corners.position[2] * barycentrics.y;
    float3 offset = p - position;
    float distance = length(offset);
    if (!(distance > 0))
        return sample;
    float3 toLight = offset / distance;
    float pdf = pathtraceEmitterTrianglePdf(draw, triangle, corners, toLight, distance);
    if (!(pdf > 0 && pdf < 3.0e38))
        return sample;
    float3 radiance = pathtraceEmitterRadiance(draw, triangle, corners, barycentrics, position, toLight, 0);
    if (all(radiance <= 0))
        return sample;
    sample.toLight = toLight;
    // The shadow ray stops short of the point, so that a surface just behind it does not block it. The ray can still
    // meet the triangle itself short of the point, by the rounding of the point and of the ray's intersection, which is
    // largest where the ray grazes the triangle, so the shadow does not count the triangle as a blocker.
    sample.distance = distance * (1 - 1e-4);
    sample.targetDraw = draw;
    sample.targetTriangle = triangle;
    sample.pdf = pdf;
    sample.light = radiance / pdf;
    sample.valid = true;
    return sample;
}

// Returns the index among the scene's triangles of the thread `id` of a dispatch over them.
uint pathtraceEmitterThread(uint3 id) {
    return id.y * kPathtraceEmitterRow + id.x;
}

// Writes the power of each triangle.
[shader("compute")]
[numthreads(64, 1, 1)]
void pathtraceEmitterPowers(uint3 id : SV_DispatchThreadID) {
    uint flat = pathtraceEmitterThread(id);
    if (flat >= frame.triangleCount)
        return;
    uint draw = pathtraceEmitterDraw(flat);
    float power = pathtraceEmitterPower(draw, flat - pathtraceEmitterFirst(draw));
    pathtraceEmitterBuffer(frame.emitterPowers).Store(flat * 4, asuint(power));
}

// Writes the sum of the powers of each block of triangles, and the number of its emitters.
[shader("compute")]
[numthreads(64, 1, 1)]
void pathtraceEmitterBlocks(uint3 id : SV_DispatchThreadID) {
    uint block = pathtraceEmitterThread(id);
    uint first = block * kPathtraceEmitterBlock;
    if (first >= frame.triangleCount)
        return;
    RWByteAddressBuffer powers = pathtraceEmitterBuffer(frame.emitterPowers);
    uint end = min(first + kPathtraceEmitterBlock, frame.triangleCount);
    float sum = 0;
    uint count = 0;
    for (uint i = first; i < end; ++i) {
        float power = asfloat(powers.Load(i * 4));
        sum += power;
        count += power > 0 ? 1 : 0;
    }
    pathtraceEmitterBuffer(frame.emitterBlocks).Store2(block * 8, uint2(asuint(sum), count));
}

// Replaces each block's sums by the sums of the blocks before it, and writes the sum of every power and the number of
// emitters. One thread scans every block, of which there are a 256th as many as triangles.
[shader("compute")]
[numthreads(1, 1, 1)]
void pathtraceEmitterScan(uint3 id : SV_DispatchThreadID) {
    RWByteAddressBuffer blocks = pathtraceEmitterBuffer(frame.emitterBlocks);
    uint blockCount = (frame.triangleCount + kPathtraceEmitterBlock - 1) / kPathtraceEmitterBlock;
    float sum = 0;
    uint count = 0;
    for (uint block = 0; block < blockCount; ++block) {
        uint2 words = blocks.Load2(block * 8);
        blocks.Store2(block * 8, uint2(asuint(sum), count));
        sum += asfloat(words.x);
        count += words.y;
    }
    pathtraceEmitterBuffer(frame.emitters).Store4(0, uint4(asuint(sum), count, 0, 0));
}

// Writes each block's emitters to the list, with the running sums of their powers.
[shader("compute")]
[numthreads(64, 1, 1)]
void pathtraceEmitterList(uint3 id : SV_DispatchThreadID) {
    uint block = pathtraceEmitterThread(id);
    uint first = block * kPathtraceEmitterBlock;
    if (first >= frame.triangleCount)
        return;
    RWByteAddressBuffer powers = pathtraceEmitterBuffer(frame.emitterPowers);
    RWByteAddressBuffer emitters = pathtraceEmitterBuffer(frame.emitters);
    uint2 before = pathtraceEmitterBuffer(frame.emitterBlocks).Load2(block * 8);
    float sum = asfloat(before.x);
    uint index = before.y;
    uint end = min(first + kPathtraceEmitterBlock, frame.triangleCount);
    for (uint i = first; i < end; ++i) {
        float power = asfloat(powers.Load(i * 4));
        if (!(power > 0))
            continue;
        sum += power;
        emitters.Store2(16 + index * 8, uint2(i, asuint(sum)));
        ++index;
    }
}

// Returns the power heuristic's weight of a technique of density `a` beside one of density `b`.
float pathtracePower(float a, float b) {
    float a2 = a * a;
    float b2 = b * b;
    return a2 + b2 > 0 ? a2 / (a2 + b2) : 0;
}

// The weights of the two strategies for a source that a light sample and a scattered ray both reach. For one path, the
// light sample's weight is pathtraceSampleWeight with the density `lightPdf` with which next-event estimation chose it
// and the density `scatterPdf` with which the surface's scattering would have, and the ray's weight is
// pathtraceRayWeight with the same two densities. The frame's estimator decides them (PrRenderPathtraceEstimator), and
// in each the two weights sum to 1. A light sample whose shadow ray passed glass stands for the paths through the glass
// (`passed`), which the ray's path counts as caustic.

// Returns the weight of a light sample. A sample of a light that no ray meets has a density of zero and a weight of 1.
float pathtraceSampleWeight(float lightPdf, float scatterPdf, bool passed) {
    if (!(lightPdf > 0))
        return 1;
    if (frame.estimator == kRenderPathtraceRays)
        return 0;
    if (passed || frame.estimator == kRenderPathtraceSamples)
        return 1;
    return pathtracePower(lightPdf, scatterPdf);
}

// Returns the weight of a scattered ray that meets a source. `sampled` is true if the surface that the ray left took a
// light sample, and `lightPdf` is zero for a source that next-event estimation never chooses.
float pathtraceRayWeight(float scatterPdf, float lightPdf, bool sampled, bool caustic) {
    if (!(lightPdf > 0) || frame.estimator == kRenderPathtraceRays)
        return 1;
    if (caustic)
        return 0;
    if (!sampled)
        return 1;
    if (frame.estimator == kRenderPathtraceSamples)
        return 0;
    return pathtracePower(scatterPdf, lightPdf);
}

// ---------------------------------------------------------------------------------------------------------------------
// Surfaces

// What the tracer learns at a point of a surface: its coverage, its emission toward the eye, its scattering toward the
// light that next-event estimation chose and the density of that direction, and the direction that its scattering chose
// with its weight and density.
struct PathtraceHit {
    float alpha;
    float3 emitted;
    float3 lightValue;
    float lightPdf;
    float3 direction;           // zero if the scattering chose none
    float3 weight;              // the scattering's value over its density
    float pdf;
    float3 through;             // what the surface passes straight through (scatterThrough)
    RenderScatterMedium medium;
    bool inside;                // the eye's ray travels in the volume that the surface bounds
    float3 position;
    float3 geometricNormal;     // the unit normal of the triangle, toward the eye
};

// The tracer's work at a surface, for the eye along `toEye`.
struct PathtraceHitVisitor : IRenderSurfaceVisitor {
    typedef PathtraceHit Result;

    float3 toEye;
    bool front;                 // the ray meets the triangle's front face
    float3 toLight;             // the direction of next-event estimation's sample, if `lit`
    bool lit;
    float3 random;              // the scattering's numbers

    PathtraceHit visit<S : IRenderSurface>(S surface, RenderSurfaceInputs inputs, float emission) {
        PathtraceHit hit;
        S.Context context = surface.prepare(toEye);
        hit.medium = surface.scatterMedium(context);
        hit.inside = !front && hit.medium.bounds;
        hit.alpha = surface.alpha;
        hit.emitted = surface.emittedRadiance(context, toEye) * emission;
        hit.lightValue = float3(0, 0, 0);
        hit.lightPdf = 0;
        if (lit) {
            hit.lightValue = surface.scatterValue(context, toEye, toLight, hit.inside);
            hit.lightPdf = surface.scatterPdf(context, toEye, toLight, hit.inside);
        }
        hit.direction = surface.scatterDirection(context, toEye, random, hit.inside);
        hit.weight = float3(0, 0, 0);
        hit.pdf = 0;
        float length2 = dot(hit.direction, hit.direction);
        if (length2 > 0) {
            hit.direction *= rsqrt(length2);
            hit.pdf = surface.scatterPdf(context, toEye, hit.direction, hit.inside);
            if (hit.pdf > 0)
                hit.weight = surface.scatterValue(context, toEye, hit.direction, hit.inside) / hit.pdf;
        }
        hit.through = surface.scatterThrough(context, toEye, hit.inside);
        hit.position = inputs.position;
        hit.geometricNormal = inputs.geometricNormal;
        return hit;
    }
}

// What a shadow ray learns at a surface that it meets: its coverage, what it passes straight through, and its volume.
struct PathtraceThrough {
    float alpha;
    float3 through;
    RenderScatterMedium medium;
    float3 position;
    float3 geometricNormal;
};

// The work of a shadow ray at a surface, for the ray's reverse along `toEye`.
struct PathtraceThroughVisitor : IRenderSurfaceVisitor {
    typedef PathtraceThrough Result;

    float3 toEye;
    bool front;

    PathtraceThrough visit<S : IRenderSurface>(S surface, RenderSurfaceInputs inputs, float emission) {
        PathtraceThrough result;
        S.Context context = surface.prepare(toEye);
        result.medium = surface.scatterMedium(context);
        result.alpha = surface.alpha;
        result.through = surface.scatterThrough(context, toEye, !front && result.medium.bounds);
        result.position = inputs.position;
        result.geometricNormal = inputs.geometricNormal;
        return result;
    }
}

// Decides a candidate by the material of its draw: a masked material's alpha at the candidate against its cutoff, as a
// pass that draws the material tests it. A blended material is met, and its coverage decides at the surface.
struct PathtraceMaskFilter : IPrGpuRayFilter {
    float3 origin;
    float3 direction;

    bool accepts(PrGpuRayHit candidate) {
        uint draw = renderRayDraw(frame.rays, candidate);
        PrRenderDrawRecord record = renderDraw(frame.rays.scene, draw);
        if ((record.flags & kPrRenderDrawMask) == 0)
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
        RenderSurfaceInputs inputs = RenderTriangles0.rayInputs(pathtraceWords(), draw, candidate.primitive, point,
            corners);
        PrRenderMaterialRecord material = renderMaterial(inputs.material);
        return RenderTriangles0.alpha(material, inputs, corners) >= material.alphaCutoff;
    }
}

// The least cosine of the eye to a surface's interpolated normal, where the triangle faces the eye.
static const float kPathtraceLeastCosine = 0.01;

// Returns the unit normal that a surface whose triangle faces the eye is shaded with: the interpolated `normal`, turned
// toward the eye until their cosine is kPathtraceLeastCosine if it is less. At a coarse mesh's silhouette the
// interpolated normal can face away from an eye that the triangle faces. A model's scattering is defined for an eye
// above its surface: below it, the specular lobe's sampling chooses directions whose stated density is zero, and a
// sample's weight is unbounded. A triangle that faces away from the eye, as the back face of a volume does, keeps its
// normal.
float3 pathtraceShadingNormal(float3 normal, float3 geometricNormal, float3 toEye) {
    float cosine = dot(normal, toEye);
    if (cosine >= kPathtraceLeastCosine || dot(geometricNormal, toEye) <= 0)
        return normal;
    return normalize(normal + toEye * (kPathtraceLeastCosine - cosine));
}

// Returns what a kind of geometry's surface gives the tracer where a ray meets the triangle `triangle` of the draw
// `draw`.
PathtraceHit pathtraceHitOf<T : IRenderTriangles>(uint4 words, uint draw, uint triangle, RenderRayPoint point,
    PathtraceHitVisitor visitor) {
    T.Corners corners;
    RenderSurfaceInputs inputs = T.rayInputs(words, draw, triangle, point, corners);
    inputs.normal = pathtraceShadingNormal(inputs.normal, inputs.geometricNormal, -point.direction);
    return T.visit(renderMaterial(inputs.material), inputs, corners, visitor);
}

PathtraceThrough pathtraceThroughOf<T : IRenderTriangles>(uint4 words, uint draw, uint triangle, RenderRayPoint point,
    PathtraceThroughVisitor visitor) {
    T.Corners corners;
    RenderSurfaceInputs inputs = T.rayInputs(words, draw, triangle, point, corners);
    return T.visit(renderMaterial(inputs.material), inputs, corners, visitor);
}

// Returns the point of a hit of a ray without differentials, which a shadow ray's surfaces need no more of.
RenderRayPoint pathtracePoint(PrGpuRayHit hit, float3 origin, float3 direction) {
    RenderRayPoint point;
    point.barycentrics = hit.barycentrics;
    point.isFront = hit.front;
    point.origin = origin;
    point.direction = direction;
    point.originDx = float3(0, 0, 0);
    point.originDy = float3(0, 0, 0);
    point.directionDx = float3(0, 0, 0);
    point.directionDy = float3(0, 0, 0);
    return point;
}

// The most surfaces that a shadow ray passes.
static const uint kPathtraceShadowSurfaces = 8;

// Returns the part of the light of `sample` that reaches a point from `origin`, past the surfaces between. A surface
// that covers part of the point passes the rest. With `passes`, a surface that transmits specularly passes what
// scatterThrough gives, and the volume between a front face and a back face absorbs. Writes whether a surface was
// passed.
float3 pathtraceShadow(float3 origin, PathtraceLightSample sample, bool passes, out bool passed) {
    passed = false;
    float3 direction = sample.toLight;
    float distance = sample.distance;
    float3 through = float3(1, 1, 1);
    float3 from = origin;
    float remaining = distance;
    for (uint i = 0; i <= kPathtraceShadowSurfaces; ++i) {
        PrGpuRay ray = {from, 0, direction, remaining};
        PathtraceMaskFilter filter = {from, direction};
        PrGpuRayHit hit = renderRayScene(frame.rays).nearestHit(ray, kRenderRayCasters, 0, filter);
        if (!hit.hits())
            return through;
        uint draw = renderRayDraw(frame.rays, hit);
        // The nearest surface is the triangle that the light comes from, so nothing blocks the light.
        if (draw == sample.targetDraw && hit.primitive == sample.targetTriangle)
            return through;
        if (i == kPathtraceShadowSurfaces)
            return float3(0, 0, 0);
        PrRenderDrawRecord record = renderDraw(frame.rays.scene, draw);
        PathtraceThroughVisitor visitor = {-direction, hit.front};
        PathtraceThrough surface = pathtraceThroughContent(0, pathtraceWords(), draw, hit.primitive,
            pathtracePoint(hit, from, direction), visitor);
        float coverage = (record.flags & kPrRenderDrawBlend) != 0 ? saturate(surface.alpha) : 1.0;
        float3 passing = passes ? surface.through : float3(0, 0, 0);
        float3 part = (1 - coverage) + coverage * passing;
        if (all(part <= 0))
            return float3(0, 0, 0);
        // A back face that bounds a volume ends a path inside it, which the volume absorbed along.
        if (passes && surface.medium.bounds && !hit.front)
            through *= exp(-surface.medium.absorption * hit.t);
        through *= part;
        passed = true;
        from = renderRayOffset(surface.position, -surface.geometricNormal);
        remaining = max(distance - length(from - origin), 0);
    }
    return through;
}

// ---------------------------------------------------------------------------------------------------------------------
// Paths

// Returns the luminance of a color in linear sRGB.
float pathtraceLuminance(float3 color) {
    return dot(color, float3(0.2126, 0.7152, 0.0722));
}

// Returns the light that a sample past the camera's ray adds, clamped to the frame's luminance if it gives one.
float3 pathtraceClamped(float3 light, uint bounce) {
    if (frame.clamp <= 0 || bounce == 0)
        return light;
    float luminance = pathtraceLuminance(light);
    return luminance > frame.clamp ? light * (frame.clamp / luminance) : light;
}

// Returns a point of a tent of one pixel's radius about zero, for a number from 0 to 1, by the inverse of its
// distribution.
float pathtraceTent(float u) {
    float x = u * 2;
    return x < 1 ? sqrt(x) - 1 : 1 - sqrt(2 - x);
}

// Returns the radiance of one sample of a pixel: a path from the camera through a point of the pixel.
float3 pathtraceRadiance(uint2 pixel, uint index) {
    uint pixelIndex = pixel.y * frame.width + pixel.x;
    float4 cameraNumbers = renderNumbers(index, pathtraceSeed(pixelIndex, kPathtraceCameraDimensions));
    float2 at = float2(pixel) + 0.5 + float2(pathtraceTent(cameraNumbers.x), pathtraceTent(cameraNumbers.y));
    RenderRayPoint point = renderRayCameraPoint(frame.camera, at);
    float scale = rsqrt(dot(point.direction, point.direction));
    float3 origin = point.origin;
    float3 direction = point.direction * scale;
    point.direction = direction;
    point.directionDx *= scale;
    point.directionDy *= scale;
    if (frame.lensRadius > 0) {
        // The thin lens: every ray through the pixel meets the plane of focus where the pinhole's ray does.
        float3 x = float3(frame.camera.backgroundRay[0].x, frame.camera.backgroundRay[1].x,
            frame.camera.backgroundRay[2].x);
        float3 y = float3(frame.camera.backgroundRay[0].y, frame.camera.backgroundRay[1].y,
            frame.camera.backgroundRay[2].y);
        float3 ahead = normalize(float3(frame.camera.backgroundRay[0].z, frame.camera.backgroundRay[1].z,
            frame.camera.backgroundRay[2].z));
        float3 focus = origin + direction * (frame.focusDistance / max(dot(direction, ahead), 1e-6));
        float2 lens = renderSampleDisc(cameraNumbers.zw) * frame.lensRadius;
        origin += normalize(x) * lens.x + normalize(y) * lens.y;
        direction = normalize(focus - origin);
        point.origin = origin;
        point.direction = direction;
    }

    float3 radiance = float3(0, 0, 0);
    float3 throughput = float3(1, 1, 1);
    // The width of the ray's cone at its origin and its spread, past the camera's ray.
    float coneWidth = 0;
    float coneSpread = frame.camera.pixelSpread;
    // What the last surface did: whether it sampled a light, and with what density its scattering chose the ray.
    bool lastLit = false;
    float lastPdf = 0;
    float3 lastVertex = origin;
    // The path left a surface whose shadow rays pass glass, and has since only transmitted through such surfaces.
    bool caustic = false;
    bool lastOpaque = false;
    float3 absorption = float3(0, 0, 0);
    uint bounce = 0;
    for (uint step = 0; step < 4 * frame.maxBounces + 4; ++step) {
        PrGpuRay ray = {origin, 0, direction, 3.0e38};
        PathtraceMaskFilter filter = {origin, direction};
        PrGpuRayHit hit = renderRayScene(frame.rays).nearestHit(ray, frame.mask, 0, filter);
        float tHit = hit.hits() ? hit.t : 3.0e38;
        PathtraceLightHit light = pathtraceLightHit(origin, direction, tHit);
        float segment = light.hits ? light.t : tHit;
        if (any(absorption > 0) && segment < 3.0e38)
            throughput *= exp(-absorption * segment);
        if (light.hits) {
            float weight = pathtraceRayWeight(lastPdf, light.pdf, lastLit, caustic);
            radiance += pathtraceClamped(throughput * light.radiance * weight, bounce);
            break;
        }
        if (!hit.hits()) {
            float3 environment = renderEnvironmentRadiance(frame.environment, direction, 0);
            if (bounce == 0) {
                environment += renderEnvironmentSun(frame.environment,
                    normalize(renderEnvironmentDirection(frame.environment, direction)), frame.camera.pixelSpread);
            }
            float pdf = renderEnvironmentDirectionPdf(frame.environment, direction) * pathtraceLightChoice();
            float weight = pathtraceRayWeight(lastPdf, pdf, lastLit, caustic);
            radiance += pathtraceClamped(throughput * environment * weight, bounce);
            break;
        }

        // The point's footprint: the camera's differentials, or the ray's cone.
        if (bounce != 0) {
            float3 across;
            float3 up;
            renderSampleFrame(direction, across, up);
            point.origin = origin;
            point.direction = direction;
            point.originDx = across * coneWidth;
            point.originDy = up * coneWidth;
            point.directionDx = across * coneSpread;
            point.directionDy = up * coneSpread;
        }
        point.barycentrics = hit.barycentrics;
        point.isFront = hit.front;
        coneWidth += coneSpread * hit.t;

        uint draw = renderRayDraw(frame.rays, hit);
        PrRenderDrawRecord record = renderDraw(frame.rays.scene, draw);
        float3 position = origin + direction * hit.t;
        uint group = kPathtraceBounceDimensions + 2 * bounce;
        float4 lightNumbers = renderNumbers(index, pathtraceSeed(pixelIndex, group));
        float4 scatterNumbers = renderNumbers(index, pathtraceSeed(pixelIndex, group + 1));
        PathtraceLightSample sample = pathtraceLightSampleOf(renderLightNoSample());
        if (bounce < frame.maxBounces)
            sample = pathtraceSampleLights(position, lightNumbers);
        PathtraceHitVisitor visitor;
        visitor.toEye = -direction;
        visitor.front = hit.front;
        visitor.toLight = sample.toLight;
        visitor.lit = sample.valid;
        visitor.random = scatterNumbers.xyz;
        PathtraceHit surface = pathtraceHitContent(0, pathtraceWords(), draw, hit.primitive, point, visitor);

        // A blended surface covers its alpha of the point, and a ray passes the rest.
        if ((record.flags & kPrRenderDrawBlend) != 0 && pathtraceRandom(pixelIndex, index, 1000 + step) >=
                saturate(surface.alpha)) {
            origin = renderRayOffset(surface.position, -surface.geometricNormal);
            continue;
        }
        if (any(surface.emitted > 0)) {
            float weight = 1;
            if (bounce != 0) {
                float pdf = pathtraceEmitterPdf(draw, hit.primitive, direction, length(surface.position - lastVertex));
                weight = pathtraceRayWeight(lastPdf, pdf, lastLit, caustic);
            }
            radiance += pathtraceClamped(throughput * surface.emitted * weight, bounce);
        }
        if (bounce >= frame.maxBounces)
            break;

        // A surface that transmits specularly is glass, whose own shadow rays stop at every surface. Glass that a path
        // reaches after a surface whose shadow rays pass glass estimates no light: those shadow rays stand for it.
        bool glass = any(surface.through > 0);
        bool estimates = !(caustic && glass);
        if (estimates && sample.valid && any(surface.lightValue > 0)) {
            float3 n = surface.geometricNormal;
            float3 side = dot(sample.toLight, n) >= 0 ? n : -n;
            bool passed;
            float3 shadow = pathtraceShadow(renderRayOffset(surface.position, side), sample, !glass, passed);
            if (any(shadow > 0)) {
                float weight = pathtraceSampleWeight(sample.pdf, surface.lightPdf, passed);
                radiance += pathtraceClamped(throughput * surface.lightValue * sample.light * shadow * weight, bounce);
            }
        }

        if (!(surface.pdf > 0) || all(surface.weight <= 0))
            break;
        throughput *= surface.weight;
        bool crossing = dot(surface.direction, surface.geometricNormal) < 0;
        caustic = crossing && glass && (caustic || lastOpaque);
        lastOpaque = !glass;
        lastLit = estimates;
        lastPdf = surface.pdf;
        if (crossing) {
            // Into the volume through its front face, or out through its back face.
            if (surface.medium.bounds)
                absorption = surface.inside ? float3(0, 0, 0) : surface.medium.absorption;
        }
        origin = renderRayOffset(surface.position, crossing ? -surface.geometricNormal : surface.geometricNormal);
        direction = surface.direction;
        lastVertex = surface.position;
        ++bounce;

        // Russian roulette, by the largest channel of the throughput.
        if (bounce > frame.rouletteBounces) {
            float survive = min(max(throughput.r, max(throughput.g, throughput.b)), 0.95);
            if (pathtraceRandom(pixelIndex, index, 2000 + bounce) >= survive)
                break;
            throughput /= survive;
        }
    }
    return radiance;
}

[shader("compute")]
[numthreads(8, 4, 1)]
void pathtraceTrace(uint3 id : SV_DispatchThreadID) {
    if (id.x >= frame.width || id.y >= frame.height)
        return;
    RWByteAddressBuffer accumulation = prGpuGet<RWByteAddressBuffer>(frame.accumulation);
    uint at = (id.y * frame.width + id.x) * 12;
    if (frame.sample == 0) {
        accumulation.Store(at, 0);
        accumulation.Store(at + 4, 0);
        accumulation.Store(at + 8, 0);
    }
    // Each sample is added to the sum in memory. A sum held in a variable across the code of the path lost a channel of
    // whole SIMD groups now and then on Apple's GPUs, though each sample was right (the tests' large view).
    for (uint i = 0; i < frame.samples; ++i) {
        float3 sample = pathtraceRadiance(id.xy, frame.sample + i);
        // A sample that is not a finite number would spoil the pixel's mean for good. The test reads the exponent's
        // bits, which fast math does not fold away as it folds a comparison of a number with itself.
        uint3 exponents = asuint(sample) & 0x7f800000u;
        if (all(exponents != 0x7f800000u)) {
            float3 held = asfloat(uint3(accumulation.Load(at), accumulation.Load(at + 4), accumulation.Load(at + 8)));
            float3 sum = held + sample;
            accumulation.Store(at, asuint(sum.x));
            accumulation.Store(at + 4, asuint(sum.y));
            accumulation.Store(at + 8, asuint(sum.z));
        }
    }
    float3 sum = asfloat(uint3(accumulation.Load(at), accumulation.Load(at + 4), accumulation.Load(at + 8)));
    uint total = frame.sample + frame.samples;
    float3 mean = total != 0 ? sum / float(total) : float3(0, 0, 0);
    prGpuGet<WTexture2D<float4>>(frame.color).Store(id.xy, float4(mean * frame.camera.exposure, 1));
}
