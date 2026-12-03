// Every page of the render features example, offscreen, as the tests of lib/render compare a scene: a device with the
// slots alone draws the bytes that a device with handles draws, and the visibility buffer draws what the forward
// renderer draws away from geometric edges. Each page is drawn at the time that a capture shows, on each backend that
// the system has a device for, and on the web in a page, on its WebGPU, which has the slots alone.

#include "pr/array.h"
#include "pr/camera.h"
#include "pr/count_of.h"
#include "pr/environment.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/render.h"
#include "pr/render_forward.h"
#include "pr/render_gbuffer.h"
#include "pr/render_pathtrace.h"
#include "pr/render_rays.h"
#include "pr/render_scene.h"
#include "pr/render_trace.h"
#include "pr/render_visbuffer.h"
#include "pr/sort.h"

#include "examples/render_features/features.h"
#include "render_forward_shaders/RenderFeaturesForwardShaders.h"
#include "render_gbuffer_shaders/RenderFeaturesGbufferShaders.h"
#include "render_pathtrace_shaders/RenderFeaturesPathtraceShaders.h"
#include "render_shaders/RenderFeaturesProbeShaders.h"
#include "render_shaders/RenderFeaturesShaders.h"
#include "render_trace_shaders/RenderFeaturesTraceShaders.h"
#include "render_visbuffer_shaders/RenderFeaturesVisbufferShaders.h"
#include "tools/harness/harness_gpu.h"
#if !defined(PR_RENDER_TEST_WEBGPU)
#include "tools/harness/harness_png.h"
#endif
#include "tools/suite/render/tests/render_check.h"

