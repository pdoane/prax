// A shader of the path tracer's tests: the scattering of surfaces of the library's two models, sampled and evaluated
// directly. One entry point writes, for each sample, the direction that the scattering chose, its density, the value
// over the density, and the value at a direction chosen evenly over the sphere. The other writes the density at the
// points of a fine grid of the sphere, which the tests sum over each bin of a coarser one.

#include "pr/render_openpbr.slang"

#include "test_render_pathtrace_scatter.h"

PR_GPU_UNIFORMS(TestScatterUniforms, frame);

uint renderFrameMaterials() {
    return 0;
}

uint renderFrameView() {
    return kPrRenderViewCamera;
}

PrRenderCameraRecord renderFrameCamera() {
    PrRenderCameraRecord camera = (PrRenderCameraRecord)0;
    camera.exposure = 1;
    return camera;
}

PrRenderShadowRecord renderFrameShadow() {
    PrRenderShadowRecord shadow = (PrRenderShadowRecord)0;
    shadow.light = kPrRenderNoLight;
    return shadow;
}

uint renderFrameTables() {
    return frame.tables;
}

float renderFrameTime() {
    return 0;
}

// Returns a number from 0 to 1 of three words, by the PCG hash (Jarzynski and Olano, 2020).
float testRandom(uint a, uint b, uint c) {
    uint state = a * 747796405u + b * 2891336453u + c * 277803737u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    word = (word >> 22u) ^ word;
    return float(word >> 8) / 16777216.0;
}

// What one case's surface returns for a pair of directions.
struct TestScatter {
    float3 direction;
    float pdf;
    float3 weight;          // the value over the density at `direction`
    float3 even;            // the value at an even direction over its density, 4 pi
    float density;          // the density at the point of the grid
};

// Returns what a surface's scattering gives, for the eye along `toEye`: a sample for `random`, the value at the even
// direction `even`, and the density at `at`.
TestScatter testScatterOf<S : IRenderSurface>(S surface, float3 toEye, float3 random, float3 even, float3 at,
    bool inside) {
    S.Context context = surface.prepare(toEye);
    TestScatter result;
    result.direction = surface.scatterDirection(context, toEye, random, inside);
    result.pdf = 0;
    result.weight = float3(0, 0, 0);
    if (dot(result.direction, result.direction) > 0) {
        result.direction = normalize(result.direction);
        result.pdf = surface.scatterPdf(context, toEye, result.direction, inside);
        if (result.pdf > 0)
            result.weight = surface.scatterValue(context, toEye, result.direction, inside) / result.pdf;
    }
    result.even = surface.scatterValue(context, toEye, even, inside) / kRenderSampleSpherePdf;
    result.density = surface.scatterPdf(context, toEye, at, inside);
    return result;
}

