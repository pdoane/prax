// The tests of the path tracer against the equations: closed forms that a converged estimate must give within its Monte
// Carlo error, on each device with bindless, through the device's ray queries where it has them and through the scene
// in buffers.
//
// A region's error is estimated from the region itself: its pixels are independent estimates of one value, so the
// standard error of their mean is their standard deviation over the square root of their number. A check allows four
// standard errors, and the bias that the case names, such as the precision of the half floats that a view's color
// holds.

#include "pr/array.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/gpu_select.h"
#include "pr/render.h"
#include "pr/render_forward.h"
#include "pr/render_gbuffer.h"
#include "pr/render_mesh_content.h"
#include "pr/render_pathtrace.h"
#include "pr/render_rays.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"
#include "pr/render_view.h"
#include "pr/render_visbuffer.h"

#include "render_pathtrace/tests/kTestPathtraceScatterShaders.h"
#include "render_pathtrace/tests/test_render_pathtrace_scatter.h"
#include "tools/harness/render_fixture.h"

#include "tools/harness/test.h"

extern "C" int prTestRenderPathtraceCApi(void);

using namespace harness;

namespace pr_impl {

namespace {

constexpr double kPi = 3.14159265358979323846;

// A fixture whose renderer keeps a ray scene, with a path tracer and one view.
struct Tracer {
    Fixture f;
    PrRenderPathtrace* pathtrace = nullptr;
    PrRenderView* view = nullptr;
    PrRenderRayScene* rays = nullptr;
    PrRenderScene scene{};

    Tracer(const TestDevice& device, PrRenderRayTracing tracing) : f(device, {}, {}, tracing) {
        REQUIRE(prRenderPathtraceCreate(f.render, nullptr, &pathtrace) == PrStatus_Ok);
        view = prRenderViewCreate(f.render);
        scene = prRenderSceneCreate(f.render);
        REQUIRE(prRenderRaySceneCreate(f.render, scene, &rays) == PrStatus_Ok);
    }

    ~Tracer() {
        prGpuDeviceWaitIdle(f.device);
        prRenderRaySceneDestroy(rays);
        prRenderViewDestroy(view);
        prRenderPathtraceDestroy(pathtrace);
    }