namespace {

using namespace harness;
using namespace pr;
using namespace render_features;

// Returns the frame renderers' passes compiled with the set.
FrameShaders renderFeaturesFrameShaders() {
    return FrameShaders{
        renderFeaturesForwardShaders(), renderFeaturesVisbufferShaders(), renderFeaturesGbufferShaders(),
    };
}

constexpr PrUVec2 kPageExtent{160, 120};

// The least that each object of a page's sweep differs from the one before it (discDifference). On Metal, a page whose
// glTF materials were drawn without their layers differed by 0.0005 at most, and the smallest step of a sweep, from no
// coat to a coat of 0.2 over a rough base, differed by 0.0075.
constexpr float kSweepDifference = 0.005f;

// The most frames that a test waits for the probes page's volume to converge (prRenderProbeVolumeConvergence).
constexpr uint32_t kProbeTimeoutFrames = 400;

// Returns the view of a page from where the example's camera starts, which draws the world's contents beside its
// scene's mesh content, prepared for the volume of its shadow too.
ViewDesc pageView(const World& world, Array<PrRenderContent*>* contents, PrRenderArea* shadow) {
    constexpr float kTilt = 0.4f;
    PrVec3 direction{0, prF32Sin(kTilt), prF32Cos(kTilt)};
    ViewDesc view = viewDescDefault(world.scene);
    view.camera = prCameraLookAt(direction * world.distance + world.target, world.target,
        prCameraPerspective(0.9f, float(kPageExtent.x) / float(kPageExtent.y), 0.1f));
    view.extent = kPageExtent;
    contents->clear();
    worldContents(world, false, contents);
    *shadow = worldShadowArea(world);
    view.contents = Span<PrRenderContent* const>(contents->begin(), contents->count());
    view.areas = Span<const PrRenderArea>(shadow, 1);
    return view;
}

// Returns true if a pixel's channels differ between two images by more than a part of their value.
bool differs(const Image& a, const Image& b, uint32_t i, float part) {
    for (uint32_t channel = 0; channel < 3; ++channel) {
        float x = a.texels[i * 4 + channel];
        float y = b.texels[i * 4 + channel];
        if (prF32Abs(x - y) > part * (0.1f + prF32Max(prF32Abs(x), prF32Abs(y))))
            return true;
    }
    return false;
}

// Returns the pixel of a view that shows a point of the world.
PrVec2 viewPixel(const ViewDesc& view, PrVec3 p) {
    PrMatrix4 m = prMatrix4Concat(&view.camera.view, &view.camera.projection);
    float x = m.m[0][0] * p.x + m.m[1][0] * p.y + m.m[2][0] * p.z + m.m[3][0];
    float y = m.m[0][1] * p.x + m.m[1][1] * p.y + m.m[2][1] * p.z + m.m[3][1];
    float w = m.m[0][3] * p.x + m.m[1][3] * p.y + m.m[2][3] * p.z + m.m[3][3];
    return PrVec2{(x / w * 0.5f + 0.5f) * float(view.extent.x), (0.5f - y / w * 0.5f) * float(view.extent.y)};
}

// Returns how much two pictures of one object differ: over the disc that the middle of a sphere of radius 0.5 about
// `center` covers in a view, inside its outline so that no pixel shows what lies behind it, the mean difference of the
// two pictures' pixels as a part of their mean brightness, with a floor that keeps a dark pair from differing by noise.
float discDifference(const Image& a, const Image& b, const ViewDesc& view, PrVec3 center) {
    PrVec2 middle = viewPixel(view, center);
    float radius = prF32Abs(viewPixel(view, center + PrVec3{0.5f, 0, 0}).x - middle.x) * 0.7f;
    int32_t half = int32_t(radius);
    double differ = 0;
    double bright = 0;
    uint32_t count = 0;
    for (int32_t dy = -half; dy <= half; ++dy) {
        for (int32_t dx = -half; dx <= half; ++dx) {
            int32_t x = int32_t(middle.x) + dx;
            int32_t y = int32_t(middle.y) + dy;
            bool inside = x >= 0 && y >= 0 && x < int32_t(view.extent.x) && y < int32_t(view.extent.y);
            if (!inside || float(dx * dx + dy * dy) > radius * radius)
                continue;
            const float* ta = a.at(uint32_t(x), uint32_t(y));
            const float* tb = b.at(uint32_t(x), uint32_t(y));
            for (uint32_t c = 0; c < 3; ++c) {
                differ += double(prF32Abs(ta[c] - tb[c]));
                bright += 0.5 * double(ta[c] + tb[c]);
            }
            ++count;
        }
    }
    return count != 0 ? float(differ / (bright + 0.02 * count)) : 0;
}

// Returns the part of an image whose pixels differ from its first pixel.
float varied(const Image& image) {
    uint32_t pixels = image.extent.x * image.extent.y;
    uint32_t count = 0;
    for (uint32_t i = 1; i < pixels; ++i) {
        for (uint32_t channel = 0; channel < 3; ++channel) {
            if (image.texels[i * 4 + channel] != image.texels[channel]) {
                ++count;
                break;
            }
        }
    }
    return float(count) / float(pixels);
}

// The textures of a frame that traces the rays page, and the frames that its occlusion accumulates.
struct TraceRun {
    Fixture* f;
    PrRenderTrace* trace;
    PrRenderRayScene* rays;
    const World* world;
    ViewDesc view;
    PrGpuTexture accumulation;
};

// Traces the rays page's views in one frame: Shade with and without the sun's traced shadow, where the device has
// bindless, and Occlusion of `sample` frames before. Writes each view's color to `out`, in that order, or leaves an
// image empty for a view that the device does not trace.
void traceFrame(TraceRun& run, uint32_t sample, Image out[3]) {
    Fixture& f = *run.f;
    f.frame();
    const Fixture::SceneFrame& scene = f.sceneFrame(run.world->scene, &run.view);
    const PrRenderRayFrame* rays = prRenderRaySceneFrame(run.rays, f.graph, scene.contents[0]);
    PrGpuGraphTexture accumulation = prGpuGraphImportTexture(f.graph, run.accumulation, PrGpuAccessFlag_ShaderRead);
    prGpuGraphLeaveTexture(f.graph, accumulation, PrGpuAccessFlag_ShaderRead);
    PrRenderTraceViewDesc views[3];
    for (PrRenderTraceViewDesc& view : views) {
        view = prRenderTraceViewDescDefault();
        view.camera = run.view.camera;
        view.extent = run.view.extent;
    }
    views[1].shadowLight = 0;
    views[2].mode = PrRenderTraceMode_Occlusion;
    views[2].radius = 1;
    views[2].samples = 4;
    views[2].accumulation = accumulation;
    views[2].sample = sample;
    PrRenderTraceDesc desc = prRenderTraceDescDefault();
    desc.rays = rays;
    desc.lights = run.world->scene;
    desc.environment = scene.environment;
    desc.time = scene.time;
    desc.views = views;
    desc.viewCount = 3;
    PrGpuGraphTexture colors[3];
    prRenderTraceAdd(run.trace, f.graph, &desc, colors);
    for (uint32_t i = 0; i < 3; ++i) {
        out[i] = Image{};
        if (colors[i].id != 0)
            f.addRead(colors[i], &out[i]);
    }
    f.record();
}

// Returns the luminance of a pixel.
float luminanceAt(const Image& image, uint32_t i) {
    return 0.2126f * image.texels[i * 4] + 0.7152f * image.texels[i * 4 + 1] + 0.0722f * image.texels[i * 4 + 2];
}

// Writes an image to `<directory>/<name>.png` as 8-bit sRGB, clamped, if the environment names a directory of captures
// (PR_TEST_CAPTURES).
void writeCapture(const Image& image, PrStringView name) {
#if defined(PR_RENDER_TEST_WEBGPU)
    (void)image;
    (void)name;
#else
    PrRawString directory = prEnvironmentVariable("PR_TEST_CAPTURES");
    PrStringView named = prRawStringView(&directory);
    if (named.size != 0 && image.extent.x != 0) {
        String path(named);
        path.append("/");
        path.append(name);
        path.append(".png");
        path.append('\0');
        Array<uint8_t> rgba(image.extent.x * image.extent.y * 4);
        for (uint32_t i = 0; i < image.extent.x * image.extent.y; ++i) {
            for (uint32_t c = 0; c < 3; ++c) {
                float linear = prF32Min(prF32Max(image.texels[i * 4 + c], 0), 1);
                float encoded = linear <= 0.0031308f ? linear * 12.92f : 1.055f * prF32Pow(linear, 1 / 2.4f) - 0.055f;
                rgba[i * 4 + c] = uint8_t(encoded * 255 + 0.5f);
            }
            rgba[i * 4 + 3] = 255;
        }
        harnessWritePng(path.data(), PrPixelView{rgba.data(), size_t(image.extent.x) * 4, image.extent});
    }
    prRawStringReset(&directory);
#endif
}

// Traces `samples` samples of each pixel of a page's view with the path tracer, over frames of 64, and returns the
// mean.
Image tracePage(Fixture& f, PrRenderPathtrace* pathtrace, PrRenderView* traced, const World& world,
        const ViewDesc& view, uint32_t samples) {
    Image image;
    prRenderViewReset(traced);
    for (uint32_t done = 0; done < samples;) {
        f.frame();
        const Fixture::SceneFrame& scene = f.sceneFrame(world.scene, &view);
        PrRenderViewFrameDesc frameDesc = prRenderViewFrameDescDefault();
        frameDesc.camera = view.camera;
        frameDesc.extent = view.extent;
        PrRenderPathtraceViewDesc viewDesc = prRenderPathtraceViewDescDefault();
        viewDesc.frame = prRenderViewFrame(traced, f.graph, &frameDesc);
        viewDesc.samples = samples - done < 64 ? samples - done : 64;
        PrRenderPathtraceDesc desc = prRenderPathtraceDescDefault();
        desc.rays = prRenderRaySceneFrame(world.rays, f.graph, scene.contents[0]);
        desc.lights = world.scene;
        desc.environment = scene.environment;
        desc.time = scene.time;
        desc.views = &viewDesc;
        desc.viewCount = 1;
        PrRenderPathtraceViewResult result{};
        prRenderPathtraceAdd(pathtrace, f.graph, &desc, &result);
        done += viewDesc.samples;
        if (done >= samples)
            f.addRead(result.color, &image);
        f.record();
    }
    return image;
}

// How a rasterizer's image of a page differs from the path tracer's: the mean, the median and the 90th and 99th
// percentiles over the pixels of |L - R| / (R + 0.05), of the luminances L and R, and the mean of (L - R) / (R + 0.05),
// which is below zero where the rasterizer is darker.
struct PageDifference {
    double mean;
    double p50;
    double p90;
    double p99;
    double bias;
};

PageDifference pageDifference(const Image& raster, const Image& reference) {
    uint32_t pixels = raster.extent.x * raster.extent.y;
    Array<double> errors;
    double signedSum = 0;
    for (uint32_t i = 0; i < pixels; ++i) {
        double l = double(luminanceAt(raster, i));
        double r = double(luminanceAt(reference, i));
        errors.push(prF64Abs(l - r) / (r + 0.05));
        signedSum += (l - r) / (r + 0.05);
    }
    // An insertion of each error into its place, which is fast enough for a page of 19,200 pixels on the CPU of a test.
    Array<double> sorted;
    for (double e : errors) {
        uint32_t at = sorted.count();
        sorted.push(e);
        while (at > 0 && sorted[at - 1] > e) {
            sorted[at] = sorted[at - 1];
            --at;
        }
        sorted[at] = e;
    }
    double sum = 0;
    for (double e : errors)
        sum += e;
    PageDifference d{};
    d.mean = sum / pixels;
    d.p50 = sorted[pixels / 2];
    d.p90 = sorted[pixels * 9 / 10];
    d.p99 = sorted[pixels * 99 / 100];
    d.bias = signedSum / pixels;
    return d;
}

// Writes the difference of a rasterizer's image from the reference's to a capture: red where the rasterizer is
// brighter, blue where it is darker, by |L - R| / (R + 0.05) of their luminances, full at 1.
void writeDifference(const Image& raster, const Image& reference, PrStringView name) {
    Image difference;
    difference.extent = reference.extent;
    uint32_t pixels = reference.extent.x * reference.extent.y;
    difference.texels = Array<float>(pixels * 4);
    for (uint32_t i = 0; i < pixels; ++i) {
        float l = luminanceAt(raster, i);
        float r = luminanceAt(reference, i);
        float e = (l - r) / (r + 0.05f);
        difference.texels[i * 4] = prF32Max(e, 0);
        difference.texels[i * 4 + 1] = 0;
        difference.texels[i * 4 + 2] = prF32Max(-e, 0);
        difference.texels[i * 4 + 3] = 1;
    }
    writeCapture(difference, name);
}

// A region of plaster or paint on the probes page, as fractions of the view.
struct PageArea {
    const char* name;
    float x0, y0, x1, y1;
};

constexpr PageArea kProbeAreas[] = {
    {"floor in shade", 0.05f, 0.85f, 0.35f, 0.98f},
    {"red wall", 0.30f, 0.20f, 0.60f, 0.45f},
    {"ceiling", 0.30f, 0.01f, 0.70f, 0.08f},
    {"left wall", 0.01f, 0.20f, 0.12f, 0.60f},
};

// Returns the median of an image's luminance over a region.
double areaMedian(const Image& image, const PageArea& area) {
    Array<double> sorted;
    PrUVec2 extent = image.extent;
    for (uint32_t y = uint32_t(area.y0 * float(extent.y)); y < uint32_t(area.y1 * float(extent.y)); ++y) {
        for (uint32_t x = uint32_t(area.x0 * float(extent.x)); x < uint32_t(area.x1 * float(extent.x)); ++x) {
            double l = double(luminanceAt(image, y * extent.x + x));
            uint32_t at = sorted.count();
            sorted.push(l);
            while (at > 0 && sorted[at - 1] > l) {
                sorted[at] = sorted[at - 1];
                --at;
            }
            sorted[at] = l;
        }
    }
    return sorted[sorted.count() / 2];
}

// Returns the mean of an image's luminance over a region.
double areaMean(const Image& image, const PageArea& area) {
    double sum = 0;
    uint32_t count = 0;
    PrUVec2 extent = image.extent;
    for (uint32_t y = uint32_t(area.y0 * float(extent.y)); y < uint32_t(area.y1 * float(extent.y)); ++y) {
        for (uint32_t x = uint32_t(area.x0 * float(extent.x)); x < uint32_t(area.x1 * float(extent.x)); ++x) {
            sum += double(luminanceAt(image, y * extent.x + x));
            ++count;
        }
    }
    return count != 0 ? sum / count : 0;
}

// Returns the ratio of the medians of the luminance of two images over a region. A median is robust to the rare bright
// samples of a path tracer's paths, which can move the mean of a small region by a factor of two.
double areaRatio(const Image& image, const Image& reference, const PageArea& area) {
    return areaMedian(image, area) / areaMedian(reference, area);
}

// The pixels of an image that a reference image shows in the sun, in the sun's penumbra and in shade, below the top
// fifth of the image, which holds the sky and the far ground. A pixel's luminance is the mean of the 3 by 3 pixels
// about it, which a path tracer's noise moves little. A pixel is in the sun above 0.7 of the reference's sunlit level,
// in the penumbra between 0.3 and 0.7 of it, and in shade below 0.3, where the level is the 90th percentile of the
// reference.
struct SunRegions {
    PrUVec2 extent;
    Array<uint8_t> kind;        // by index of a pixel: 0 for shade, 1 for penumbra, 2 for sun, 3 for one left out
    float level;
};

float smoothedLuminance(const Image& image, uint32_t x, uint32_t y) {
    float sum = 0;
    uint32_t count = 0;
    for (uint32_t dy = y > 0 ? y - 1 : 0; dy <= y + 1 && dy < image.extent.y; ++dy) {
        for (uint32_t dx = x > 0 ? x - 1 : 0; dx <= x + 1 && dx < image.extent.x; ++dx) {
            sum += luminanceAt(image, dy * image.extent.x + dx);
            ++count;
        }
    }
    return sum / float(count);
}

uint8_t sunKind(const SunRegions& regions, const Image& image, uint32_t i) {
    uint32_t x = i % regions.extent.x;
    uint32_t y = i / regions.extent.x;
    if (y < regions.extent.y / 5)
        return 3;
    float l = smoothedLuminance(image, x, y);
    if (l > 0.7f * regions.level)
        return 2;
    return l > 0.3f * regions.level ? 1 : 0;
}

SunRegions sunRegions(const Image& reference) {
    SunRegions regions;
    regions.extent = reference.extent;
    Array<float> sorted;
    for (uint32_t y = reference.extent.y / 5; y < reference.extent.y; ++y) {
        for (uint32_t x = 0; x < reference.extent.x; ++x)
            sorted.push(smoothedLuminance(reference, x, y));
    }
    sortItems(Span<float>(sorted.data(), sorted.count()), [](float a, float b) { return a < b; });
    regions.level = sorted[sorted.count() * 9 / 10];
    uint32_t pixels = reference.extent.x * reference.extent.y;
    for (uint32_t i = 0; i < pixels; ++i)
        regions.kind.push(sunKind(regions, reference, i));
    return regions;
}

// Returns the ratio of the medians of the luminance of two images over the pixels of one kind of `regions`.
double regionRatio(const Image& image, const Image& reference, const SunRegions& regions, uint8_t kind) {
    Array<double> a;
    Array<double> b;
    for (uint32_t i = 0; i < regions.kind.count(); ++i) {
        if (regions.kind[i] != kind)
            continue;
        a.push(double(luminanceAt(image, i)));
        b.push(double(luminanceAt(reference, i)));
    }
    auto median = [](Array<double>& values) {
        for (uint32_t i = 1; i < values.count(); ++i) {
            double v = values[i];
            uint32_t at = i;
            while (at > 0 && values[at - 1] > v) {
                values[at] = values[at - 1];
                --at;
            }
            values[at] = v;
        }
        return values.count() != 0 ? values[values.count() / 2] : 0.0;
    };
    double m = median(b);
    return m > 0 ? median(a) / m : 0;
}

// Returns the part of the pixels that a reference shows in the sun or in shade which an image shows as the same kind.
double regionAgreement(const Image& image, const SunRegions& regions) {
    uint32_t same = 0;
    uint32_t counted = 0;
    for (uint32_t i = 0; i < regions.kind.count(); ++i) {
        if (regions.kind[i] == 1 || regions.kind[i] == 3)
            continue;
        same += sunKind(regions, image, i) == regions.kind[i] ? 1 : 0;
        ++counted;
    }
    return double(same) / double(counted);
}

// Returns the number of pixels of a kind that an image shows by the reference's level.
uint32_t regionCount(const Image& image, const SunRegions& regions, uint8_t kind) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < regions.kind.count(); ++i)
        count += sunKind(regions, image, i) == kind ? 1 : 0;
    return count;
}

} // namespace