// Returns the case's surface's results, with the normal along z.
TestScatter testCase(uint index, float3 toEye, float3 random, float3 even, float3 at) {
    float3 n = float3(0, 0, 1);
    RenderPbrSurface pbr = renderPbrSurfaceDefault(n);
    pbr.baseColor = float3(0.8, 0.6, 0.4);
    pbr.specular = 1;
    pbr.roughness = 0.5;
    pbr.dielectricF0 = renderPbrDielectricF0(1.5, float3(1, 1, 1));
    pbr.position = float3(0, 0, 0);
    bool inside = false;
    switch (index) {
        case 0:
            return testScatterOf(pbr, toEye, random, even, at, false);
        case 1:
            pbr.metallic = 1;
            pbr.roughness = 0.3;
            return testScatterOf(pbr, toEye, random, even, at, false);
        case 2:
            pbr.clearcoat = 1;
            pbr.clearcoatRoughness = 0.3;
            return testScatterOf(pbr, toEye, random, even, at, false);
        case 3:
            pbr.sheenColor = float3(0.9, 0.9, 0.9);
            pbr.sheenRoughness = 0.5;
            return testScatterOf(pbr, toEye, random, even, at, false);
        case 4:
            pbr.anisotropy = 0.7;
            pbr.anisotropyDirection = float3(1, 0, 0);
            pbr.roughness = 0.4;
            return testScatterOf(pbr, toEye, random, even, at, false);
        case 5:
            pbr.transmission = 1;
            pbr.roughness = 0.4;
            return testScatterOf(pbr, toEye, random, even, at, false);
        case 6:
            pbr.transmission = 1;
            pbr.roughness = 0.4;
            pbr.thickness = 1;
            return testScatterOf(pbr, toEye, random, even, at, false);
        case 7:
            pbr.diffuseTransmission = 0.5;
            return testScatterOf(pbr, toEye, random, even, at, false);
        case 8:
            pbr.transmission = 1;
            pbr.roughness = 0.4;
            pbr.thickness = 1;
            pbr.dispersion = 1;
            return testScatterOf(pbr, toEye, random, even, at, false);
        case 9:
            pbr.transmission = 1;
            pbr.roughness = 0.4;
            pbr.thickness = 1;
            return testScatterOf(pbr, toEye, random, even, at, true);
        case 10:
            pbr.iridescence = 1;
            pbr.iridescenceThickness = 400;
            return testScatterOf(pbr, toEye, random, even, at, false);
        default:
            break;
    }
    RenderOpenPbrSurface open = renderOpenPbrSurfaceDefault(n);
    open.position = float3(0, 0, 0);
    switch (index) {
        case 11:
            break;
        case 12:
            open.coatWeight = 1;
            open.coatRoughness = 0.2;
            open.fuzzWeight = 0.5;
            break;
        case 13:
            open.transmissionWeight = 1;
            open.transmissionColor = float3(0.8, 1, 0.8);
            open.transmissionDepth = 1;
            break;
        default:
            open.thinWalled = true;
            open.subsurfaceWeight = 1;
            break;
    }
    return testScatterOf(open, toEye, random, even, at, inside);
}

// Writes each sample: the direction and its density, the value over the density, and the even direction's estimate.
[shader("compute")]
[numthreads(64, 1, 1)]
void scatterSamples(uint3 id : SV_DispatchThreadID) {
    uint i = id.x;
    if (i >= frame.count)
        return;
    float s = sqrt(1 - frame.eyeCosine * frame.eyeCosine);
    float3 toEye = float3(s, 0, frame.eyeCosine);
    float3 random = float3(testRandom(i, frame.seed, 0), testRandom(i, frame.seed, 1), testRandom(i, frame.seed, 2));
    float3 even = renderSampleSphere(float2(testRandom(i, frame.seed, 3), testRandom(i, frame.seed, 4)));
    TestScatter result = testCase(frame.surface, toEye, random, even, float3(0, 0, 1));
    RWByteAddressBuffer output = prGpuGet<RWByteAddressBuffer>(frame.output);
    uint at = i * 48;
    output.Store4(at, asuint(float4(result.direction, result.pdf)));
    output.Store4(at + 16, asuint(float4(result.weight, 0)));
    output.Store4(at + 32, asuint(float4(result.even, 0)));
}

// Writes the density at each point of the grid: the middle of each part of each bin.
[shader("compute")]
[numthreads(64, 1, 1)]
void scatterDensities(uint3 id : SV_DispatchThreadID) {
    uint i = id.x;
    if (i >= frame.count)
        return;
    uint across = kTestScatterAngleBins * kTestScatterSubdivisions;
    uint column = i % across;
    uint row = i / across;
    uint rows = kTestScatterCosineBins * kTestScatterSubdivisions;
    float z = (float(row) + 0.5) / float(rows) * 2 - 1;
    float phi = (float(column) + 0.5) / float(across) * 2 * kRenderPi;
    float r = sqrt(max(0, 1 - z * z));
    float3 at = float3(r * cos(phi), r * sin(phi), z);
    float s = sqrt(1 - frame.eyeCosine * frame.eyeCosine);
    float3 toEye = float3(s, 0, frame.eyeCosine);
    TestScatter result = testCase(frame.surface, toEye, float3(0.5, 0.5, 0.5), at, at);
    prGpuGet<RWByteAddressBuffer>(frame.output).Store(i * 4, asuint(result.density));
}