    // Traces `samples` samples of each pixel of `desc`'s view of the scene, over as many frames as it takes, and
    // returns the view's color. `desc` names the view and its samples of a frame.
    //
    // `frameSamples` is the most samples of a frame, and `resolves` adds that many frames past the last, which add no
    // samples and show those that the view holds.
    Image trace(const ViewDesc& camera, uint32_t samples, PrRenderPathtraceDesc desc = prRenderPathtraceDescDefault(),
            uint32_t frameSamples = 64, uint32_t resolves = 0) {
        prRenderViewReset(view);
        Image image;
        uint32_t held = 0;
        uint32_t frames = 0;
        uint32_t total = (samples + frameSamples - 1) / frameSamples + resolves;
        for (uint32_t done = 0; frames < total; ++frames) {
            f.frame();
            const Fixture::SceneFrame& frame = f.sceneFrame(scene, &camera);
            PrRenderViewFrameDesc viewFrame = prRenderViewFrameDescDefault();
            viewFrame.camera = camera.camera;
            viewFrame.extent = camera.extent;
            PrRenderPathtraceViewDesc traced = prRenderPathtraceViewDescDefault();
            traced.frame = prRenderViewFrame(view, f.graph, &viewFrame);
            traced.samples = samples - done < frameSamples ? samples - done : frameSamples;
            traced.sampleLimit = samples;
            desc.rays = prRenderRaySceneFrame(rays, f.graph, frame.contents[0]);
            desc.lights = scene;
            desc.environment = frame.environment;
            desc.time = frame.time;
            desc.views = &traced;
            desc.viewCount = 1;
            PrRenderPathtraceViewResult result{};
            prRenderPathtraceAdd(pathtrace, f.graph, &desc, &result);
            REQUIRE(result.color.id != 0);
            done += traced.samples;
            held = result.samples;
            if (frames + 1 == total)
                f.addRead(result.color, &image);
            f.record();
        }
        CHECK(held == samples);
        return image;
    }
};

// Runs `test` on a tracer of each device with bindless, by the device's ray queries where it has them and by the scene
// in buffers. A device without bindless has no path tracer.
template <typename Test>
void onEachTracer(Test test) {
    for (const TestDevice& device : testDevices()) {
        if ((prGpuDeviceInfo(device.device).features & PrGpuFeatureFlag_Bindless) == 0)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        uint32_t errors = validationErrors(device);
        const PrRenderRayTracing tracings[] = {PrRenderRayTracing_Auto, PrRenderRayTracing_Software};
        for (PrRenderRayTracing tracing : tracings) {
            CAPTURE(tracing);
            Tracer t(device, tracing);
            test(t);
        }
        CHECK(validationErrors(device) == errors);
    }
}

// The mean of a channel over the pixels of a square about a pixel, and the standard error of that mean.
struct Estimate {
    double mean;
    double error;
};

Estimate estimateOf(const Image& image, PrUVec2 center, uint32_t radius, uint32_t channel) {
    double sum = 0;
    double squares = 0;
    uint32_t count = 0;
    for (uint32_t y = center.y - radius; y <= center.y + radius; ++y) {
        for (uint32_t x = center.x - radius; x <= center.x + radius; ++x) {
            double value = double(image.texels[(y * image.extent.x + x) * 4 + channel]);
            sum += value;
            squares += value * value;
            ++count;
        }
    }
    double mean = sum / count;
    double variance = squares / count - mean * mean;
    return Estimate{mean, prF64Sqrt(variance > 0 ? variance / count : 0)};
}

// Checks that a region's mean is `expected` within four standard errors and `bias`, in every channel.
void checkRegion(const Image& image, PrUVec2 center, uint32_t radius, PrVec3 expected, double bias) {
    const float values[3] = {expected.x, expected.y, expected.z};
    for (uint32_t channel = 0; channel < 3; ++channel) {
        Estimate estimate = estimateOf(image, center, radius, channel);
        CAPTURE(channel);
        CAPTURE(estimate.mean);
        CAPTURE(estimate.error);
        CHECK(prF64Abs(estimate.mean - double(values[channel])) <= 4 * estimate.error + bias);
    }
}

// The view of the tests: a camera on the z axis, 4 units from the origin, whose square of side 2 about the origin fills
// a view of 33 by 33 pixels.
ViewDesc tracedView(PrRenderScene scene) {
    return frontView(scene);
}

// Adds one instance of `mesh` to the tracer's scene.
void add(Tracer& t, PrRenderMesh mesh, PrRenderMaterial material, const PrAffine3& world) {
    PrRenderUpdate* update = prRenderUpdateBegin(t.f.render, t.scene);
    addInstance(update, mesh, material, world);
    prRenderUpdateCommit(update);
}

// Returns glTF's material of a white Lambertian surface: no specular reflection.
PrRenderKhronosPbrMaterial whiteLambert() {
    PrRenderKhronosPbrMaterial material = prRenderKhronosPbrMaterialDefault();
    material.baseColor = PrColor{1, 1, 1, 1};
    material.metallic = 0;
    material.roughness = 1;
    material.specular = 0;
    return material;
}

// The half floats of a view's color round a value of about 1 by at most 2^-11.
constexpr double kHalfBias = 1.0 / 2048;

// Adds a closed box of the half extents `half` about `center`, of quads that face out.
void addBox(Tracer& t, PrRenderMesh quad, PrRenderMaterial material, PrVec3 center, PrVec3 half) {
    PrRenderUpdate* update = prRenderUpdateBegin(t.f.render, t.scene);
    struct Face {
        PrVec3 normal;
        PrVec3 tangent;
    };
    const Face faces[] = {
        {{0, 0, 1}, {1, 0, 0}}, {{0, 0, -1}, {-1, 0, 0}}, {{1, 0, 0}, {0, 0, -1}},
        {{-1, 0, 0}, {0, 0, 1}}, {{0, 1, 0}, {1, 0, 0}}, {{0, -1, 0}, {1, 0, 0}},
    };
    for (const Face& face : faces) {
        PrVec3 b = prVec3Cross(face.normal, face.tangent);
        float along = prF32Abs(face.normal.x) * half.x + prF32Abs(face.normal.y) * half.y + prF32Abs(face.normal.z) * half.z;
        PrVec3 c = center + face.normal * along;
        float tangentHalf = prF32Abs(face.tangent.x) * half.x + prF32Abs(face.tangent.y) * half.y +
            prF32Abs(face.tangent.z) * half.z;
        float bitangentHalf = prF32Abs(b.x) * half.x + prF32Abs(b.y) * half.y + prF32Abs(b.z) * half.z;
        PrAffine3 world{
            {
                {face.tangent.x * tangentHalf, b.x * bitangentHalf, face.normal.x, c.x},
                {face.tangent.y * tangentHalf, b.y * bitangentHalf, face.normal.y, c.y},
                {face.tangent.z * tangentHalf, b.z * bitangentHalf, face.normal.z, c.z},
            },
        };
        addInstance(update, quad, material, world);
    }
    prRenderUpdateCommit(update);
}

// Returns the point of the plane z = 0 that the pixel (x, y) of the tests' view shows at its center.
PrVec3 planePoint(uint32_t x, uint32_t y) {
    return {(float(x) + 0.5f) / float(kExtent.x) * 2 - 1, 1 - (float(y) + 0.5f) / float(kExtent.y) * 2, 0};
}

// Returns the irradiance that a light of luminance 1 gives the point `p` of a surface of the unit normal `n`, by an
// integral over the light's surface of a fine grid: a parallelogram (`disk` false) or an ellipse of the half-axes `x`
// and `y` about `center`, which emits toward the side of its plane that the unit `emits` points to.
double referenceIrradiance(PrVec3 p, PrVec3 n, PrVec3 center, PrVec3 x, PrVec3 y, bool disk, PrVec3 emits) {
    constexpr uint32_t kSteps = 400;
    PrVec3 across = prVec3Cross(x, y);
    double areaElement = double(prVec3Length(across)) * 4.0 / (double(kSteps) * kSteps);
    double sum = 0;
    for (uint32_t i = 0; i < kSteps; ++i) {
        for (uint32_t j = 0; j < kSteps; ++j) {
            double u = (i + 0.5) / kSteps * 2 - 1;
            double v = (j + 0.5) / kSteps * 2 - 1;
            if (disk && u * u + v * v > 1)
                continue;
            PrVec3 q = center + x * float(u) + y * float(v);
            PrVec3 d = q - p;
            double r2 = double(prVec3Dot(d, d));
            double r = prF64Sqrt(r2);
            double cosSurface = double(prVec3Dot(n, d)) / r;
            double cosLight = -double(prVec3Dot(emits, d)) / r;
            if (cosSurface > 0 && cosLight > 0)
                sum += cosSurface * cosLight / r2 * areaElement;
        }
    }
    return sum;
}

// Adds a light of an area to the tracer's scene.
void addLight(Tracer& t, const PrRenderLightDesc& light) {
    PrRenderUpdate* update = prRenderUpdateBegin(t.f.render, t.scene);
    prRenderLightAdd(update, &light);
    prRenderUpdateCommit(update);
}

// Returns the mean over the pixels of a square about the view's center of a pixel's red less `expected` there, and the
// standard error of that mean, which holds each pixel's own expected value.
Estimate residualOf(const Image& image, uint32_t radius, double (*expected)(uint32_t x, uint32_t y, const void* data),
        const void* data) {
    double sum = 0;
    double squares = 0;
    uint32_t count = 0;
    for (uint32_t y = kCenter - radius; y <= kCenter + radius; ++y) {
        for (uint32_t x = kCenter - radius; x <= kCenter + radius; ++x) {
            double value = double(image.texels[(y * image.extent.x + x) * 4]) - expected(x, y, data);
            sum += value;
            squares += value * value;
            ++count;
        }
    }
    double mean = sum / count;
    double variance = squares / count - mean * mean;
    return Estimate{mean, prF64Sqrt(variance > 0 ? variance / count : 0)};
}

// Returns the mean over the pixels of a square about the view's center of the luminance of `a` less that of `b`, and
// the standard error of that mean. Each pixel is the difference of two independent estimates of one value.
Estimate differenceOf(const Image& a, const Image& b, uint32_t radius) {
    double sum = 0;
    double squares = 0;
    uint32_t count = 0;
    for (uint32_t y = kCenter - radius; y <= kCenter + radius; ++y) {
        for (uint32_t x = kCenter - radius; x <= kCenter + radius; ++x) {
            const float* p = a.at(x, y);
            const float* q = b.at(x, y);
            double value = 0.2126 * double(p[0] - q[0]) + 0.7152 * double(p[1] - q[1]) + 0.0722 * double(p[2] - q[2]);
            sum += value;
            squares += value * value;
            ++count;
        }
    }
    double mean = sum / count;
    double variance = squares / count - mean * mean;
    return Estimate{mean, prF64Sqrt(variance > 0 ? variance / count : 0)};
}

struct AreaCase {
    PrRenderLightKind kind;
    PrVec3 center;
    PrVec3 x;
    PrVec3 y;
    float radius;
};

double areaExpected(uint32_t x, uint32_t y, const void* data) {
    const AreaCase& c = *static_cast<const AreaCase*>(data);
    PrVec3 p = planePoint(x, y);
    PrVec3 n{0, 0, 1};
    if (c.kind == PrRenderLightKind_Sphere) {
        // A sphere above the horizon gives cos(beta) sin^2(alpha) pi of irradiance, by Nusselt's analog.
        PrVec3 d = c.center - p;
        double distance = double(prVec3Length(d));
        double sine = double(c.radius) / distance;
        return double(prVec3Dot(n, d)) / distance * sine * sine;
    }
    return referenceIrradiance(p, n, c.center, c.x, c.y, c.kind == PrRenderLightKind_Disk, {0, 0, -1}) / kPi;
}

// The samples of a case of the scattering's test, as test_render_pathtrace_scatter.slang writes them.
struct ScatterSample {
    float direction[3];
    float pdf;
    float weight[4];
    float even[4];
};

// Dispatches one entry point of the scattering's shader for `count` threads with `uniforms`, and returns the bytes that
// it writes, `bytes` of them.
Array<uint8_t> scatterDispatch(Fixture& f, PrGpuPipeline pipeline, TestScatterUniforms uniforms, uint64_t bytes) {
    PrGpuBufferDesc outputDesc{.size = bytes, .usage = PrGpuBufferUsageFlag_Storage, .memory = PrGpuMemory_Device};
    PrGpuBuffer output{};
    REQUIRE(prGpuBufferCreate(f.device, &outputDesc, &output) == PrStatus_Ok);
    PrGpuBufferDesc readDesc{.size = bytes, .memory = PrGpuMemory_Readback};
    PrGpuBuffer readback{};
    REQUIRE(prGpuBufferCreate(f.device, &readDesc, &readback) == PrStatus_Ok);
    uniforms.tables = prRenderTableTexture(f.render).id;
    uniforms.output = prGpuBufferStorageHandle(f.device, output);
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(f.device, nullptr, &commands));
    prGpuCommandsSetPipeline(commands, pipeline);
    prGpuCommandsSetUniforms(commands, &uniforms, sizeof(uniforms));
    prGpuCommandsDispatch(commands, PrGpuExtent{(uniforms.count + 63) / 64, 1, 1});
    prGpuCommandsBufferBarrier(commands, output, PrGpuAccessFlag_ComputeWrite, PrGpuAccessFlag_CopyRead);
    prGpuCommandsCopyBuffer(commands, output, 0, readback, 0, bytes);
    gpuSubmitAndWait(commands);
    Array<uint8_t> out(bytes);
    prMemCopy(out.data(), prGpuBufferMap(f.device, readback), size_t(bytes));
    prGpuBufferRelease(f.device, readback);
    prGpuBufferRelease(f.device, output);
    return out;
}

// Returns the upper tail of the standard normal distribution at `z`, by Abramowitz and Stegun's 26.2.17, to 7.5e-8.
double normalTail(double z) {
    if (z < 0)
        return 1 - normalTail(-z);
    double t = 1 / (1 + 0.2316419 * z);
    double polynomial =
        t * (0.319381530 + t * (-0.356563782 + t * (1.781477937 + t * (-1.821255978 + t * 1.330274429))));
    return prF64Exp(-0.5 * z * z) / prF64Sqrt(2 * kPi) * polynomial;
}

// Returns the upper tail of the chi-square distribution of `degrees` at `x`: the probability of a statistic at least as
// large, by Wilson and Hilferty's approximation of the cube root of a chi-square variable as normal.
double chiSquareTail(double x, double degrees) {
    double k = degrees;
    return normalTail((prF64Cbrt(x / k) - (1 - 2 / (9 * k))) / prF64Sqrt(2 / (9 * k)));
}

// A white Lambertian plane lit by emissive rectangles shows their irradiance over pi, as under the lights of an area
// above. Each rectangle hangs between the plane and the camera, off to the side of the pixels that the case reads, so
// that the camera does not see it in front of them. The irradiance at a pixel's center is the sum over the rectangles
// of the integral over each one's surface. The rectangles are two instances of one mesh of four triangles, and one mesh
// that a morph target moves from where its vertices lie to where it lights.

// The emissive material of the cases: a black surface that emits a luminance of 1 and reflects nothing.
PrRenderKhronosPbrMaterial emitter() {
    PrRenderKhronosPbrMaterial material = prRenderKhronosPbrMaterialDefault();
    material.baseColor = PrColor{0, 0, 0, 1};
    material.metallic = 0;
    material.roughness = 1;
    material.specular = 0;
    material.emissive = {1, 1, 1};
    return material;
}

// Returns the transform that puts the fixture's quad at `center`, scaled to the half extents `half`, facing -z.
PrAffine3 facingDown(PrVec3 center, float half) {
    return PrAffine3{{{half, 0, 0, center.x}, {0, -half, 0, center.y}, {0, 0, -1, center.z}}};
}

// Creates a square mesh of the half extent `half` about `center` in the plane of z = center.z, which faces -z, with one
// morph target that moves every vertex by `moved`.
PrRenderMesh createMovingSquare(Fixture& f, PrVec3 center, float half, PrVec3 moved) {
    const PrVec3 corners[4] = {{-half, -half, 0}, {-half, half, 0}, {half, half, 0}, {half, -half, 0}};
    Array<PrRenderGeometryVertex> geometry;
    Array<PrRenderMorphDelta> morphs;
    Array<PrVec2> uv;
    for (const PrVec3& corner : corners) {
        geometry.push(prRenderGeometryVertexPack(center + corner, {0, 0, -1}, {1, 0, 0}, 1));
        morphs.push(PrRenderMorphDelta{{moved.x, moved.y, moved.z}, {0, 0, 0}, {0, 0, 0}});
        uv.push(PrVec2{corner.x, corner.y});
    }
    // Each triangle runs counterclockwise seen from -z, so that its front faces the plane.
    const uint32_t indices[6] = {0, 1, 2, 0, 2, 3};
    const PrRenderAttributeSource sources[] = {
        {PrRenderSemantic_Uv, 0, {}, {uv.begin(), uv.count(), sizeof(PrVec2), prMeshFormatFloat32(2)}},
    };
    Array<Array<uint8_t>> bytes;
    Array<PrRenderMeshStream> streams;
    fillStreams(f, sources, 1, geometry.count(), &bytes, &streams);
    PrRenderMeshPart part{.firstIndex = 0, .indexCount = 6};
    PrRenderMeshData data{
        .geometry = geometry.begin(),
        .vertexCount = geometry.count(),
        .streams = streams.begin(),
        .streamCount = streams.count(),
        .indices = indices,
        .indexCount = 6,
        .parts = &part,
        .partCount = 1,
        .morphs = morphs.begin(),
        .morphTargetCount = 1,
    };
    PrRenderMesh mesh = prRenderMeshCreate(f.render);
    REQUIRE(prRenderMeshSetData(f.render, mesh, &data) == PrStatus_Ok);
    return mesh;
}

// An emissive square of luminance 1: its center and its half extent, facing -z.
struct EmitterSquare {
    PrVec3 center;
    float half;
};

struct EmitterCase {
    const EmitterSquare* squares;
    uint32_t count;
};

double emitterExpected(uint32_t x, uint32_t y, const void* data) {
    const EmitterCase& c = *static_cast<const EmitterCase*>(data);
    double sum = 0;
    for (uint32_t i = 0; i < c.count; ++i) {
        const EmitterSquare& s = c.squares[i];
        sum += referenceIrradiance(planePoint(x, y), {0, 0, 1}, s.center, {s.half, 0, 0}, {0, s.half, 0}, false, {0, 0, -1});
    }
    return sum / kPi;
}

// Adds the plane and the case's emitters to the tracer's scene: the first two squares as instances of the fixture's
// quad, and the third as a square that its morph target moves there from 1.2 units along -x.
void addEmitterScene(Tracer& t, const EmitterCase& c) {
    PrRenderMesh quad = createQuad(t.f);
    add(t, quad, createGltf(t.f, whiteLambert()), placed({0, 0, 0}, {3, 3, 1}));
    PrRenderMaterial material = createGltf(t.f, emitter());
    for (uint32_t i = 0; i < c.count && i < 2; ++i)
        add(t, quad, material, facingDown(c.squares[i].center, c.squares[i].half));
    if (c.count < 3)
        return;
    const EmitterSquare& s = c.squares[2];
    PrVec3 moved{1.2f, 0, 0};
    PrRenderMesh square = createMovingSquare(t.f, s.center - moved, s.half, moved);
    PrRenderUpdate* update = prRenderUpdateBegin(t.f.render, t.scene);
    PrRenderInstance instance = addInstance(update, square, material, prAffine3Identity());
    const float weights[1] = {1};
    prRenderInstanceSetMorphWeights(update, instance, weights, 1);
    prRenderUpdateCommit(update);
}

// The squares of the cases, which the camera sees beside the pixels that a case reads.
constexpr EmitterSquare kEmitterSquares[3] = {
    {{0.6f, 0, 0.5f}, 0.3f},
    {{-0.6f, 0.1f, 0.6f}, 0.25f},
    {{0.1f, 0.7f, 0.5f}, 0.2f},
};

// Returns the frame's description with an estimator of the light of the sources that the tracer samples and meets.
PrRenderPathtraceDesc estimatorDesc(PrRenderPathtraceEstimator estimator) {
    PrRenderPathtraceDesc desc = prRenderPathtraceDescDefault();
    desc.estimator = estimator;
    return desc;
}

// An emissive sphere of the fixture's triangles (createSphere), of luminance 1: its center, its radius and its rings.
struct EmitterSphere {
    PrVec3 center;
    float radius;
    uint32_t rings;
};

// Returns the irradiance that a triangle of luminance 1 gives the point `p` of a surface of the unit normal `n`, by
// Lambert's formula for a polygon that lies wholly above the surface's plane: half the sum over its edges of the angle
// that each edge subtends times the cosine of the normal to the plane through `p` and the edge.
double triangleIrradiance(PrVec3 p, PrVec3 n, const PrVec3 corners[3]) {
    double sum = 0;
    for (uint32_t i = 0; i < 3; ++i) {
        PrVec3 a = prVec3Normalize(corners[i] - p);
        PrVec3 b = prVec3Normalize(corners[(i + 1) % 3] - p);
        PrVec3 across = prVec3Cross(a, b);
        double length = double(prVec3Length(across));
        if (length < 1e-12)
            continue;
        double angle = prF64Atan2(length, double(prVec3Dot(a, b)));
        sum += angle * double(prVec3Dot(across, n)) / length;
    }
    return prF64Abs(sum) / 2;
}

// Returns the irradiance that a sphere of createSphere's triangles gives the point `p` of a surface of the unit normal
// `n`: the sum over the triangles that face `p`, which are those that it sees of a convex solid.
double sphereIrradiance(PrVec3 p, PrVec3 n, const EmitterSphere& s) {
    uint32_t segments = s.rings * 2;
    auto vertex = [&](uint32_t ring, uint32_t segment) {
        float polar = 3.14159265f * float(ring) / float(s.rings);
        float around = 2 * 3.14159265f * float(segment) / float(segments);
        PrVec3 unit{prF32Sin(polar) * prF32Cos(around), prF32Cos(polar), prF32Sin(polar) * prF32Sin(around)};
        return s.center + unit * s.radius;
    };
    double sum = 0;
    for (uint32_t ring = 0; ring < s.rings; ++ring) {
        for (uint32_t segment = 0; segment < segments; ++segment) {
            PrVec3 a = vertex(ring, segment);
            PrVec3 a1 = vertex(ring, segment + 1);
            PrVec3 b = vertex(ring + 1, segment);
            PrVec3 b1 = vertex(ring + 1, segment + 1);
            const PrVec3 triangles[2][3] = {{a, a1, b}, {a1, b1, b}};
            for (const PrVec3* corners : triangles) {
                PrVec3 normal = prVec3Cross(corners[1] - corners[0], corners[2] - corners[0]);
                PrVec3 centroid = (corners[0] + corners[1] + corners[2]) * (1.0f / 3);
                if (prVec3Dot(normal, p - centroid) > 0)
                    sum += triangleIrradiance(p, n, corners);
            }
        }
    }
    return sum;
}

double sphereExpected(uint32_t x, uint32_t y, const void* data) {
    return sphereIrradiance(planePoint(x, y), {0, 0, 1}, *static_cast<const EmitterSphere*>(data)) / kPi;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("render_pathtrace");

TEST_CASE("the public header compiles as C") {
    CHECK(prTestRenderPathtraceCApi() == 0);
}

TEST_CASE("the defaults are the ones that the header states") {
    PrRenderPathtraceDesc desc = prRenderPathtraceDescDefault();
    CHECK(desc.rays == nullptr);
    CHECK(desc.maxBounces == 16);
    CHECK(desc.rouletteBounces == 3);
    CHECK(desc.clamp == 0);
    CHECK(desc.viewCount == 0);
    PrRenderPathtraceViewDesc view = prRenderPathtraceViewDescDefault();
    CHECK(view.mask == 0xffu);
    CHECK(view.exposure == 1);
    CHECK(view.lensRadius == 0);
    CHECK(view.samples == 1);
    CHECK(view.sampleLimit == 0);
}

// A white Lambertian sphere in an environment of radiance 1 returns all that it receives: every pixel of it is 1.
TEST_CASE("a white Lambertian sphere in an even environment is the environment") {
    onEachTracer([](Tracer& t) {
        PrRenderMesh sphere = createSphere(t.f);
        add(t, sphere, createGltf(t.f, whiteLambert()), placed({0, 0, 0}, {0.9f, 0.9f, 0.9f}));
        setEnvironment(t.f, t.scene, createEvenEnvironment(t.f, {1, 1, 1}));
        Image image = t.trace(tracedView(t.scene), 64);
        checkRegion(image, {kCenter, kCenter}, 8, {1, 1, 1}, kHalfBias);
    });
}

// glTF 2.0 holds a base color in [0, 1]. A material whose base color is larger reflects as white does, so the sphere
// stays the environment, where a color of 2.5 taken as it is would bring more light out of each bounce than in.
TEST_CASE("a base color above 1 is held to glTF's range, and a white furnace stays even") {
    onEachTracer([](Tracer& t) {
        PrRenderMesh sphere = createSphere(t.f);
        PrRenderKhronosPbrMaterial material = whiteLambert();
        material.baseColor = PrColor{2.5f, 2.5f, 2.5f, 1};
        add(t, sphere, createGltf(t.f, material), placed({0, 0, 0}, {0.9f, 0.9f, 0.9f}));
        setEnvironment(t.f, t.scene, createEvenEnvironment(t.f, {1, 1, 1}));
        Image image = t.trace(tracedView(t.scene), 64);
        checkRegion(image, {kCenter, kCenter}, 8, {1, 1, 1}, kHalfBias);
    });
}

// Every pixel of a large view that shows the environment alone holds the environment's radiance. When the kernel held
// its sum of a pixel's samples in a variable across the code of a path, a dispatch of this size lost a channel of the
// sum of a few SIMD groups now and then on an Apple M5 Max, on Metal, Metal 4 and Vulkan alike, though each sample was
// right.
TEST_CASE("a large view's background is the environment") {
    onEachTracer([](Tracer& t) {
        setEnvironment(t.f, t.scene, createEvenEnvironment(t.f, {0.25f, 0.5f, 0.75f}));
        PrRenderLightDesc light = prRenderLightDescDefault();
        light.direction = {-0.3f, -1, -0.5f};
        PrRenderUpdate* update = prRenderUpdateBegin(t.f.render, t.scene);
        prRenderLightAdd(update, &light);
        prRenderUpdateCommit(update);
        ViewDesc view = tracedView(t.scene);
        view.extent = {512, 384};
        view.camera = prCameraLookAt({0, 0, kCameraDistance}, {0, 0, 0}, prCameraPerspective(0.9f, 4.0f / 3, 0.1f));
        Image image = t.trace(view, 8, prRenderPathtraceDescDefault(), 8);
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < view.extent.y; ++y) {
            for (uint32_t x = 0; x < view.extent.x; ++x) {
                if (!near(image.at(x, y), {0.25f, 0.5f, 0.75f}, 1e-3f))
                    ++wrong;
            }
        }
        CHECK(wrong == 0);
    });
}

// A sample is a function of the frame's seed and its index alone, so a view that holds samples from several frames
// holds what one frame of all of them gives, and a frame of another seed gives another picture.
TEST_CASE("the samples of a pixel are the same however the frames divide them") {
    onEachTracer([](Tracer& t) {
        PrRenderMesh sphere = createSphere(t.f);
        PrRenderKhronosPbrMaterial material = whiteLambert();
        material.baseColor = PrColor{0.8f, 0.5f, 0.2f, 1};
        material.specular = 1;
        material.roughness = 0.3f;
        add(t, sphere, createGltf(t.f, material), placed({0, 0, 0}, {0.9f, 0.9f, 0.9f}));
        PrRenderLightDesc light = prRenderLightDescDefault();
        light.direction = {-0.3f, -1, -0.5f};
        PrRenderUpdate* update = prRenderUpdateBegin(t.f.render, t.scene);
        prRenderLightAdd(update, &light);
        prRenderUpdateCommit(update);
        setEnvironment(t.f, t.scene, createEvenEnvironment(t.f, {0.2f, 0.3f, 0.4f}));
        ViewDesc view = tracedView(t.scene);
        Image whole = t.trace(view, 16, prRenderPathtraceDescDefault(), 16);
        Image parts = t.trace(view, 16, prRenderPathtraceDescDefault(), 4, 2);
        Difference difference = compare(whole, parts, 1e-3f);
        CAPTURE(difference.over);
        CAPTURE(difference.largest);
        CHECK(difference.over == 0);
        PrRenderPathtraceDesc seeded = prRenderPathtraceDescDefault();
        seeded.seed = 7;
        Image other = t.trace(view, 16, seeded, 16);
        CHECK(compare(whole, other, 1e-3f).over > 0);
    });
}

// A white metal reflects the single-scattering albedo of its GGX lobe, which the library's split sum tabulates as its
// scale plus its bias, to within 0.0064 and 0.017 of the integral (pr/render_shading.slang). A rough metal loses light
// between its microfacets, which the reference does not add back, unlike the rasterizer's split sum.
TEST_CASE("a white metal sphere in an even environment returns its lobe's albedo") {
    onEachTracer([](Tracer& t) {
        PrRenderMesh sphere = createSphere(t.f, 96);
        const float roughnesses[] = {0.2f, 0.6f, 1.0f};
        for (float roughness : roughnesses) {
            CAPTURE(roughness);
            t.scene = prRenderSceneCreate(t.f.render);
            prRenderRaySceneDestroy(t.rays);
            REQUIRE(prRenderRaySceneCreate(t.f.render, t.scene, &t.rays) == PrStatus_Ok);
            PrRenderKhronosPbrMaterial metal = prRenderKhronosPbrMaterialDefault();
            metal.baseColor = PrColor{1, 1, 1, 1};
            metal.metallic = 1;
            metal.roughness = roughness;
            add(t, sphere, createGltf(t.f, metal), placed({0, 0, 0}, {0.9f, 0.9f, 0.9f}));
            setEnvironment(t.f, t.scene, createEvenEnvironment(t.f, {1, 1, 1}));
            Image image = t.trace(tracedView(t.scene), 256);
            // At the center the eye looks along the normal.
            SplitSum split = referenceSplitSum(double(roughness), 1);
            Estimate estimate = estimateOf(image, {kCenter, kCenter}, 1, 1);
            CAPTURE(estimate.mean);
            CAPTURE(split.scale + split.bias);
            CHECK(prF64Abs(estimate.mean - (split.scale + split.bias)) <= 4 * estimate.error + 0.02);
        }
    });
}

// A white metal reflects no more than it receives, at its silhouette too, where the normals of a coarse sphere's
// vertices face away from an eye that the triangles face. A sample's weight at one bounce is at most the lobe's masking
// over the share of the lobe's sampling, 1 / 0.98, so no pixel of the environment of radiance 1 exceeds 1.1. Where the
// scattering's sampling and its density disagreed there, a sample at the silhouette weighed thousands.
TEST_CASE("a coarse white metal sphere in an even environment reflects no more than it receives at its silhouette") {
    onEachTracer([](Tracer& t) {
        PrRenderMesh sphere = createSphere(t.f, 6);
        PrRenderKhronosPbrMaterial metal = prRenderKhronosPbrMaterialDefault();
        metal.baseColor = PrColor{1, 1, 1, 1};
        metal.metallic = 1;
        metal.roughness = 0.3f;
        add(t, sphere, createGltf(t.f, metal), placed({0, 0, 0}, {0.9f, 0.9f, 0.9f}));
        setEnvironment(t.f, t.scene, createEvenEnvironment(t.f, {1, 1, 1}));
        Image image = t.trace(tracedView(t.scene), 256);
        float brightest = 0;
        for (uint32_t i = 0; i < image.extent.x * image.extent.y; ++i)
            brightest = prF32Max(brightest, image.texels[i * 4 + 1]);
        CAPTURE(brightest);
        CHECK(brightest <= 1.1f);
    });
}

// A sphere of glass that absorbs nothing, in an even environment, returns all that it receives: what its surface does
// not reflect it refracts, and what enters leaves again, after any number of internal reflections. A thin wall of glass
// reflects and passes the rest straight through. The lobe of glTF's smoothest roughness loses a little to the masking
// of its microfacets.
TEST_CASE("a sphere of clear glass in an even environment is the environment") {
    onEachTracer([](Tracer& t) {
        PrRenderMesh sphere = createSphere(t.f, 96);
        PrRenderKhronosPbrMaterial glass = prRenderKhronosPbrMaterialDefault();
        glass.baseColor = PrColor{1, 1, 1, 1};
        glass.metallic = 0;
        glass.roughness = 0;
        glass.transmission = 1;
        glass.thickness = 1;
        add(t, sphere, createGltf(t.f, glass), placed({0, 0, 0}, {0.9f, 0.9f, 0.9f}));
        setEnvironment(t.f, t.scene, createEvenEnvironment(t.f, {1, 1, 1}));
        PrRenderPathtraceDesc desc = prRenderPathtraceDescDefault();
        desc.maxBounces = 64;
        Image image = t.trace(tracedView(t.scene), 256, desc);
        checkRegion(image, {kCenter, kCenter}, 6, {1, 1, 1}, 0.01);
    });
}

TEST_CASE("a thin wall of clear glass in an even environment is the environment") {
    onEachTracer([](Tracer& t) {
        PrRenderMesh quad = createQuad(t.f);
        PrRenderKhronosPbrMaterial glass = prRenderKhronosPbrMaterialDefault();
        glass.baseColor = PrColor{1, 1, 1, 1};
        glass.metallic = 0;
        glass.roughness = 0;
        glass.transmission = 1;
        glass.flags = PrRenderMaterialFlag_DoubleSided;
        add(t, quad, createGltf(t.f, glass), placed({0, 0, 0}, {2, 2, 1}));
        setEnvironment(t.f, t.scene, createEvenEnvironment(t.f, {1, 1, 1}));
        Image image = t.trace(tracedView(t.scene), 128);
        checkRegion(image, {kCenter, kCenter}, 8, {1, 1, 1}, 0.01);
    });
}

// A slab of glass that absorbs, seen head-on in an even environment of radiance 1: its front reflects F, and the light
// that enters crosses the slab, keeping e = exp(-sigma d) (Beer's law), and leaves through either face by 1 - F or
// turns back by F. So the eye sees F + (1 - F)^2 e / (1 - F e), where F is what the interface reflects at normal
// incidence, 0.04 for an index of 1.5 (KHR_materials_volume, "Attenuation"; KHR_materials_ior).
TEST_CASE("a slab of absorbing glass follows Beer's law and Fresnel's reflection") {
    onEachTracer([](Tracer& t) {
        PrRenderMesh quad = createQuad(t.f);
        PrRenderKhronosPbrMaterial glass = prRenderKhronosPbrMaterialDefault();
        glass.baseColor = PrColor{1, 1, 1, 1};
        glass.metallic = 0;
        glass.roughness = 0;
        glass.transmission = 1;
        glass.thickness = 1;
        glass.attenuationColor = {0.5f, 0.25f, 0.8f};
        // The distance is in the world (KHR_materials_volume, "attenuationDistance").
        glass.attenuationDistance = 1;
        // The slab is 1 deep and far wider than the view, so the eye's rays cross it head-on.
        addBox(t, quad, createGltf(t.f, glass), {0, 0, -0.5f}, {20, 20, 0.5f});
        setEnvironment(t.f, t.scene, createEvenEnvironment(t.f, {1, 1, 1}));
        PrRenderPathtraceDesc desc = prRenderPathtraceDescDefault();
        desc.maxBounces = 64;
        Image image = t.trace(tracedView(t.scene), 256, desc);
        const double colors[3] = {0.5, 0.25, 0.8};
        double expected[3];
        for (uint32_t c = 0; c < 3; ++c) {
            double f = 0.04;
            double e = colors[c];
            expected[c] = f + (1 - f) * (1 - f) * e / (1 - f * e);
        }
        checkRegion(image, {kCenter, kCenter}, 4, {float(expected[0]), float(expected[1]), float(expected[2])}, 0.004);
    });
}

// A white Lambertian plane under a light of an area of luminance 1 shows its irradiance over pi. The light hangs
// between the plane and the camera, which sees through its back, or off to the side of the pixels that the case reads.
// The irradiance is the integral over the light's surface, on the CPU, at the center of each pixel.

TEST_CASE("a Lambertian plane under a rectangle, a disk and a sphere shows their irradiance") {
    onEachTracer([](Tracer& t) {
        PrRenderMesh quad = createQuad(t.f);
        add(t, quad, createGltf(t.f, whiteLambert()), placed({0, 0, 0}, {3, 3, 1}));
        const AreaCase cases[] = {
            {PrRenderLightKind_Rect, {0.2f, 0.1f, 0.8f}, {0.5f, 0, 0}, {0, 0.3f, 0}, 0},
            {PrRenderLightKind_Disk, {-0.1f, 0.2f, 0.6f}, {0.4f, 0, 0}, {0, 0.4f, 0}, 0},
            {PrRenderLightKind_Sphere, {0.8f, 0.7f, 0.6f}, {}, {}, 0.25f},
        };
        uint32_t lightCount = 0;
        for (const AreaCase& c : cases) {
            CAPTURE(c.kind);
            // Each case lights the plane alone: the light before it is removed.
            t.scene = prRenderSceneCreate(t.f.render);
            prRenderRaySceneDestroy(t.rays);
            REQUIRE(prRenderRaySceneCreate(t.f.render, t.scene, &t.rays) == PrStatus_Ok);
            add(t, quad, createGltf(t.f, whiteLambert()), placed({0, 0, 0}, {3, 3, 1}));
            PrRenderLightDesc light = prRenderLightDescDefault();
            light.kind = c.kind;
            light.intensity = 1;
            light.position = c.center;
            light.direction = {0, 0, -1};
            light.axes[0] = c.x;
            light.axes[1] = c.y;
            light.radius = c.radius;
            addLight(t, light);
            ++lightCount;
            Image image = t.trace(tracedView(t.scene), 256);
            Estimate residual = residualOf(image, 3, areaExpected, &c);
            CAPTURE(residual.mean);
            CAPTURE(residual.error);
            CHECK(prF64Abs(residual.mean) <= 4 * residual.error + 0.002);
        }
        CHECK(lightCount == 3);
    });
}

TEST_CASE("a Lambertian plane under emissive squares shows their irradiance, instanced and deformed alike") {
    onEachTracer([](Tracer& t) {
        const EmitterCase c{kEmitterSquares, 3};
        addEmitterScene(t, c);
        Image image = t.trace(tracedView(t.scene), 256);
        Estimate residual = residualOf(image, 3, emitterExpected, &c);
        CAPTURE(residual.mean);
        CAPTURE(residual.error);
        CHECK(prF64Abs(residual.mean) <= 4 * residual.error + 0.002);
        // The squares light the region by about a tenth.
        CHECK(emitterExpected(kCenter, kCenter, &c) > 0.05);
    });
}

TEST_CASE("the combined estimator and the rays alone converge to one image of a small emitter, the combined faster") {
    onEachTracer([](Tracer& t) {
        // One small square, whose light a scattered ray seldom meets.
        const EmitterSquare small[1] = {{{0.5f, 0, 0.4f}, 0.05f}};
        const EmitterCase c{small, 1};
        addEmitterScene(t, c);
        Image combined = t.trace(tracedView(t.scene), 1024, estimatorDesc(PrRenderPathtraceEstimator_Combined));
        Image rays = t.trace(tracedView(t.scene), 1024, estimatorDesc(PrRenderPathtraceEstimator_Rays));
        Estimate a = residualOf(combined, 4, emitterExpected, &c);
        Estimate b = residualOf(rays, 4, emitterExpected, &c);
        CAPTURE(a.mean);
        CAPTURE(a.error);
        CAPTURE(b.mean);
        CAPTURE(b.error);
        double expected = emitterExpected(kCenter, kCenter, &c);
        CAPTURE(expected);
        CHECK(prF64Abs(a.mean) <= 4 * a.error + 1e-4);
        CHECK(prF64Abs(b.mean) <= 4 * b.error + 1e-4);
        CHECK(prF64Abs(a.mean - b.mean) <= 4 * prF64Sqrt(a.error * a.error + b.error * b.error) + 1e-4);
        double ratio = (b.error * b.error) / (a.error * a.error);
        MESSAGE("variance of a pixel, the rays' over the combined: " << ratio);
        CHECK(ratio > 10);
    });
}

// A sphere of small triangles emits as each triangle does. Its triangles near the poles are thin and those near the
// equator wide, and those that a point of the plane sees are about half of them, so the sampling's choice by power and
// its density per unit solid angle are both tested against Lambert's formula, which is exact for the triangles.
TEST_CASE("a Lambertian plane under an emissive sphere of triangles shows its irradiance by each estimator") {
    onEachTracer([](Tracer& t) {
        const EmitterSphere s{{0.62f, 0.1f, 0.42f}, 0.22f, 24};
        PrRenderMesh quad = createQuad(t.f);
        add(t, quad, createGltf(t.f, whiteLambert()), placed({0, 0, 0}, {3, 3, 1}));
        add(t, createSphere(t.f, s.rings), createGltf(t.f, emitter()), placed(s.center, {
            s.radius, s.radius,
            s.radius,
        }));
        double expected = sphereExpected(kCenter, kCenter, &s);
        CAPTURE(expected);
        CHECK(expected > 0.03);
        const PrRenderPathtraceEstimator estimators[] = {
            PrRenderPathtraceEstimator_Combined, PrRenderPathtraceEstimator_Samples, PrRenderPathtraceEstimator_Rays,
        };
        for (PrRenderPathtraceEstimator estimator : estimators) {
            CAPTURE(estimator);
            Estimate residual = residualOf(t.trace(tracedView(t.scene), 1024, estimatorDesc(estimator)), 4,
                sphereExpected, &s);
            CAPTURE(residual.mean);
            CAPTURE(residual.error);
            CHECK(prF64Abs(residual.mean) <= 4 * residual.error + kHalfBias * expected);
        }
    });
}

// Each estimator converges to the same light from each kind of source that the tracer both samples and meets: lights of
// an area, an environment with a bright spot, turned, and an emissive sphere of triangles, over a rough dielectric and
// a rough metal. The combined estimator differs from the samples alone and from the rays alone only by its weights, so
// an image that differs shows weights that do not sum to 1 for some path. The samples alone and the rays alone differ
// only by the densities that they divide by, so an image that differs shows a density that is not the one that the
// strategy samples. Each source hangs off to the side, above the camera's view of the region, where the glossy surfaces
// reflect it. The comparison is of each pixel of the region, so the region's own variation cancels.
TEST_CASE("the combined estimator, the light samples alone and the rays alone agree for each kind of source") {
    onEachTracer([](Tracer& t) {
        PrRenderMesh quad = createQuad(t.f);
        PrRenderMesh sphere = createSphere(t.f, 16);
        PrRenderKhronosPbrMaterial dielectric = prRenderKhronosPbrMaterialDefault();
        dielectric.baseColor = PrColor{0.5f, 0.5f, 0.5f, 1};
        dielectric.metallic = 0;
        dielectric.roughness = 0.4f;
        dielectric.specular = 1;
        PrRenderKhronosPbrMaterial metal = dielectric;
        metal.baseColor = PrColor{1, 0.8f, 0.4f, 1};
        metal.metallic = 1;
        const PrRenderKhronosPbrMaterial surfaces[] = {dielectric, metal};
        const PrVec3 center{0.75f, 0, 1.3f};
        PrVec3 toward = prVec3Normalize(PrVec3{0, 0, 0} - center);
        PrVec3 across = prVec3Normalize(prVec3Cross(toward, PrVec3{0, 1, 0}));
        PrVec3 up = prVec3Cross(across, toward);
        // A spot of about a fortieth of the sphere, turned about z, over a dim even sky.
        PrVec3 spot = prVec3Normalize(PrVec3{0.3f, 0.2f, 0.9f});
        PrRenderEnvironment environment = createEnvironment(t.f, cubeOf(16, [&](PrVec3 d) {
            float c = prF32Max(prVec3Dot(prVec3Normalize(d), spot), 0);
            float v = 0.1f + 4 * prF32Pow(c, 24);
            return PrVec3{v, v, v};
        }));
        float turn = 0.7f;
        PrAffine3 rotation{{{prF32Cos(turn), -prF32Sin(turn), 0, 0}, {prF32Sin(turn), prF32Cos(turn), 0, 0}, {0, 0, 1, 0}}};
        constexpr uint32_t kSources = 6;
        for (uint32_t source = 0; source < kSources; ++source) {
            for (const PrRenderKhronosPbrMaterial& surface : surfaces) {
                CAPTURE(source);
                CAPTURE(surface.metallic);
                t.scene = prRenderSceneCreate(t.f.render);
                prRenderRaySceneDestroy(t.rays);
                REQUIRE(prRenderRaySceneCreate(t.f.render, t.scene, &t.rays) == PrStatus_Ok);
                add(t, quad, createGltf(t.f, surface), placed({0, 0, 0}, {3, 3, 1}));
                if (source < 4) {
                    PrRenderLightDesc light = prRenderLightDescDefault();
                    const PrRenderLightKind kinds[4] = {
                        PrRenderLightKind_Rect, PrRenderLightKind_Disk, PrRenderLightKind_Sphere,
                        PrRenderLightKind_Cylinder,
                    };
                    light.kind = kinds[source];
                    light.intensity = 8;
                    light.position = center;
                    light.direction = toward;
                    light.axes[0] = source == 3 ? up * 0.25f : across * 0.25f;
                    light.axes[1] = up * 0.15f;
                    light.radius = source == 3 ? 0.08f : 0.18f;
                    addLight(t, light);
                } else if (source == 4) {
                    PrRenderKhronosPbrMaterial glow = emitter();
                    glow.emissive = {1, 1, 1};
                    glow.emissiveStrength = 8;
                    add(t, sphere, createGltf(t.f, glow), placed(center, {0.18f, 0.18f, 0.18f}));
                } else {
                    setEnvironment(t.f, t.scene, environment, 1, rotation);
                }
                Image combined = t.trace(tracedView(t.scene), 1024, estimatorDesc(PrRenderPathtraceEstimator_Combined));
                Image samples = t.trace(tracedView(t.scene), 1024, estimatorDesc(PrRenderPathtraceEstimator_Samples));
                Image rays = t.trace(tracedView(t.scene), 1024, estimatorDesc(PrRenderPathtraceEstimator_Rays));
                Estimate level = estimateOf(combined, {kCenter, kCenter}, 6, 1);
                CHECK(level.mean > 0.01);
                const Image* others[2] = {&samples, &rays};
                for (const Image* other : others) {
                    Estimate difference = differenceOf(combined, *other, 6);
                    CAPTURE(level.mean);
                    CAPTURE(difference.mean);
                    CAPTURE(difference.error);
                    CHECK(prF64Abs(difference.mean) <= 4 * difference.error + kHalfBias * level.mean);
                }
                Estimate strategies = differenceOf(samples, rays, 6);
                CAPTURE(strategies.mean);
                CAPTURE(strategies.error);
                CHECK(prF64Abs(strategies.mean) <= 4 * strategies.error + kHalfBias * level.mean);
            }
        }
    });
}

// The variance of an estimate falls as one over its samples, or faster for a stratified sequence: the spread of a
// region that has one value, under a light of an area, at 16, 64 and 256 samples.
TEST_CASE("the variance of a pixel falls at least as one over its samples") {
    onEachTracer([](Tracer& t) {
        PrRenderMesh quad = createQuad(t.f);
        add(t, quad, createGltf(t.f, whiteLambert()), placed({0, 0, 0}, {3, 3, 1}));
        PrRenderLightDesc light = prRenderLightDescDefault();
        light.kind = PrRenderLightKind_Rect;
        light.intensity = 1;
        light.position = {0, 0, 0.5f};
        light.direction = {0, 0, -1};
        light.axes[0] = {2, 0, 0};
        light.axes[1] = {0, 2, 0};
        addLight(t, light);
        setEnvironment(t.f, t.scene, createEvenEnvironment(t.f, {0.3f, 0.3f, 0.3f}));
        double previous = 0;
        const uint32_t counts[] = {16, 64, 256};
        for (uint32_t samples : counts) {
            Image image = t.trace(tracedView(t.scene), samples);
            Estimate estimate = estimateOf(image, {kCenter, kCenter}, 2, 1);
            double variance = estimate.error * estimate.error * 25;
            MESSAGE("samples " << samples << ": variance of a pixel " << variance << ", times the samples " <<
                variance * samples);
            if (previous > 0)
                CHECK(variance <= previous / 4 * 1.5);
            previous = variance;
        }
    });
}

// Each surface's scattering chooses directions by the density that it states: a chi-square test of the counts of
// directions in the bins of the sphere against the density summed over each bin. And the estimator value / density
// integrates the scattering: its mean is the mean of the value at directions chosen evenly over the sphere, which is
// the surface's directional albedo, within the two estimates' errors. The cases are the Khronos model's core and each
// layer, light inside a volume, and OpenPBR's base, coat with fuzz, transmission and thin-walled subsurface.
TEST_CASE("each model's scattering samples the density that it states") {
    for (const TestDevice& device : testDevices()) {
        if ((prGpuDeviceInfo(device.device).features & PrGpuFeatureFlag_Bindless) == 0)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        Fixture f(device);
        PrByteView bytes{kTestPathtraceScatterShaders, sizeof(kTestPathtraceScatterShaders)};
        PrGpuShaderLibrary* library = nullptr;
        REQUIRE(prGpuShaderLibraryCreate(f.device, bytes.data, bytes.size, &library) == PrStatus_Ok);
        PrGpuPipeline samplesPipeline{};
        PrGpuPipeline densitiesPipeline{};
        REQUIRE(prGpuPipelineCreateCompute(f.device, library, "scatterSamples", "test scatter", &samplesPipeline) ==
            PrStatus_Ok);
        REQUIRE(prGpuPipelineCreateCompute(f.device, library, "scatterDensities", "test densities",
            &densitiesPipeline) == PrStatus_Ok);
        constexpr uint32_t kSamples = 1u << 20;
        constexpr uint32_t kCosines = kTestScatterCosineBins;
        constexpr uint32_t kAngles = kTestScatterAngleBins;
        constexpr uint32_t kParts = kTestScatterSubdivisions;
        const float eyeCosines[] = {0.9f, 0.4f};
        for (uint32_t surface = 0; surface < uint32_t(kTestScatterCases); ++surface) {
            for (float eyeCosine : eyeCosines) {
                CAPTURE(surface);
                CAPTURE(eyeCosine);
                TestScatterUniforms uniforms{.surface = surface, .count = kSamples, .eyeCosine = eyeCosine, .seed = 7};
                Array<uint8_t> raw = scatterDispatch(f, samplesPipeline, uniforms,
                    uint64_t(kSamples) * sizeof(ScatterSample));
                const ScatterSample* samples = reinterpret_cast<const ScatterSample*>(raw.data());
                uniforms.count = kCosines * kAngles * kParts * kParts;
                Array<uint8_t> densityBytes = scatterDispatch(f, densitiesPipeline, uniforms, uint64_t(uniforms.count) * 4);
                const float* densities = reinterpret_cast<const float*>(densityBytes.data());

                // The density summed over each bin, by the grid's solid angle, which is even in the cosine and the
                // angle.
                Array<double> expected(kCosines * kAngles);
                double cell = 4 * kPi / double(uniforms.count);
                double total = 0;
                for (uint32_t i = 0; i < uniforms.count; ++i) {
                    uint32_t column = i % (kAngles * kParts);
                    uint32_t row = i / (kAngles * kParts);
                    uint32_t bin = (row / kParts) * kAngles + column / kParts;
                    expected[bin] += double(densities[i]) * cell;
                    total += double(densities[i]) * cell;
                }
                Array<double> counts(kCosines * kAngles);
                uint32_t chosen = 0;
                double weights = 0;
                double weightSquares = 0;
                double evens = 0;
                double evenSquares = 0;
                for (uint32_t i = 0; i < kSamples; ++i) {
                    const ScatterSample& sample = samples[i];
                    double luminance = 0.2126 * double(sample.weight[0]) + 0.7152 * double(sample.weight[1]) +
                        0.0722 * double(sample.weight[2]);
                    double even = 0.2126 * double(sample.even[0]) + 0.7152 * double(sample.even[1]) +
                        0.0722 * double(sample.even[2]);
                    weights += luminance;
                    weightSquares += luminance * luminance;
                    evens += even;
                    evenSquares += even * even;
                    if (!(sample.pdf > 0))
                        continue;
                    ++chosen;
                    double z = prF64Min(prF64Max(double(sample.direction[2]), -1), 0.999999);
                    double angle = prF64Atan2(double(sample.direction[1]), double(sample.direction[0]));
                    if (angle < 0)
                        angle += 2 * kPi;
                    uint32_t row = uint32_t((z + 1) / 2 * kCosines);
                    uint32_t column = uint32_t(angle / (2 * kPi) * kAngles) % kAngles;
                    counts[row * kAngles + column] += 1;
                }
                // Bins expected to hold fewer than 5 samples are pooled into one, as Pearson's test asks.
                double statistic = 0;
                uint32_t degrees = 0;
                double pooledExpected = 0;
                double pooledCount = 0;
                for (uint32_t b = 0; b < kCosines * kAngles; ++b) {
                    double e = expected[b] * kSamples;
                    if (e < 5) {
                        pooledExpected += e;
                        pooledCount += counts[b];
                        continue;
                    }
                    statistic += (counts[b] - e) * (counts[b] - e) / e;
                    ++degrees;
                }
                if (pooledExpected >= 5) {
                    statistic += (pooledCount - pooledExpected) * (pooledCount - pooledExpected) / pooledExpected;
                    ++degrees;
                }
                double tail = chiSquareTail(statistic, double(degrees > 1 ? degrees - 1 : 1));
                double weightMean = weights / kSamples;
                double weightError = prF64Sqrt(prF64Max(weightSquares / kSamples - weightMean * weightMean, 0) / kSamples);
                double evenMean = evens / kSamples;
                double evenError = prF64Sqrt(prF64Max(evenSquares / kSamples - evenMean * evenMean, 0) / kSamples);
                MESSAGE(backend << " case " << surface << " at cosine " << eyeCosine << ": density sums to " << total <<
                    ", chi-square " << statistic << " of " << degrees << " bins, p " << tail << "; albedo " <<
                    weightMean << " +- " << weightError << " sampled, " << evenMean << " +- " << evenError << " evenly");
                // The density integrates to the part of the samples that chose a direction.
                CHECK(total == doctest::Approx(double(chosen) / kSamples).epsilon(0.02));
                CHECK(tail > 1e-4);
                CHECK(prF64Abs(weightMean - evenMean) <= 4 * prF64Sqrt(weightError * weightError + evenError *
                    evenError) + 0.002);
            }
        }
        prGpuDeviceWaitIdle(f.device);
        prGpuPipelineRelease(f.device, samplesPipeline);
        prGpuPipelineRelease(f.device, densitiesPipeline);
        prGpuShaderLibraryDestroy(library);
    }
}

TEST_SUITE_END();