TEST_SUITE_BEGIN("render features" * doctest::skip(!gpuTests()));

// Every page draws with the path tracer, through the device's ray queries where it has them and through the scene in
// buffers, and the forward renderer's image of it is compared with the converged path tracer's. The comparison is
// reported, not checked: what differs is the rasterizer's approximations. The terrain, a kind of content that takes no
// part in a ray scene, is missing from the path tracer's pages.
TEST_CASE("every page draws with the path tracer") {
    PrRawString samplesVariable = prEnvironmentVariable("PR_TEST_PATHTRACE_SAMPLES");
    uint64_t referenceSamples = 64;
    PrStringView samplesText = prRawStringView(&samplesVariable);
    if (samplesText.size != 0)
        prU64Parse(samplesText.data, samplesText.size, &referenceSamples, 10);
    prRawStringReset(&samplesVariable);
    bool reported = false;
    for (const TestDevice& device : testDevices()) {
        if ((prGpuDeviceInfo(device.device).features & PrGpuFeatureFlag_Bindless) == 0)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        uint32_t errors = validationErrors(device);
        const PrRenderRayTracing tracings[] = {PrRenderRayTracing_Auto, PrRenderRayTracing_Software};
        for (PrRenderRayTracing tracing : tracings) {
            CAPTURE(int(tracing));
            GpuFixture f(device, renderFeaturesFrameShaders(), {}, tracing);
            PrRenderPathtrace* pathtrace = nullptr;
            REQUIRE(prRenderPathtraceCreate(f.render, renderFeaturesPathtraceShaders(), &pathtrace) == PrStatus_Ok);
            PrRenderView* traced = prRenderViewCreate(f.render);
            bool reports = !reported;
            reported = true;
            if (reports)
                MESSAGE("page | mean | p50 | p90 | p99 | signed mean");
            for (uint32_t index = 0; index < pages().count(); ++index) {
                const Page& page = pages()[index];
                CAPTURE(page.name);
                World world;
                worldCreate(f.render, page, renderFeaturesProbeShaders(), true, &world);
                worldSetTime(f.render, world, kStillTime);
                REQUIRE(world.rays != nullptr);
                Array<PrRenderContent*> contents;
                PrRenderArea shadow{};
                ViewDesc view = pageView(world, &contents, &shadow);
                uint32_t samples = reports ? uint32_t(referenceSamples) : 4;
                Image image = tracePage(f, pathtrace, traced, world, view, samples);
                REQUIRE(image.extent == kPageExtent);
                // A page's terrain takes no part in the ray scene, so its ground is missing.
                if (world.terrain == nullptr)
                    CHECK(varied(image) > 0.2f);
                if (reports) {
                    view.samples = 8;
                    Image forward = f.view(view);
                    PageDifference d = pageDifference(forward, image);
                    MESSAGE(page.name << " | " << d.mean << " | " << d.p50 << " | " << d.p90 << " | " << d.p99 << " | " <<
                        d.bias);
                    writeCapture(image, format("pathtrace-{}", page.name));
                    writeCapture(forward, format("forward-{}", page.name));
                }
                worldDestroy(f.render, &world);
            }
            prGpuDeviceWaitIdle(f.device);
            prRenderViewDestroy(traced);
            prRenderPathtraceDestroy(pathtrace);
        }
        CHECK(validationErrors(device) == errors);
    }
}

TEST_CASE("every page draws alike with slots and with handles, and by every technique") {
    const Array<TestDevice>& devices = testDevices();
    // The forward images of the last device with handles, by page, which the device of its backend with the slots alone
    // draws again.
    Array<Image> handles;
    PrGpuBackend handlesBackend = PrGpuBackend_Default;
    for (const TestDevice& device : devices) {
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        CAPTURE(device.slotsOnly);
        uint32_t errors = validationErrors(device);
        {
            GpuFixture f(device, renderFeaturesFrameShaders());
            bool compared = !f.bindless && device.backend == handlesBackend && handles.count() == pages().count();
            if (f.bindless) {
                handles.clear();
                handlesBackend = device.backend;
            }
            for (uint32_t index = 0; index < pages().count(); ++index) {
                const Page& page = pages()[index];
                CAPTURE(page.name);
                World world;
                worldCreate(f.render, page, renderFeaturesProbeShaders(), false, &world);
                worldSetTime(f.render, world, kStillTime);
                Array<PrRenderContent*> contents;
                PrRenderArea shadow{};
                ViewDesc view = pageView(world, &contents, &shadow);
                Image image = f.view(view);
                REQUIRE(image.extent == kPageExtent);
                // Every page shows something besides its background, and each tier shades it by the same lights.
                CHECK(varied(image) > 0.2f);

                if (compared) {
                    // The tiers round apart where fast math lets each library's compiler (kTierTolerance): on Metal,
                    // openpbr-coat differed by 1.2e-4 at one pixel, and by nothing with fast math off.
                    Difference difference = compare(handles[index], image, kTierTolerance);
                    CAPTURE(difference.largest);
                    CHECK(difference.over == 0);
                }
                if (f.supports(Technique_Visbuffer)) {
                    // A pixel on a geometric edge shows another surface by each technique, which a single-sampled
                    // forward render finds where it differs from the multisampled one. Away from them, the visibility
                    // buffer shades one surface with one function, and differs where a minified texture is filtered at
                    // another level, by its derivatives. The deferred renderer shades from its default layout, which
                    // holds the surface in fewer bits, with the example's toon model stored beside the library's.
                    view.samples = 1;
                    Image single = f.view(view);
                    const Technique others[] = {Technique_Visbuffer, Technique_Gbuffer};
                    for (Technique other : others) {
                        if (!f.supports(other))
                            continue;
                        CAPTURE(int(other));
                        view.technique = other;
                        Image drawn = f.view(view);
                        uint32_t pixels = kPageExtent.x * kPageExtent.y;
                        uint32_t edges = 0;
                        uint32_t over = 0;
                        for (uint32_t i = 0; i < pixels; ++i) {
                            if (differs(image, single, i, 0.02f))
                                ++edges;
                            else if (differs(single, drawn, i, 0.05f))
                                ++over;
                        }
                        CAPTURE(edges);
                        CAPTURE(over);
                        CHECK(over <= (pixels - edges) / 100);
                    }
                    view.technique = Technique_Forward;
                }
                if (world.cells.count() != 0) {
                    // Each object of a page's sweep looks unlike the one before it in its row: the page drawn again
                    // with each object in the material of the one before it differs at each object. So a page cannot
                    // draw one material for every object, as the glTF pages did when every material was drawn by the
                    // core type, which ignores the layers that the pages sweep.
                    PrRenderUpdate* update = prRenderUpdateBegin(f.render, world.scene);
                    for (uint32_t i = 0; i < world.cells.count(); ++i) {
                        if (i % world.columns != 0)
                            prRenderInstanceSetMaterial(update, world.cellInstances[i], 0, world.cellMaterials[i - 1]);
                    }
                    prRenderUpdateCommit(update);
                    view.samples = 4;
                    Image shifted = f.view(view);
                    float least = 1e9f;
                    for (uint32_t i = 0; i < world.cells.count(); ++i) {
                        if (i % world.columns == 0)
                            continue;
                        CAPTURE(i);
                        float difference = discDifference(image, shifted, view, world.cells[i]);
                        CHECK(difference > kSweepDifference);
                        least = prF32Min(least, difference);
                    }
                    if (&device == &devices[0])
                        MESSAGE("sweep of " << page.name << ": each object differs from the one before by " << least);
                }
                if (f.bindless)
                    handles.push(move(image));
                worldDestroy(f.render, &world);
            }
        }
        CHECK(validationErrors(device) == errors);
    }
}

TEST_CASE("the probes page: its volume darkens the room that the walls enclose, alike by every technique") {
    for (const TestDevice& device : testDevices()) {
        if ((prGpuDeviceInfo(device.device).features & PrGpuFeatureFlag_Bindless) == 0)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        uint32_t errors = validationErrors(device);
        {
            GpuFixture f(device, renderFeaturesFrameShaders(), {}, PrRenderRayTracing_Auto);
            World world;
            worldCreate(f.render, pages()[pageNamed("probes")], renderFeaturesProbeShaders(), false, &world);
            REQUIRE(world.volume != nullptr);
            worldSetTime(f.render, world, kStillTime);
            Array<PrRenderContent*> contents;
            PrRenderArea shadow{};
            ViewDesc view = pageView(world, &contents, &shadow);
            view.samples = 1;
            // Each frame updates the volume. A view drawn with it, or without it, is read back.
            auto frame = [&](const ViewDesc* PR_NULLABLE drawn, bool lit, Image* image) {
                f.frame();
                const Fixture::SceneFrame& scene = f.sceneFrame(world.scene, &view);
                const PrRenderProbeFrame* probes = worldProbes(f.render, world, f.graph, scene.contents[0], 1);
                if (drawn != nullptr) {
                    ViewDesc v = *drawn;
                    v.probes = lit ? probes : nullptr;
                    f.addRead(f.addView(v).color, image);
                }
                f.record();
            };
            // The frames run until the volume has converged.
            for (uint32_t i = 0; i < kProbeTimeoutFrames && !prRenderProbeVolumeConvergence(world.volume).converged; ++i)
                frame(nullptr, false, nullptr);
            CHECK(prRenderProbeVolumeConvergence(world.volume).converged);
            Image without;
            frame(&view, false, &without);
            Image with;
            frame(&view, true, &with);
            // The sky lights the room's inside through its walls without the volume, and through the window alone with
            // it, so the floor in shade is much darker: by the path tracer, it is half as bright as without the volume.
            double darker = areaRatio(with, without, kProbeAreas[0]);
            MESSAGE("the probes page's floor in shade with the volume: " << darker << " of its light without it");
            CHECK(darker < 0.6);
            // Every technique reads the same volume.
            const Technique others[] = {Technique_Visbuffer, Technique_Gbuffer};
            for (Technique other : others) {
                if (!f.supports(other))
                    continue;
                CAPTURE(int(other));
                ViewDesc v = view;
                v.technique = other;
                Image drawn;
                frame(&v, true, &drawn);
                uint32_t pixels = kPageExtent.x * kPageExtent.y;
                uint32_t over = 0;
                for (uint32_t i = 0; i < pixels; ++i) {
                    if (differs(with, drawn, i, 0.05f))
                        ++over;
                }
                CAPTURE(over);
                CHECK(over <= pixels / 50);
            }
            worldDestroy(f.render, &world);
        }
        CHECK(validationErrors(device) == errors);
    }
}

// The probes page's forward image with its volume, and without it, against the path tracer's converged image of the
// same lights, which every bounce lights. The page's surfaces are plaster and painted wood of a roughness of 0.9, so
// the light that a region of one reflects is its albedo times its irradiance, and the ratio of a region's mean to the
// reference's is the ratio of the irradiances. The images are linear, before any tone map. The reference has
// PR_TEST_PATHTRACE_SAMPLES samples a pixel, 1024 by default.
//
// The frames run until the volume's measure says that it has converged (prRenderProbeVolumeConvergence). The test
// reports the frames that the shaded regions take to reach 90% of the reference, and each region's ratio once the
// volume has converged. On Metal, the regions in shade reached 90% after 19 frames, and the volume converged after
// about 24, at 0.89 to 1.02 of the reference by the regions' medians, alike by ray queries and in buffers. The left
// wall, which the window's light reaches, is 1.3: the probes spread the window's light over the half-meter cells about
// it.
TEST_CASE("the probes page against the path tracer: the volume converges to the reference's light") {
    PrRawString samplesVariable = prEnvironmentVariable("PR_TEST_PATHTRACE_SAMPLES");
    uint64_t referenceSamples = 1024;
    PrStringView samplesText = prRawStringView(&samplesVariable);
    if (samplesText.size != 0)
        prU64Parse(samplesText.data, samplesText.size, &referenceSamples, 10);
    prRawStringReset(&samplesVariable);
    for (const TestDevice& device : testDevices()) {
        if ((prGpuDeviceInfo(device.device).features & PrGpuFeatureFlag_Bindless) == 0)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        uint32_t errors = validationErrors(device);
        {
            GpuFixture f(device, renderFeaturesFrameShaders(), {}, PrRenderRayTracing_Auto);
            World world;
            worldCreate(f.render, pages()[pageNamed("probes")], renderFeaturesProbeShaders(), true, &world);
            REQUIRE(world.volume != nullptr);
            worldSetTime(f.render, world, kStillTime);
            Array<PrRenderContent*> contents;
            PrRenderArea shadow{};
            ViewDesc view = pageView(world, &contents, &shadow);
            view.samples = 8;
            auto frame = [&](bool lit, Image* image) {
                f.frame();
                const Fixture::SceneFrame& scene = f.sceneFrame(world.scene, &view);
                const PrRenderProbeFrame* probes = worldProbes(f.render, world, f.graph, scene.contents[0], 1);
                if (image != nullptr) {
                    ViewDesc v = view;
                    v.probes = lit ? probes : nullptr;
                    f.addRead(f.addView(v).color, image);
                }
                f.record();
            };
            PrRenderPathtrace* pathtrace = nullptr;
            REQUIRE(prRenderPathtraceCreate(f.render, renderFeaturesPathtraceShaders(), &pathtrace) == PrStatus_Ok);
            PrRenderView* traced = prRenderViewCreate(f.render);
            Image reference = tracePage(f, pathtrace, traced, world, view, uint32_t(referenceSamples));
            prGpuDeviceWaitIdle(f.device);
            prRenderViewDestroy(traced);
            prRenderPathtraceDestroy(pathtrace);
            prRenderProbeVolumeReset(world.volume);

            // Each frame draws the view with the volume, until the volume has converged.
            Image with;
            uint32_t frames = 0;
            uint32_t reached = 0;
            for (; frames < kProbeTimeoutFrames; ++frames) {
                frame(true, &with);
                bool shaded = true;
                for (uint32_t i = 0; i < 3; ++i)
                    shaded = shaded && areaRatio(with, reference, kProbeAreas[i]) >= 0.9;
                if (shaded && reached == 0)
                    reached = frames + 1;
                if (prRenderProbeVolumeConvergence(world.volume).converged)
                    break;
            }
            PrRenderProbeConvergence convergence = prRenderProbeVolumeConvergence(world.volume);
            MESSAGE("the probes page's volume: the shaded regions reached 90% of the reference after " << reached <<
                " frames, and the volume converged after " << frames + 1 << ", at a residual of " <<
                convergence.residual << " over " << convergence.awake << " awake probes");
            CHECK(convergence.converged);
            Image without;
            frame(false, &without);
            frame(true, &with);

            PageDifference lit = pageDifference(with, reference);
            PageDifference unlit = pageDifference(without, reference);
            MESSAGE("probes page against the path tracer at " << referenceSamples << " samples | mean | p50 | p90 | p99 "
                "| signed mean");
            MESSAGE("with the volume | " << lit.mean << " | " << lit.p50 << " | " << lit.p90 << " | " << lit.p99 <<
                " | " << lit.bias);
            MESSAGE("without | " << unlit.mean << " | " << unlit.p50 << " | " << unlit.p90 << " | " << unlit.p99 <<
                " | " << unlit.bias);
            for (uint32_t i = 0; i < countOf(kProbeAreas); ++i) {
                const PageArea& area = kProbeAreas[i];
                double ratio = areaRatio(with, reference, area);
                MESSAGE(doctest::String(area.name) << ": with the volume / reference " << ratio << ", without / " <<
                    "reference " << areaRatio(without, reference, area));
                // The regions in shade are lit by the bounces alone, which the volume holds within 15%.
                if (i < 3) {
                    CHECK(ratio > 0.85);
                    CHECK(ratio < 1.15);
                }
            }
            writeCapture(reference, "probes_reference");
            writeCapture(with, "probes_forward");
            writeCapture(without, "probes_forward_without");
            writeDifference(with, reference, "probes_difference");
            CHECK(lit.mean < unlit.mean);
            worldDestroy(f.render, &world);
        }
        CHECK(validationErrors(device) == errors);
    }
}

// The sun page: a block and a pole on a plain ground under a sky image whose sun is ten thousand times the sky beside
// it. The forward renderer lights it with the sun that prRenderSunFind finds as a directional light, and the image's
// residual, and the path tracer with the whole image. Each region that the reference shows in the sun, in its penumbra
// and in shade is compared by its median, and the regions' pixels are counted. The same image without the split, lit by
// the whole image's harmonics and filtered reflection alone, has no shadow, which the agreement of the regions
// measures. On Metal (M5 Max), the sun and the shade were within 2% of the reference by their medians and 99% of the
// pixels agreed, where the whole image lit the shade 3.4 times as brightly. The penumbra's median was 0.66 of the
// reference's: the shadow map's penumbra is narrower near the pole that casts it.
TEST_CASE("the sun page against the path tracer: an image's sun as a light keeps its shadows") {
    for (const TestDevice& device : testDevices()) {
        if ((prGpuDeviceInfo(device.device).features & PrGpuFeatureFlag_Bindless) == 0)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        uint32_t errors = validationErrors(device);
        {
            GpuFixture f(device, renderFeaturesFrameShaders(), {}, PrRenderRayTracing_Auto);
            World world;
            worldCreate(f.render, pages()[pageNamed("sun")], renderFeaturesProbeShaders(), true, &world);
            REQUIRE(world.lit.id != 0);
            worldSetTime(f.render, world, kStillTime);
            Array<PrRenderContent*> contents;
            PrRenderArea shadow{};
            ViewDesc view = pageView(world, &contents, &shadow);
            view.extent = {320, 240};
            PrRenderPathtrace* pathtrace = nullptr;
            REQUIRE(prRenderPathtraceCreate(f.render, renderFeaturesPathtraceShaders(), &pathtrace) == PrStatus_Ok);
            PrRenderView* traced = prRenderViewCreate(f.render);
            Image reference = tracePage(f, pathtrace, traced, world, view, 512);
            prGpuDeviceWaitIdle(f.device);
            prRenderViewDestroy(traced);
            prRenderPathtraceDestroy(pathtrace);

            PrRenderFrameEnvironment residual = worldEnvironment(f.render, world);
            ViewDesc split = view;
            split.lights = worldLights(world);
            split.environment = &residual;
            Image lit = f.view(split);
            Image whole = f.view(view);
            SunRegions regions = sunRegions(reference);
            const char* names[3] = {"shade", "penumbra", "sun"};
            for (uint8_t kind = 0; kind < 3; ++kind) {
                MESSAGE("sun page, " << doctest::String(names[kind]) << ": " <<
                    regionCount(reference, regions, kind) << " pixels of "
                    "the reference, " << regionCount(lit, regions, kind) << " split, median / reference " <<
                    regionRatio(lit, reference, regions, kind) << " split, " << regionRatio(whole, reference, regions,
                        kind) << " whole");
            }
            double agreement = regionAgreement(lit, regions);
            MESSAGE("sun page: " << agreement << " of the pixels in sun or shade agree split, " <<
                regionAgreement(whole, regions) << " whole");
            double sun = regionRatio(lit, reference, regions, 2);
            double shade = regionRatio(lit, reference, regions, 0);
            CHECK(sun > 0.95);
            CHECK(sun < 1.05);
            CHECK(shade > 0.8);
            CHECK(shade < 1.25);
            CHECK(agreement > 0.97);
            // The penumbra covers as many pixels as the reference's, to within its edge's pixels.
            double penumbra = double(regionCount(lit, regions, 1)) / double(regionCount(reference, regions, 1));
            CHECK(penumbra > 0.6);
            CHECK(penumbra < 1.6);
            writeCapture(reference, "sun_reference");
            writeCapture(lit, "sun_forward");
            writeCapture(whole, "sun_forward_whole");
            writeDifference(lit, reference, "sun_difference");
            worldDestroy(f.render, &world);
        }
        CHECK(validationErrors(device) == errors);
    }
}

// The sun's room: the room of the probes page under the sun page's sky, whose window a screen of masked bars crosses.
// The sun lays a striped patch on the floor, which the shadow map cuts by the bars' alpha as the path tracer does, and
// the probe volume carries the patch's light to the ceiling and the walls. The test then makes the screen a blended
// sheet that covers half of each point, which stops half of the sun in both. The images are linear, with the
// reference's 1024 samples a pixel.
//
// The volume's light is noisy from one update to the next: the rays of every probe turn together, and a probe's rays
// meet a patch of bars by chance. So the volume runs a fixed number of frames, and the image is the mean of the last
// kRoomMeanFrames of them. Each region of plaster in shade is compared by its mean and by its median. On Metal (M5
// Max), the regions were 1.19 to 1.31 times the reference behind the bars, and 1.00 to 1.12 behind the sheet. The patch
// was 1.10 behind the bars and 1.03 behind the sheet. Before a probe moved only away from a face too near it, every
// probe of the room drifted from its place, and the regions were 1.24 to 1.42 behind the bars and 1.11 to 1.25 behind
// the sheet.
TEST_CASE("the sun's room against the path tracer: the patch through a screen, and its bounce") {
    const PageArea areas[] = {
        {"floor in shade", 0.05f, 0.85f, 0.30f, 0.98f},
        {"ceiling", 0.30f, 0.12f, 0.70f, 0.20f},
        {"back wall", 0.30f, 0.25f, 0.60f, 0.45f},
    };
    constexpr PrUVec2 kRoomExtent{320, 240};
    constexpr uint32_t kRoomFrames = 200;
    constexpr uint32_t kRoomMeanFrames = 32;
    for (const TestDevice& device : testDevices()) {
        if ((prGpuDeviceInfo(device.device).features & PrGpuFeatureFlag_Bindless) == 0)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        uint32_t errors = validationErrors(device);
        const char* screens[2] = {"masked bars", "blended sheet"};
        for (uint32_t pass = 0; pass < 2; ++pass) {
            CAPTURE(pass);
            GpuFixture f(device, renderFeaturesFrameShaders(), {}, PrRenderRayTracing_Auto);
            World world;
            worldCreate(f.render, pages()[pageNamed("sun-room")], renderFeaturesProbeShaders(), true, &world);
            REQUIRE(world.volume != nullptr);
            REQUIRE(world.lit.id != 0);
            if (pass == 1) {
                PrRenderKhronosPbrMaterial sheet = prRenderKhronosPbrMaterialDefault();
                sheet.baseColor = {0.3f, 0.3f, 0.3f, 0.5f};
                sheet.metallic = 0;
                sheet.alphaMode = PrRenderAlphaMode_Blend;
                sheet.flags = PrRenderMaterialFlag_DoubleSided;
                PrRenderMaterial material = prRenderMaterialCreate(f.render);
                prRenderMaterialSetKhronosPbr(f.render, material, &sheet);
                world.materials.push(material);
                PrRenderUpdate* update = prRenderUpdateBegin(f.render, world.scene);
                prRenderInstanceSetMaterial(update, world.screen, 0, material);
                prRenderUpdateCommit(update);
            }
            worldSetTime(f.render, world, kStillTime);
            Array<PrRenderContent*> contents;
            PrRenderArea shadow{};
            ViewDesc view = pageView(world, &contents, &shadow);
            view.extent = kRoomExtent;
            view.samples = 8;
            PrRenderPathtrace* pathtrace = nullptr;
            REQUIRE(prRenderPathtraceCreate(f.render, renderFeaturesPathtraceShaders(), &pathtrace) == PrStatus_Ok);
            PrRenderView* traced = prRenderViewCreate(f.render);
            Image reference = tracePage(f, pathtrace, traced, world, view, 1024);
            prGpuDeviceWaitIdle(f.device);
            prRenderViewDestroy(traced);
            prRenderPathtraceDestroy(pathtrace);
            Image lit;
            for (uint32_t frame = 0; frame < kRoomFrames + kRoomMeanFrames; ++frame) {
                f.frame();
                const Fixture::SceneFrame& scene = f.sceneFrame(world.scene, &view);
                const PrRenderProbeFrame* probes = worldProbes(f.render, world, f.graph, scene.contents[0], 1);
                PrRenderFrameEnvironment residual = worldEnvironment(f.render, world);
                ViewDesc v = view;
                v.probes = probes;
                v.lights = worldLights(world);
                v.environment = &residual;
                // The frames that settle the probes are not read.
                ViewTextures textures = f.addView(v);
                Image drawn;
                if (frame >= kRoomFrames)
                    f.addRead(textures.color, &drawn);
                f.record();
                if (frame < kRoomFrames)
                    continue;
                if (lit.texels.count() == 0) {
                    lit = drawn;
                    continue;
                }
                for (uint32_t i = 0; i < lit.texels.count(); ++i)
                    lit.texels[i] += drawn.texels[i];
            }
            for (float& texel : lit.texels)
                texel /= float(kRoomMeanFrames);
            SunRegions regions = sunRegions(reference);
            double patch = regionRatio(lit, reference, regions, 2);
            double agreement = regionAgreement(lit, regions);
            MESSAGE("sun's room, " << doctest::String(screens[pass]) << ": the patch / reference " << patch << ", " <<
                agreement << " of the pixels agree, " << regionCount(lit, regions, 2) << " pixels in the sun against " <<
                regionCount(reference, regions, 2));
            for (const PageArea& area : areas) {
                double mean = areaMean(lit, area) / areaMean(reference, area);
                double median = areaRatio(lit, reference, area);
                MESSAGE("  " << doctest::String(area.name) << ": mean / reference " << mean << ", median / reference " <<
                    median);
                CHECK(mean > 0.85);
                CHECK(mean < 1.35);
                CHECK(median > 0.85);
                CHECK(median < 1.35);
            }
            CHECK(patch > 0.9);
            CHECK(patch < 1.15);
            CHECK(agreement > 0.95);
            writeCapture(reference, format("sun_room_reference_{}", pass));
            writeCapture(lit, format("sun_room_{}", pass));
            worldDestroy(f.render, &world);
        }
        CHECK(validationErrors(device) == errors);
    }
}

TEST_CASE("two views of the terrain in one frame draw it at the detail of each") {
    onEachDevice([](Fixture& f) {
        World world;
        worldCreate(f.render, pages()[pageNamed("terrain")], renderFeaturesProbeShaders(), false, &world);
        worldSetTime(f.render, world, kStillTime);
        // One view near the ground and one far above it, of one scene, drawn by one renderer in one frame.
        Array<PrRenderContent*> contents;
        PrRenderArea shadow{};
        ViewDesc near = pageView(world, &contents, &shadow);
        near.samples = 1;
        near.camera = prCameraLookAt({0, 1.5f, 3}, {0, 0.3f, 0},
            prCameraPerspective(0.9f, float(kPageExtent.x) / float(kPageExtent.y), 0.1f));
        ViewDesc far = near;
        far.camera = prCameraLookAt({0, 18, 14}, {0, 0, 0},
            prCameraPerspective(0.9f, float(kPageExtent.x) / float(kPageExtent.y), 0.1f));
        for (Technique technique : techniques(f)) {
            CAPTURE(int(technique));
            near.technique = technique;
            far.technique = technique;
            const ViewDesc views[] = {near, far};
            Array<Image> images;
            f.views(Span<const ViewDesc>(views, 2), &images);
            // The renderer selects for the shadow's view first, and then for each view in order.
            Span<const TerrainSelection> selections = terrainSelections(world.terrain);
            REQUIRE(selections.count() == 3);
            const TerrainSelection& nearSelection = selections[1];
            const TerrainSelection& farSelection = selections[2];
            CAPTURE(nearSelection.patches);
            CAPTURE(nearSelection.triangles);
            CAPTURE(farSelection.patches);
            CAPTURE(farSelection.triangles);
            // The far view sees more of the square, and draws each of its patches more coarsely.
            CHECK(farSelection.patches > nearSelection.patches);
            CHECK(nearSelection.triangles / nearSelection.patches >
                4 * (farSelection.triangles / farSelection.patches));
            // Both show the terrain, which the sky does not cover, at their centers.
            for (const Image& image : images)
                CHECK(image.at(kPageExtent.x / 2, kPageExtent.y / 2)[1] < 1);
        }
        worldDestroy(f.render, &world);
    }, renderFeaturesFrameShaders());
}

TEST_CASE("the rays page traced: the forward renderer's surfaces, its shadows, and occlusion that converges") {
    for (const TestDevice& device : testDevices()) {
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        CAPTURE(device.slotsOnly);
        uint32_t errors = validationErrors(device);
        {
            GpuFixture f(device, renderFeaturesFrameShaders(), {}, PrRenderRayTracing_Auto);
            World world;
            worldCreate(f.render, pages()[pageNamed("rays")], renderFeaturesProbeShaders(), false, &world);
            worldSetTime(f.render, world, kStillTime);
            Array<PrRenderContent*> contents;
            PrRenderArea shadow{};
            ViewDesc view = pageView(world, &contents, &shadow);
            TraceRun run{.f = &f, .world = &world, .view = view};
            REQUIRE(prRenderRaySceneCreate(f.render, world.scene, &run.rays) == PrStatus_Ok);
            REQUIRE(prRenderTraceCreate(f.render, renderFeaturesTraceShaders(), &run.trace) == PrStatus_Ok);
            PrGpuTextureDesc accumulationDesc = prGpuTextureDesc2d(PrGpuFormat_R32F, kPageExtent,
                PrGpuTextureUsageFlag_Storage | PrGpuTextureUsageFlag_Sampled);
            REQUIRE(prGpuTextureCreate(f.device, &accumulationDesc, &run.accumulation) == PrStatus_Ok);
            bool hardware = (prGpuDeviceInfo(f.device).features & PrGpuFeatureFlag_RayQuery) != 0;
            String tag(backend);
            tag.append(f.bindless ? (hardware ? "_hardware" : "_software") : "_slots");

            // The forward renderer's pictures: of four samples and of one, without shadows and with the shadow map.
            view.shadows = false;
            Image forward = f.view(view);
            view.samples = 1;
            Image single = f.view(view);
            view.shadows = true;
            Image shadowed = f.view(view);
            Image traced[3];
            traceFrame(run, 0, traced);
            uint32_t pixels = kPageExtent.x * kPageExtent.y;
            if (f.bindless) {
                // (a) A ray through each pixel's center meets the surface that the pixel shows, and shades it with its
                // material in the sun. Away from geometric edges, which a single-sampled forward picture finds where it
                // differs from the multisampled one, the two differ only where a texture is filtered at another level:
                // by the ray's differentials, and by a quad's differences of the forward renderer's.
                uint32_t edges = 0;
                uint32_t over = 0;
                for (uint32_t i = 0; i < pixels; ++i) {
                    if (differs(forward, single, i, 0.02f))
                        ++edges;
                    else if (differs(single, traced[0], i, 0.05f))
                        ++over;
                }
                CAPTURE(edges);
                CAPTURE(over);
                CHECK(over <= (pixels - edges) / 100);
                MESSAGE(tag.view(), ": surfaces differ from the forward renderer's at ", over, " of ", pixels - edges,
                    " pixels away from ", edges, " on edges");

                // (c) The sun's traced shadow, as the part of its light that reaches a pixel, against the shadow map's,
                // where both renderers light the pixel by the sun and away from the penumbra: a pixel whose neighbors
                // within two pixels are all in the traced shadow or all out of it.
                Array<float> traceVisible(pixels);
                Array<float> mapVisible(pixels);
                Array<bool> lit(pixels);
                for (uint32_t i = 0; i < pixels; ++i) {
                    float open = luminanceAt(traced[0], i);
                    float bare = luminanceAt(single, i);
                    lit[i] = open > 0.02f && bare > 0.02f;
                    traceVisible[i] = lit[i] ? luminanceAt(traced[1], i) / open : 0;
                    mapVisible[i] = lit[i] ? luminanceAt(shadowed, i) / bare : 0;
                }
                uint32_t compared = 0;
                uint32_t disagree = 0;
                uint32_t inShadow = 0;
                for (uint32_t y = 2; y + 2 < kPageExtent.y; ++y) {
                    for (uint32_t x = 2; x + 2 < kPageExtent.x; ++x) {
                        uint32_t i = y * kPageExtent.x + x;
                        if (!lit[i])
                            continue;
                        bool shadowedHere = traceVisible[i] < 0.5f;
                        bool interior = true;
                        for (int dy = -2; dy <= 2 && interior; ++dy) {
                            for (int dx = -2; dx <= 2 && interior; ++dx) {
                                uint32_t j = uint32_t(int(i) + dy * int(kPageExtent.x) + dx);
                                interior = lit[j] && (traceVisible[j] < 0.5f) == shadowedHere;
                            }
                        }
                        if (!interior)
                            continue;
                        ++compared;
                        inShadow += shadowedHere ? 1 : 0;
                        if ((mapVisible[i] < 0.5f) != shadowedHere)
                            ++disagree;
                    }
                }
                CAPTURE(compared);
                CAPTURE(disagree);
                CHECK(inShadow > compared / 50);
                CHECK(disagree <= compared / 100);
                MESSAGE(tag.view(), ": the traced and the mapped shadow disagree at ", disagree, " of ", compared,
                    " pixels away from the penumbra, ", inShadow, " of them in shadow");
                writeCapture(forward, String("rays_forward_").append(tag.view()).view());
                writeCapture(traced[0], String("rays_traced_").append(tag.view()).view());
                writeCapture(shadowed, String("rays_forward_shadows_").append(tag.view()).view());
                writeCapture(traced[1], String("rays_traced_shadows_").append(tag.view()).view());
            }

            // (b) Occlusion within a meter, accumulated over frames. The ground far from everything is open to the
            // whole hemisphere, which no ray of it meets, and corners are closed. Each frame moves the mean less.
            Image first = traced[2];
            Image last = first;
            float firstChange = 0;
            float lastChange = 0;
            constexpr uint32_t kFrames = 32;
            for (uint32_t sample = 1; sample < kFrames; ++sample) {
                Image previous = last;
                traceFrame(run, sample, traced);
                last = traced[2];
                Difference change = compare(previous, last, 1);
                if (sample == 1)
                    firstChange = float(change.mean);
                lastChange = float(change.mean);
            }
            uint32_t open = 0;
            uint32_t closed = 0;
            for (uint32_t i = 0; i < pixels; ++i) {
                open += last.texels[i * 4] == 1 ? 1 : 0;
                closed += last.texels[i * 4] < 0.6f ? 1 : 0;
            }
            CAPTURE(open);
            CAPTURE(closed);
            CAPTURE(firstChange);
            CAPTURE(lastChange);
            CHECK(open > pixels / 10);
            CHECK(closed > pixels / 100);
            CHECK(lastChange < firstChange / 4);
            MESSAGE(tag.view(), ": occlusion over ", kFrames, " frames: ", open, " pixels open, ", closed,
                " mostly closed, the mean moving by ", firstChange, " in the second frame and ", lastChange, " in the last");
            writeCapture(first, String("rays_occlusion_first_").append(tag.view()).view());
            writeCapture(last, String("rays_occlusion_").append(tag.view()).view());

            prGpuDeviceWaitIdle(f.device);
            prGpuTextureRelease(f.device, run.accumulation);
            prRenderTraceDestroy(run.trace);
            prRenderRaySceneDestroy(run.rays);
            worldDestroy(f.render, &world);
        }
        CHECK(validationErrors(device) == errors);
    }
}

TEST_SUITE_END();
