#include "pr/array.h"
#include "pr/atomic.h"
#include "pr/color_space.h"
#include "pr/count_of.h"
#include "pr/draw_cpu.h"
#include "pr/draw_filter.h"
#include "pr/draw_fragment.h"
#include "pr/draw_fragment_reference.h"
#include "pr/draw_glyph_backend.h"
#include "pr/draw_list.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/span.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"
#include "pr/vec.h"

#include "tools/harness/harness_gpu.h"
#include "tools/harness/harness_textures.h"
#include "tools/harness/test_files.h"
#include "tools/harness/test_gpu.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestDrawFragmentCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

// Runs `test` with a device of the platform's GPU on each binding tier that the platform has (pr/gpu.h): a device with
// bindless where the GPU has it, and a device of slots alone where the backend makes one
// (PrGpuDeviceOptions::withheldFeatures). A GPU without bindless, such as the iOS simulator's, runs the test once, on
// its slots.
template <typename Test>
void onEachTier(Test test) {
    const bool tiers[] = {false, true};
    REQUIRE(testGpuDevice() != nullptr);
    for (bool withoutBindless : tiers) {
        PrGpuDevice* device = testGpuDevice(withoutBindless);
        if (device == nullptr)
            continue;
        bool bindless = (prGpuDeviceInfo(device).features & PrGpuFeatureFlag_Bindless) != 0;
        // The device is of the other tier, which the other run covers.
        if (bindless == withoutBindless)
            continue;
        CAPTURE(bindless);
        test(device);
    }
}

// Creates the renderer on the device, which takes the reference paths that `reference` names.
PrDrawRenderer* createRenderer(PrGpuDevice* device, const PrDrawFragmentOptions* PR_NULLABLE options = nullptr,
        PrDrawFragmentReferenceFlags reference = 0) {
    PrDrawRenderer* renderer = nullptr;
    REQUIRE(prDrawFragmentCreate(device, options, &renderer) == PrStatus_Ok);
    if (reference != 0)
        prDrawFragmentSetReference(renderer, reference);
    return renderer;
}

// Begins a pass over the color attachment of `desc`, which rests in the accesses of shader reads, as the renderer's
// textures do.
PrGpuPass* beginPass(PrGpuCommands* commands, const PrGpuPassDesc* desc) {
    prGpuCommandsTextureBarrier(commands, desc->color[0].texture, PrGpuSubresources{}, PrGpuAccessFlag_ShaderRead,
        PrGpuAccessFlag_ColorAttachment);
    return prGpuPassBegin(commands, desc);
}

// Ends the pass, and returns its color attachment to the accesses of shader reads.
void endPass(PrGpuPass* pass, const PrGpuPassDesc* desc) {
    PrGpuCommands* commands = prGpuPassCommands(pass);
    prGpuPassEnd(pass);
    prGpuCommandsTextureBarrier(commands, desc->color[0].texture, PrGpuSubresources{},
        PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_ShaderRead);
}

// Copies all of `from` into `to` at its origin. Both rest in the accesses of shader reads.
void copyTexture(PrGpuCommands* commands, PrGpuTexture from, PrGpuTexture to) {
    PrGpuSubresources all{};
    PrUVec2 extent = prGpuTextureExtent(prGpuCommandsDevice(commands), from);
    PrGpuTextureRegion region = prGpuTextureRegion2d(PrUVec2{0, 0}, extent);
    prGpuCommandsTextureBarrier(commands, from, all, PrGpuAccessFlag_ShaderRead, PrGpuAccessFlag_CopyRead);
    prGpuCommandsTextureBarrier(commands, to, all, PrGpuAccessFlag_ShaderRead, PrGpuAccessFlag_CopyWrite);
    prGpuCommandsCopyTexture(commands, from, &region, to, &region);
    prGpuCommandsTextureBarrier(commands, from, all, PrGpuAccessFlag_CopyRead, PrGpuAccessFlag_ShaderRead);
    prGpuCommandsTextureBarrier(commands, to, all, PrGpuAccessFlag_CopyWrite, PrGpuAccessFlag_ShaderRead);
}

// Returns the largest difference between two renders in any channel of any pixel.
uint32_t maxChannelDifference(const Array<uint8_t>& a, const Array<uint8_t>& b) {
    REQUIRE(a.count() == b.count());
    uint32_t most = 0;
    for (uint32_t i = 0; i < a.count(); ++i) {
        uint32_t d = a[i] > b[i] ? uint32_t(a[i] - b[i]) : uint32_t(b[i] - a[i]);
        most = d > most ? d : most;
    }
    return most;
}

// Returns the default options with `paths`.
PrDrawFragmentOptions optionsOf(PrDrawFragmentPaths paths) {
    PrDrawFragmentOptions options = prDrawFragmentOptionsDefault();
    options.paths = paths;
    return options;
}

// A renderer on a device, which takes the reference paths that `reference` names, a target that it renders into, and
// the texture cache on the device that realizes the images of its lists. A second renderer of the same options and
// reference paths also draws every instance with the general pipeline (PrDrawFragmentReferenceFlag_GeneralPipeline)
// over every pixel of its quad (PrDrawFragmentReferenceFlag_WholeQuads), and every layer in a texture and a pass of its
// own (PrDrawFragmentReferenceFlag_OwnLayers), and each render checks that the two render the same pixels.
struct Device {
    PrGpuDevice* gpuDevice;
    PrDrawRenderer* renderer = nullptr;
    PrDrawRenderer* general = nullptr;
    PrTextureCache* textures = nullptr;
    PrGpuTexture texture{};
    PrDrawFrame* frame = nullptr;
    PrDrawFrame* generalFrame = nullptr;
    const PrDrawBeneath* beneath = nullptr;     // what lies beneath each render, or null for transparency
    uint32_t width;
    uint32_t height;

    Device(PrGpuDevice* device, uint32_t w, uint32_t h, PrDrawFragmentPaths paths = PrDrawFragmentPaths_Tessellate,
            PrDrawFragmentReferenceFlags reference = 0) : Device(device, w, h, optionsOf(paths), reference) {}

    Device(PrGpuDevice* device, uint32_t w, uint32_t h, PrDrawFragmentOptions options,
            PrDrawFragmentReferenceFlags reference = 0) : gpuDevice(device), width(w), height(h) {
        renderer = createRenderer(gpuDevice, &options, reference);
        general = createRenderer(gpuDevice, &options, reference | PrDrawFragmentReferenceFlag_GeneralPipeline |
            PrDrawFragmentReferenceFlag_WholeQuads | PrDrawFragmentReferenceFlag_OwnLayers);
        textures = harnessTextureCacheCreate(gpuDevice);
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8), PrUVec2{w, h},
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        REQUIRE(prGpuTextureCreate(gpuDevice, &desc, &texture) == PrStatus_Ok);
    }

    ~Device() {
        prDrawFrameDestroy(frame);
        prDrawFrameDestroy(generalFrame);
        prDrawRendererDestroy(renderer);
        prDrawRendererDestroy(general);
        prTextureCacheDestroy(textures);
        prGpuTextureRelease(gpuDevice, texture);
    }

    // Prepares and encodes the list in a pass over the texture, then reads the texture back. Renders it again with the
    // general pipeline alone over whole quads, and checks that every pixel is the same to within a level: a compiler
    // may round the same arithmetic apart in different entry points. A test that destroys `frame` starts both
    // renderers' frames anew.
    Array<uint8_t> render(const PrDrawList* list) {
        if (frame == nullptr) {
            frame = prDrawFrameCreate(renderer);
            prDrawFrameDestroy(generalFrame);
            generalFrame = prDrawFrameCreate(general);
        }
        Array<uint8_t> pixels = renderFrame(frame, list);
        Array<uint8_t> generalPixels = renderFrame(generalFrame, list);
        CHECK(maxChannelDifference(pixels, generalPixels) <= 1);
        return pixels;
    }

    // Prepares and encodes the list in the frame, in a pass over the texture, then reads the texture back.
    Array<uint8_t> renderFrame(PrDrawFrame* into, const PrDrawList* list) {
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(gpuDevice, nullptr, &commands));
        PrDrawTarget prepared{
            .extent = prGpuTextureExtent(gpuDevice, texture),
            .format = PrPixelFormat_Rgba8,
            .commands = commands,
            .beneath = beneath,
        };
        REQUIRE(prDrawFramePrepare(into, list, &prepared) == PrStatus_Ok);
        PrGpuPassDesc desc = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
        PrGpuPass* pass = beginPass(commands, &desc);
        prDrawFrameRender(into, pass, PrIVec2{0, 0});
        endPass(pass, &desc);
        gpuSubmitAndWait(commands);
        Array<uint8_t> pixels(size_t(width) * height * 4);
        PrPixels out{pixels.data(), size_t(width) * 4, {width, height}};
        gpuTextureRead(gpuDevice, texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, out);
        return pixels;
    }

    // Returns the counts of the work that the last render's prepare produced.
    PrDrawStats stats() const {
        return prDrawFrameStats(frame);
    }
};

// Returns the list rendered by the cpu backend onto transparent pixels, on the tests' memory device
// (harnessMemoryDevice). A test compares the device's render with the result.
Array<uint8_t> cpuRender(const PrDrawList* list, uint32_t width, uint32_t height) {
    Array<uint8_t> pixels(size_t(width) * height * 4);
    PrDrawCpuOptions options = prDrawCpuOptionsDefault();
    PrDrawRenderer* renderer = prDrawCpuCreate(harnessMemoryDevice(), &options);
    PrPixels into{pixels.data(), size_t(width) * 4, {width, height}};
    REQUIRE(prDrawRendererRenderPixels(renderer, list, into, PrPixelFormat_Rgba8) == PrStatus_Ok);
    prDrawRendererDestroy(renderer);
    return pixels;
}

// Returns the number of pixels of `pixels`, `width` wide, that hold color outside `bounds` rounded out to pixels.
uint32_t drawnOutside(const Array<uint8_t>& pixels, uint32_t width, PrRect bounds) {
    PrIRect box = prIRectRoundOut(bounds);
    uint32_t outside = 0;
    for (uint32_t i = 0; i < pixels.count() / 4; ++i) {
        int32_t x = int32_t(i % width);
        int32_t y = int32_t(i / width);
        const uint8_t* p = pixels.data() + size_t(i) * 4;
        bool drawn = (p[0] | p[1] | p[2] | p[3]) != 0;
        if (drawn && !(x >= box.left && x < box.right && y >= box.top && y < box.bottom))
            ++outside;
    }
    return outside;
}

// Returns the largest channel of the pixels of `pixels`, `width` wide, that lie within two pixels inside the edges of
// `bounds`, rounded out to pixels. A list's bounds reach a unit past what its commands cover, for antialiasing, so the
// band holds the last pixels that a blur cut at the bounds draws.
uint8_t edgeLevel(const Array<uint8_t>& pixels, uint32_t width, PrRect bounds) {
    PrIRect box = prIRectRoundOut(bounds);
    PrIRect inner = prIRectRoundOut(PrRect{bounds.left + 2, bounds.top + 2, bounds.right - 2, bounds.bottom - 2});
    uint8_t level = 0;
    for (uint32_t i = 0; i < pixels.count() / 4; ++i) {
        int32_t x = int32_t(i % width);
        int32_t y = int32_t(i / width);
        bool edge = x >= box.left && x < box.right && y >= box.top && y < box.bottom &&
            !(x >= inner.left && x < inner.right && y >= inner.top && y < inner.bottom);
        for (uint32_t k = 0; k < 4 && edge; ++k)
            level = max(level, pixels.data()[size_t(i) * 4 + k]);
    }
    return level;
}

// Returns a source of `rect` of the image's texels in `textures`, with every mip level for Mipmap sampling.
PrDrawSource imageIn(PrTextureCache* textures, const PrTextureSource* image, PrRect rect,
        PrDrawSampling sampling = PrDrawSampling_Linear) {
    bool levels = (sampling & PrDrawSamplingFlag_Kind) == PrDrawSampling_Mipmap;
    return harnessImageSource(textures, image, rect, levels ? PrTextureCacheFlag_Levels : 0);
}

double inked(const Array<uint8_t>& pixels) {
    double sum = 0;
    for (uint32_t i = 3; i < pixels.count(); i += 4)
        sum += pixels[i] / 255.0;
    return sum;
}

// Returns the fraction of pixels whose channels differ by more than `tolerance`.
double fractionDiffering(const Array<uint8_t>& a, const Array<uint8_t>& b, int tolerance) {
    uint32_t differing = 0;
    for (uint32_t i = 0; i < a.count(); i += 4) {
        for (uint32_t k = 0; k < 4; ++k) {
            if (absDifference(a[i + k], b[i + k]) > tolerance) {
                ++differing;
                break;
            }
        }
    }
    return double(differing) / double(a.count() / 4);
}

// Returns `pixels`, `width` pixels wide, with each pixel the mean of the 7 by 7 around it that lie in the image.
Array<uint8_t> neighborhoodMeans(const Array<uint8_t>& pixels, int width) {
    const int height = int(pixels.count()) / 4 / width;
    Array<uint8_t> means(pixels.count());
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            for (int k = 0; k < 4; ++k) {
                int sum = 0;
                int count = 0;
                for (int v = y < 3 ? 0 : y - 3; v <= y + 3 && v < height; ++v) {
                    for (int u = x < 3 ? 0 : x - 3; u <= x + 3 && u < width; ++u, ++count)
                        sum += pixels[uint32_t(v * width + u) * 4 + uint32_t(k)];
                }
                means[uint32_t(y * width + x) * 4 + uint32_t(k)] = uint8_t(sum / count);
            }
        }
    }
    return means;
}

// Returns true if `drawn`, an image 96 pixels wide that `device` sampled by `sampling`, agrees with the cpu backend's
// `expected`. A device's anisotropic filter picks its levels and taps by its own approximation of the footprint. The
// cpu backend takes the footprint's minor axis, with even taps along its major axis, as texel reads do. Mesa's software
// rasterizer weighs its taps over a wider footprint, which softens detail but keeps the mean of each neighborhood.
bool samplesAgree(PrGpuDevice* device, const Array<uint8_t>& drawn, const Array<uint8_t>& expected,
        PrDrawSampling sampling) {
    if (sampling != PrDrawSampling_Mipmap)
        return fractionDiffering(drawn, expected, 2) <= 0.002;
    if (prStringStartsWith(prGpuDeviceInfo(device).adapter, "llvmpipe"))
        return fractionDiffering(neighborhoodMeans(drawn, 96), neighborhoodMeans(expected, 96), 16) <= 0.002;
    return fractionDiffering(drawn, expected, 32) <= 0.002;
}

// The texels of an image that a brush tiles, and the gap between the tiles.
struct TiledTexels {
    PrRect texels;
    PrVec2 spacing;
};

// Checks that the renderer on `gpuDevice` samples an image as the cpu backend does. It draws each of `tiled` with each
// of `modes` on both axes, by every sampling and tile flag.
void checkImageSampling(PrGpuDevice* gpuDevice, Span<const TiledTexels> tiled, Span<const PrDrawExtend> modes) {
    // A gradient of texels with a hard diagonal, which each sampling filters differently.
    Array<uint8_t> texels(12 * 10 * 4);
    for (uint32_t y = 0; y < 10; ++y) {
        for (uint32_t x = 0; x < 12; ++x) {
            uint8_t* t = texels.data() + (y * 12 + x) * 4;
            t[0] = uint8_t(x * 21);
            t[1] = uint8_t(y * 25);
            t[2] = x > y ? 200 : 20;
            t[3] = 255;
        }
    }
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texels.data(), 48, {12, 10}}, PrPixelFormat_Rgba8,
            PrTextureAlpha_Premultiplied);
    Device device(gpuDevice, 96, 96);
    const PrDrawTileFlags kFlagSets[] = {0, PrDrawTileFlag_Clamped};
    const PrDrawSampling samplings[] = {
        PrDrawSampling_Nearest, PrDrawSampling_Linear, PrDrawSampling_Cubic, PrDrawSampling_Mipmap,
    };
    for (PrDrawSampling sampling : samplings) {
        for (PrDrawExtend mode : modes) {
            for (PrDrawTileFlags flags : kFlagSets) {
                for (const TiledTexels& c : tiled) {
                    CAPTURE(int(sampling));
                    CAPTURE(int(mode));
                    CAPTURE(int(flags));
                    CAPTURE(c.texels.left);
                    CAPTURE(c.spacing.x);
                    auto record = [&](PrTextureCache* textures) {
                        PrDrawList* list = prDrawListCreate();
                        PrDrawBrush brush = prDrawBrushDefault(PrDrawBrushKind_Image);
                        // Magnified along x, and minified along y, so that mipmaps apply in y.
                        brush.transform = prAffine2Concat(prAffine2Scale(PrVec2{1.7f, 0.3f}), prAffine2Rotate(0.2f));
                        brush.image.source = imageIn(textures, image, c.texels, sampling);
                        brush.image.tiles.tile = PrRect{3, 2, 23, 18};
                        brush.image.tiles.spacing = c.spacing;
                        brush.image.tiles.x = brush.image.tiles.y = mode;
                        brush.image.tiles.flags = flags;
                        brush.image.sampling = sampling;
                        prDrawListRect(list, PrRect{0, 0, 96, 96}, {.brush = &brush});
                        return list;
                    };
                    PrDrawList* list = record(device.textures);
                    PrDrawList* cpuList = record(harnessMemoryTextures());
                    Array<uint8_t> drawn = device.render(list);
                    Array<uint8_t> expected = cpuRender(cpuList, 96, 96);
                    prDrawListRelease(cpuList);
                    CHECK(samplesAgree(gpuDevice, drawn, expected, sampling));
                    prDrawListRelease(list);
                }
            }
        }
    }
    prTextureSourceRelease(image);
}

const PrFont* load(const char* name) {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, name)), 0, nullptr, &font) == PrStatus_Ok);
    return font;
}

// Creates a filter of the nodes, in order.
const PrDrawFilter* filterOf(Span<const PrDrawFilterNode> nodes) {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    for (const PrDrawFilterNode& node : nodes)
        prDrawFilterBuilderAdd(builder, &node);
    const PrDrawFilter* filter = nullptr;
    filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    return filter;
}

// Creates a filter of the one node.
const PrDrawFilter* filterOf(const PrDrawFilterNode& node) {
    return filterOf(Span<const PrDrawFilterNode>(&node, 1));
}

PrDrawFilterNode nodeOf(PrDrawFilterKind kind, PrColorSpace space = PrColorSpace_Srgb) {
    PrDrawFilterNode node{};
    node.kind = kind;
    node.space = space;
    node.inputs[0] = PrDrawFilterInput_Source;
    node.inputs[1] = PrDrawFilterInput_Source;
    return node;
}

// Records shapes in several colors within `cell`, on transparency.
void subject(PrDrawList* list, PrRect cell) {
    float x = cell.left;
    float y = cell.top;
    prDrawListEllipse(list, PrVec2{x + 22, y + 24}, PrVec2{14, 14}, 0, {.color = PrColor{0.9f, 0.1f, 0.1f, 1}});
    prDrawListRect(list, PrRect{x + 26, y + 26, x + 50, y + 48}, {.color = PrColor{0.1f, 0.2f, 0.9f, 1}});
}

// Pushes a group whose contents and filter region are `cell`, with the filter acting on its contents or its backdrop,
// and releases the filter. A filter with a region of its own keeps it.
void pushFiltered(PrDrawList* list, PrRect cell, const PrDrawFilter* filter, bool backdrop) {
    const PrDrawFilter* regioned = filter;
    if (prRectIsEmpty(prDrawFilterRegion(filter))) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        prDrawFilterBuilderSetRegion(builder, cell);
        for (uint32_t i = 0; i < prDrawFilterNodeCount(filter); ++i)
            prDrawFilterBuilderAdd(builder, &prDrawFilterNodes(filter)[i]);
        regioned = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        prDrawFilterRelease(filter);
    }
    PrDrawGroup group = prDrawGroupDefault();
    group.bounds = cell;
    if (backdrop)
        group.backdrop = regioned;
    else
        group.filter = regioned;
    prDrawListPushGroup(list, &group);
    prDrawFilterRelease(regioned);
}

// Redraws what lies beneath a render by rendering a frame prepared with the background at the render's position.
void renderBeneath(void* PR_NULLABLE context, PrGpuPass* pass, PrIRect area) {
    prDrawFrameRender(static_cast<PrDrawFrame*>(context), pass, PrIVec2{-area.left, -area.top});
}

// A plane tilted back about its horizontal center line by `radians`, seen from `distance` in front, and placed at
// `center`.
PrMatrix4 tiltedPlane(float radians, float distance, PrVec2 center) {
    PrMatrix4 tilt = prMatrix4Rotate(PrVec3{1, 0, 0}, radians);
    PrMatrix4 eye = prMatrix4Perspective(distance);
    PrMatrix4 place = prMatrix4Translate(PrVec3{center.x, center.y, 0});
    PrMatrix4 seen = prMatrix4Concat(&tilt, &eye);
    return prMatrix4Concat(&seen, &place);
}

// Records a gradient under a checkerboard of eight columns over `r`. It shows both where the projection places the
// plane and how the plane is sampled.
void planeContent(PrDrawList* list, PrRect r) {
    PrDrawColorStop stops[2] = {
        {.offset = 0, .color = PrColor{1, 0.2f, 0, 1}},
        {.offset = 1, .color = PrColor{0, 0.3f, 1, 1}},
    };
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{r.left, r.top}, PrVec2{r.right, r.bottom}, stops, 2);
    prDrawListRect(list, r, {.brush = &brush});
    float cell = prRectWidth(r) / 8;
    uint32_t rows = uint32_t(prRectHeight(r) / cell);
    for (uint32_t y = 0; y < rows; ++y) {
        for (uint32_t x = (y & 1); x < 8; x += 2) {
            PrRect square{
                r.left + cell * float(x), r.top + cell * float(y), r.left + cell * float(x + 1),
                r.top + cell * float(y + 1),
            };
            prDrawListRect(list, square, {.color = PrColor{0, 0, 0, 0.5f}});
        }
    }
}

// Returns what the pipeline `name` drew, or nothing if the renderer has no such pipeline.
PrDrawPipelineStats pipelineStats(const PrDrawStats& stats, PrStringView name) {
    for (uint32_t i = 0; i < stats.pipelineCount; ++i) {
        if (stats.pipelines[i].name == name)
            return stats.pipelines[i];
    }
    return PrDrawPipelineStats{};
}

// A drawing that the test of the classes renders, and the pipeline that must draw its instance of interest
// (recordClassDrawing).
struct ClassDrawing {
    PrStringView name;
    PrStringView pipeline;
    PrStringView slotsPipeline;     // the pipeline on a device of slots, or empty for `pipeline`
};

// The drawings, in the order that recordClassDrawing records them. Each class and its Clipped form draw one at least.
// The instances at the edges of the classes draw with the pipeline of the class that takes them, or with the general
// pipeline. On a device of slots, the texture cache packs small images into pages, and a tiled part of a texture reads
// texels.
constexpr ClassDrawing kClassDrawings[] = {
    {"a rectangle", "basic", {}},
    {"a rectangle under a rounded clip", "basic clipped", {}},
    {"a group's layer", "layer", {}},
    {"a group's layer under a rounded clip", "layer clipped", {}},
    {"an image", "image", {}},
    {"an image tiled with gaps", "image", "general"},
    {"an image whose copies are filtered on their own", "image", {}},
    {"an image of nearest texels", "image", {}},
    {"a minified image", "image", {}},
    {"an image under a rounded clip", "image clipped", {}},
    {"a group's layer seen through a projection", "image", {}},
    {"a rounded rectangle", "round", {}},
    {"a rectangle of superellipse corners", "round", {}},
    {"a border of one color", "round", {}},
    {"a rounded rectangle of an image", "round", {}},
    {"a rounded rectangle under a rounded clip", "round clipped", {}},
    {"an image of cubic sampling", "general", {}},
    {"an image in a masked group", "general", {}},
    {"a nine-slice", "general", {}},
    {"a rectangle under two rounded clips", "general", {}},
    {"a gradient", "general", {}},
    {"a border of a color per side", "general", {}},
    {"a drop shadow", "shadow", {}},
    {"an inner shadow under a rounded clip", "shadow clipped", {}},
    {"a drop shadow of a gradient", "general", {}},
    {"a solid decoration", "basic", {}},
    {"a double decoration", "basic", {}},
    {"a border of one side", "basic", {}},
    {"a border of square corners in one color", "basic", {}},
    {"a turned border of one side", "round", {}},
    {"a border of square corners whose sides differ in color", "general", {}},
    {"a large rectangle of an opaque color on whole pixels", "opaque", {}},
};

// Records a group of two overlapping rectangles at half opacity, which draws into a layer, and its composite.
void halfGroup(PrDrawList* list) {
    PrDrawGroup group = prDrawGroupDefault();
    group.bounds = PrRect{8, 8, 56, 56};
    group.opacity = 0.5f;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{8, 8, 48, 48}, {.color = PrColor{0, 1, 0, 1}});
    prDrawListRect(list, PrRect{20, 20, 56, 56}, {.color = PrColor{0, 0, 1, 1}});
    prDrawListPopGroup(list);
}

// Records a rectangle filled with the image over `tile`, whose edges and texels fall between pixels.
void imageRect(PrDrawList* list, PrDrawSource image, PrDrawSampling sampling, PrRect tile) {
    PrDrawBrush brush = prDrawBrushImage(image, tile, sampling);
    prDrawListPushTransformAffine2(list, prAffine2Concat(prAffine2Scale(PrVec2{1.1f, 0.9f}),
        prAffine2Translate(PrVec2{6.3f, 4.6f})));
    prDrawListRect(list, PrRect{0, 0, 48, 48}, {.brush = &brush});
    prDrawListPopTransform(list);
}

// Records the drawing `which` of kClassDrawings over 64 by 64 pixels, or over 128 by 128 for the one large enough to be
// opaque (FragmentClass_Opaque), with `image` and `levels`, the same image with its mip levels.
void recordClassDrawing(PrDrawList* list, uint32_t which, PrDrawSource image, PrDrawSource levels) {
    const PrColor red{0.8f, 0.2f, 0.2f, 0.9f};
    const PrColor blue{0.1f, 0.5f, 0.9f, 1};
    const PrCornerRect round = prCornerRectRound(PrRect{6, 6, 58, 58}, 10);
    PrDrawBrush brush = prDrawBrushImage(image, PrRect{3, 2, 15, 13}, PrDrawSampling_Linear);
    PrDrawBorder border{.shape = prCornerRectRound(PrRect{4, 4, 56, 50}, 10)};
    const PrColor sides[] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}, {0, 0, 0, 1}};
    PrDrawShadow shadow{.shape = prCornerRectRound(PrRect{12, 12, 48, 44}, 6), .offset = PrVec2{2, 3}, .sigma = 4};
    switch (which) {
        case 0:
            prDrawListRect(list, PrRect{4.5f, 4.5f, 40, 40}, {.color = red});
            break;
        case 1:
            prDrawListPushClipCornerRect(list, round, PrDrawEdges_Antialiased);
            prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = red});
            prDrawListPopClip(list);
            break;
        case 2:
            halfGroup(list);
            break;
        case 3:
            prDrawListPushClipCornerRect(list, round, PrDrawEdges_Antialiased);
            halfGroup(list);
            prDrawListPopClip(list);
            break;
        case 4:
            imageRect(list, image, PrDrawSampling_Linear, PrRect{0, 0, 48, 48});
            break;
        case 5:
            brush.image.tiles.spacing = PrVec2{3, 2};
            brush.image.tiles.x = PrDrawExtend_Repeat;
            brush.image.tiles.y = PrDrawExtend_Reflect;
            prDrawListRect(list, PrRect{0, 0, 64, 64}, {.brush = &brush});
            break;
        case 6:
            brush.image.tiles.tile = PrRect{1.5f, 2.5f, 13.5f, 11.5f};
            brush.image.tiles.x = brush.image.tiles.y = PrDrawExtend_Repeat;
            brush.image.tiles.flags = PrDrawTileFlag_Clamped;
            prDrawListRect(list, PrRect{0, 0, 64, 64}, {.brush = &brush});
            break;
        case 7:
            imageRect(list, image, PrDrawSampling_Nearest, PrRect{0, 0, 48, 48});
            break;
        case 8:
            imageRect(list, levels, PrDrawSampling_Mipmap, PrRect{0, 0, 3, 3});
            break;
        case 9:
            prDrawListPushClipCornerRect(list, round, PrDrawEdges_Antialiased);
            imageRect(list, image, PrDrawSampling_Linear, PrRect{0, 0, 48, 48});
            prDrawListPopClip(list);
            break;
        case 10: {
            PrMatrix4 tilted = tiltedPlane(1.1f, 90, PrVec2{32, 34});
            PrDrawGroup group = prDrawGroupDefault();
            group.bounds = PrRect{-26, -26, 26, 26};
            group.projection = &tilted;
            prDrawListPushGroup(list, &group);
            prDrawListRect(list, group.bounds, {.color = blue});
            for (uint32_t k = 0; k < 6; ++k) {
                float at = -26 + float(k) * 9;
                prDrawListRect(list, PrRect{at, at, at + 6, at + 6}, {.color = red});
            }
            prDrawListPopGroup(list);
            break;
        }
        case 11:
            prDrawListCornerRect(list, prCornerRectRound(PrRect{4.5f, 6, 50, 44}, 9), {.color = blue});
            break;
        case 12: {
            PrCorner squircle{{14, 14}, 2};
            PrCorner scoop{{12, 12}, -1};
            prDrawListCornerRect(list, PrCornerRect{PrRect{4, 4, 44, 60}, {squircle, scoop, squircle, scoop}}, {.color = blue});
            break;
        }
        case 13:
            for (PrDrawBorderSide& side : border.sides)
                side = PrDrawBorderSide{.width = 5, .style = PrDrawBorderStyle_Solid, .color = PrColor{0, 0, 0, 1}};
            prDrawListBorder(list, &border, {.color = PrColor{1, 1, 1, 1}});
            break;
        case 14:
            brush.image.tiles.tile = PrRect{4, 4, 56, 56};
            prDrawListCornerRect(list, prCornerRectRound(PrRect{4, 4, 56, 56}, 12), {.brush = &brush});
            break;
        case 15:
            prDrawListPushClipCornerRect(list, round, PrDrawEdges_Antialiased);
            prDrawListCornerRect(list, prCornerRectRound(PrRect{0, 10, 50, 64}, 9), {.color = blue});
            prDrawListPopClip(list);
            break;
        case 16:
            imageRect(list, image, PrDrawSampling_Cubic, PrRect{0, 0, 48, 48});
            break;
        case 17: {
            PrDrawColorStop stops[] = {{0, PrColor{0, 0, 0, 1}}, {1, PrColor{0, 0, 0, 0}}};
            PrDrawBrush fade = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{64, 0}, stops, 2);
            PrDrawMask mask = prDrawMaskDefault(&fade);
            PrDrawGroup group = prDrawGroupDefault();
            group.bounds = PrRect{0, 0, 64, 64};
            group.mask = &mask;
            prDrawListPushGroup(list, &group);
            imageRect(list, image, PrDrawSampling_Linear, PrRect{0, 0, 48, 48});
            prDrawListPopGroup(list);
            break;
        }
        case 18: {
            PrDrawNineSlice slices{.slices = {3, 3, 3, 3}, .widths = {6, 6, 6, 6}, .center = true};
            prDrawListNineSlice(list, image, &slices, PrRect{4, 4, 60, 60}, PrDrawSampling_Linear,
                {.color = PrColor{1, 1, 1, 1}});
            break;
        }
        case 19:
            prDrawListPushClipCornerRect(list, round, PrDrawEdges_Antialiased);
            prDrawListPushClipCornerRect(list, prCornerRectRound(PrRect{20, 0, 64, 40}, 8), PrDrawEdges_Antialiased);
            prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = red});
            prDrawListPopClip(list);
            prDrawListPopClip(list);
            break;
        case 20: {
            PrDrawColorStop stops[] = {{0, PrColor{1, 0, 0, 1}}, {1, PrColor{0, 0, 1, 1}}};
            PrDrawBrush gradient = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{64, 32}, stops, 2);
            prDrawListRect(list, PrRect{4, 4, 60, 60}, {.brush = &gradient});
            break;
        }
        case 21:
            for (uint32_t k = 0; k < PrRectSide_Count; ++k)
                border.sides[k] = PrDrawBorderSide{.width = 5, .style = PrDrawBorderStyle_Solid, .color = sides[k]};
            prDrawListBorder(list, &border, {.color = PrColor{1, 1, 1, 1}});
            break;
        case 22:
            prDrawListDropShadow(list, &shadow, {.color = red});
            break;
        case 23:
            prDrawListPushClipCornerRect(list, round, PrDrawEdges_Antialiased);
            prDrawListInnerShadow(list, &shadow, {.color = blue});
            prDrawListPopClip(list);
            break;
        case 24: {
            PrDrawColorStop stops[] = {{0, PrColor{1, 0, 0, 1}}, {1, PrColor{0, 0, 1, 1}}};
            PrDrawBrush gradient = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{64, 32}, stops, 2);
            prDrawListDropShadow(list, &shadow, {.brush = &gradient});
            break;
        }
        case 25:
        case 26: {
            PrDrawDecoration decoration{.origin = PrVec2{6, 30.3f}, .length = 50.5f, .thickness = 2.5f};
            if (which == 26)
                decoration.style = PrDrawDecorationStyle_Double;
            prDrawListDecoration(list, &decoration, {.color = red});
            break;
        }
        case 27:
        case 29:
            border.shape = PrCornerRect{.rect = PrRect{4.5f, 4.25f, 56, 50.5f}};
            border.sides[PrRectSide_Bottom] =
                PrDrawBorderSide{.width = 2.5f, .style = PrDrawBorderStyle_Solid, .color = PrColor{0, 0, 0, 1}};
            if (which == 29)
                prDrawListPushTransformAffine2(list, prAffine2Rotate(0.3f));
            prDrawListBorder(list, &border, {.color = PrColor{1, 1, 1, 1}});
            if (which == 29)
                prDrawListPopTransform(list);
            break;
        case 31:
            prDrawListRect(list, PrRect{0, 0, 128, 128}, {.color = blue});
            break;
        default:
            border.shape = PrCornerRect{.rect = PrRect{4, 4, 56, 50}};
            for (uint32_t k = 0; k < PrRectSide_Count; ++k) {
                border.sides[k] = PrDrawBorderSide{
                    .width = 5,
                    .style = PrDrawBorderStyle_Solid,
                    .color = which == 28 ? sides[0] : sides[k],
                };
            }
            prDrawListBorder(list, &border, {.color = PrColor{1, 1, 1, 1}});
            break;
    }
}

// Returns a frozen list that draws a disc of `color` within the area (0, 0) to (32, 32), which a list source samples.
PrDrawList* iconList(PrColor color) {
    PrDrawList* icon = prDrawListCreate();
    prDrawListEllipse(icon, PrVec2{16, 16}, PrVec2{12, 10}, 0, {.color = color});
    prDrawListRect(icon, PrRect{2, 26, 30, 30}, {.color = PrColor{0.1f, 0.2f, 0.3f, 1}});
    prDrawListFreeze(icon);
    return icon;
}

// Adds a rectangle at `at`, 32 pixels on a side, filled with the area (0, 0) to (32, 32) of `icon` by `sampling`, so
// that the source's layer is 32 by 32 texels.
void drawIcon(PrDrawList* list, PrDrawList* icon, PrVec2 at, PrDrawSampling sampling = PrDrawSampling_Linear) {
    PrRect rect{at.x, at.y, at.x + 32, at.y + 32};
    PrDrawBrush brush = prDrawBrushImage(prDrawSourceList(icon, PrRect{0, 0, 32, 32}), rect, sampling);
    prDrawListRect(list, rect, {.brush = &brush});
}

// Returns a list that draws `icon` at `at` over a plain background.
PrDrawList* iconPage(PrDrawList* icon, PrVec2 at, PrDrawSampling sampling = PrDrawSampling_Linear) {
    PrDrawList* page = prDrawListCreate();
    prDrawListRect(page, PrRect{0, 0, 64, 64}, {.color = PrColor{0.9f, 0.9f, 0.8f, 1}});
    drawIcon(page, icon, at, sampling);
    return page;
}

// Returns the options of a renderer whose kept list sources hold at most `budget` texels.
PrDrawFragmentOptions sourceBudgetOf(uint64_t budget) {
    PrDrawFragmentOptions options = prDrawFragmentOptionsDefault();
    options.paths = PrDrawFragmentPaths_Tessellate;
    options.sourceBudget = budget;
    return options;
}

// An image of premultiplied colors in floats, by rows, in which the tests compute references.
struct Floats {
    uint32_t width;
    uint32_t height;
    Array<float> rgba;
};

Floats floatsOf(uint32_t width, uint32_t height) {
    Floats f{width, height, Array<float>(width * height * 4)};
    for (float& v : f.rgba)
        v = 0;
    return f;
}

// Fills the rectangle with the straight color, premultiplied.
void fillFloats(Floats& image, PrIRect r, PrColor c) {
    for (int32_t y = r.top; y < r.bottom; ++y) {
        for (int32_t x = r.left; x < r.right; ++x) {
            float* p = &image.rgba[(uint32_t(y) * image.width + uint32_t(x)) * 4];
            p[0] = c.r * c.a;
            p[1] = c.g * c.a;
            p[2] = c.b * c.a;
            p[3] = c.a;
        }
    }
}

// Converts each premultiplied color between sRGB's encoding and linear light, through its straight color.
void convertFloats(Floats& image, bool toLinear) {
    for (uint32_t i = 0; i < image.rgba.count(); i += 4) {
        float a = image.rgba[i + 3];
        if (!(a > 0))
            continue;
        for (uint32_t k = 0; k < 3; ++k) {
            float s = image.rgba[i + k] / a;
            s = toLinear ? prColorTransferDecode(PrColorTransfer_Srgb, s) : prColorTransferEncode(PrColorTransfer_Srgb, s);
            image.rgba[i + k] = s * a;
        }
    }
}

// Returns the position that a read at `i` takes within [lo, hi) by the edge mode, or -1 if it reads transparency.
int32_t edgeRead(int32_t i, int32_t lo, int32_t hi, PrImageEdgeMode edge) {
    if (i >= lo && i < hi)
        return i;
    int32_t n = hi - lo;
    switch (edge) {
        case PrImageEdgeMode_Duplicate: return i < lo ? lo : hi - 1;
        case PrImageEdgeMode_Wrap: return lo + (((i - lo) % n) + n) % n;
        case PrImageEdgeMode_Mirror: {
            int32_t at = (((i - lo) % (2 * n)) + 2 * n) % (2 * n);
            return lo + (at < n ? at : 2 * n - 1 - at);
        }
        default: return -1;
    }
}

// Returns the image blurred by a Gaussian of `sigma` pixels along each axis, reading past `edges` by the edge mode: the
// discrete kernel of the pixels within four sigmas, normalized, along x and then along y.
Floats gaussianOf(const Floats& in, PrVec2 sigma, PrImageEdgeMode edge, PrIRect edges) {
    Floats along = in;
    const Floats* from = &in;
    for (uint32_t axis = 0; axis < 2; ++axis) {
        float s = axis == 0 ? sigma.x : sigma.y;
        Floats out = floatsOf(in.width, in.height);
        int32_t radius = int32_t(prF32Ceil(s * 4));
        int32_t lo = axis == 0 ? edges.left : edges.top;
        int32_t hi = axis == 0 ? edges.right : edges.bottom;
        // The kernel's weights, from -radius to radius, and their sum, which normalizes every pixel's, whatever the
        // edge mode leaves out of it.
        Array<double> weights;
        double total = 0;
        for (int32_t k = -radius; k <= radius; ++k) {
            double weight = s > 0 ? prF64Exp(-double(k * k) / (2.0 * double(s) * double(s))) : (k == 0);
            weights.push(weight);
            total += weight;
        }
        // The pixel that each position along the axis reads, from -radius to the extent and radius past it, or -1 for
        // none.
        uint32_t extent = axis == 0 ? in.width : in.height;
        Array<int32_t> reads;
        for (int32_t at = -radius; at < int32_t(extent) + radius; ++at) {
            int32_t read = edgeRead(at, lo, hi, edge);
            reads.push(read >= 0 && read < int32_t(extent) ? read : -1);
        }
        // A pixel's neighbor along the axis is this many floats on.
        size_t step = axis == 0 ? 4 : size_t(in.width) * 4;
        const double* kernel = weights.data();
        const int32_t* read = reads.data();
        const float* source = from->rgba.data();
        float* target = out.rgba.data();
        for (uint32_t y = 0; y < in.height; ++y) {
            for (uint32_t x = 0; x < in.width; ++x) {
                uint32_t position = axis == 0 ? x : y;
                const float* line = source + (axis == 0 ? size_t(y) * in.width * 4 : size_t(x) * 4);
                double sum[4] = {};
                for (int32_t k = 0; k <= 2 * radius; ++k) {
                    int32_t at = read[position + uint32_t(k)];
                    if (at < 0)
                        continue;
                    const float* p = line + size_t(at) * step;
                    for (uint32_t c = 0; c < 4; ++c)
                        sum[c] += double(p[c]) * kernel[k];
                }
                for (uint32_t c = 0; c < 4; ++c)
                    target[(size_t(y) * in.width + x) * 4 + c] = float(sum[c] / total);
            }
        }
        along = static_cast<Floats&&>(out);
        from = &along;
    }
    return along;
}

// Returns the largest difference, in 8-bit levels, between a render and a reference in any channel of a pixel within
// `area`.
double largestDifference(const Array<uint8_t>& drawn, const Floats& reference, PrIRect area) {
    double most = 0;
    for (int32_t y = area.top; y < area.bottom; ++y) {
        for (int32_t x = area.left; x < area.right; ++x) {
            uint32_t i = (uint32_t(y) * reference.width + uint32_t(x)) * 4;
            for (uint32_t c = 0; c < 4; ++c) {
                double d = double(drawn[i + c]) - double(reference.rgba[i + c]) * 255;
                most = d < 0 ? (-d > most ? -d : most) : (d > most ? d : most);
            }
        }
    }
    return most;
}

// The largest difference, in 8-bit levels, between the exact Gaussian and a blur wide enough to draw at a lower
// resolution (FragmentFilterOp_Reduce). The group's contents are drawn into an 8-bit layer and the result is rounded to
// 8 bits, which accounts for a level, and the halvings and the bilinear expansions follow the Gaussian's profile to
// within a fraction of a level more.
constexpr double kWideBlurLevels = 2;

// The largest difference, in 8-bit levels, between the exact Gaussian and a blur at full resolution. The group's
// contents are drawn into an 8-bit layer and the result is rounded to 8 bits, which accounts for a level, and the cut
// kernel and the bilinear reads of its pairs add a fraction of a level.
constexpr double kNarrowBlurLevels = 1.5;

// A blur of the test drawing of checkBlurs: its edge mode, its sigmas, whether it reads a region of the drawing or the
// whole group, and the space that it blurs in.
struct BlurCase {
    PrImageEdgeMode edge;
    PrVec2 sigma;
    bool region;
    PrColorSpace space;
};

// Renders each blur of a drawing of rectangles, one of which touches the layer's left edge, on each binding tier
// (onEachTier), and checks that it lies within `levels` of the exact Gaussian, which is computed once for every tier.
void checkBlurs(Span<const BlurCase> cases, double levels) {
    const PrIRect bounds{0, 0, 256, 192};
    const PrIRect region{37, 29, 213, 163};
    const PrColor red{0.9f, 0.2f, 0.1f, 1};
    const PrColor blue{0.1f, 0.3f, 0.9f, 1};
    const PrColor green{0.2f, 0.8f, 0.3f, 0.7f};
    const PrColor purple{0.6f, 0.2f, 0.7f, 1};
    Array<Floats> expectations;
    for (const BlurCase& c : cases) {
        Floats input = floatsOf(256, 192);
        fillFloats(input, PrIRect{37, 29, 125, 163}, red);
        fillFloats(input, PrIRect{125, 29, 213, 100}, blue);
        fillFloats(input, PrIRect{150, 100, 190, 150}, green);
        if (!c.region)
            fillFloats(input, PrIRect{0, 60, 20, 130}, purple);
        bool linear = c.space == PrColorSpace_SrgbLinear;
        if (linear)
            convertFloats(input, true);
        Floats expected = gaussianOf(input, c.sigma, c.edge, c.region ? region : bounds);
        if (linear)
            convertFloats(expected, false);
        expectations.push(static_cast<Floats&&>(expected));
    }
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 256, 192);
        for (uint32_t i = 0; i < cases.count(); ++i) {
            const BlurCase& c = cases[i];
            CAPTURE(int(c.edge));
            CAPTURE(c.sigma.x);
            CAPTURE(c.sigma.y);
            CAPTURE(c.region);
            CAPTURE(int(c.space));
            PrDrawList* list = prDrawListCreate();
            PrDrawFilterNode part = nodeOf(PrDrawFilterKind_Offset);
            part.region = prRectFromIRect(region);
            PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur, c.space);
            blur.inputs[0] = c.region ? 0 : PrDrawFilterInput_Source;
            blur.blur.sigma = c.sigma;
            blur.blur.edge = c.edge;
            const PrDrawFilterNode nodes[] = {part, blur};
            const PrDrawFilter* filter = c.region ? filterOf(nodes) : filterOf(blur);
            pushFiltered(list, prRectFromIRect(bounds), filter, false);
            prDrawListRect(list, PrRect{37, 29, 125, 163}, {.color = red});
            prDrawListRect(list, PrRect{125, 29, 213, 100}, {.color = blue});
            prDrawListRect(list, PrRect{150, 100, 190, 150}, {.color = green});
            prDrawListRect(list, PrRect{0, 60, 20, 130}, {.color = purple});
            prDrawListPopGroup(list);
            Array<uint8_t> drawn = device.render(list);
            CHECK(largestDifference(drawn, expectations[i], bounds) <= levels);
            prDrawListRelease(list);
        }
    });
}

// Records `count` groups in a grid of cells of `cell` pixels, `gap` apart, from (8, 8) across a target `width` wide,
// each under `filter` with its cell as its bounds, holding a rectangle in a color of its own, from a cycle of colors
// that contrast with their neighbors'. With a `spill` of zero, the filter's region is the cell, which the rectangle
// covers. Otherwise the filter has no region, so that the group's layer reaches as far past its bounds as the filter
// reads, and the rectangle reaches `spill` pixels past the cell's left and top edges, covering the layer to its left
// and top edges and leaving it transparent past the cell's right and bottom edges.
void sharedGroups(PrDrawList* list, uint32_t count, float cell, float gap, float width, const PrDrawFilter* filter,
        float spill = 0) {
    const PrColor colors[] = {
        {1, 1, 1, 1}, {0, 0, 0, 1}, {1, 0, 0, 1}, {0, 1, 1, 1}, {0, 0, 1, 1}, {1, 1, 0, 1}, {0, 1, 0, 1},
    };
    uint32_t columns = uint32_t((width - 16 + gap) / (cell + gap));
    for (uint32_t i = 0; i < count; ++i) {
        float x = 8 + float(i % columns) * (cell + gap);
        float y = 8 + float(i / columns) * (cell + gap);
        PrRect r{x, y, x + cell, y + cell};
        if (spill == 0) {
            prDrawFilterRetain(filter);
            pushFiltered(list, r, filter, false);
        } else {
            PrDrawGroup group = prDrawGroupDefault();
            group.bounds = r;
            group.filter = filter;
            prDrawListPushGroup(list, &group);
        }
        PrRect fill{r.left - spill, r.top - spill, r.right, r.bottom};
        prDrawListRect(list, fill, {.color = colors[i % countOf(colors)]});
        prDrawListPopGroup(list);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the fragment header compiles as C") {
    CHECK(prTestDrawFragmentCApi() == 0);
}

// The tests that draw on the platform's GPU, which a run without one skips (harness::gpuTests).
TEST_SUITE_BEGIN("gpu" * doctest::skip(!gpuTests()));

TEST_CASE("a renderer on the GPU does not render in memory, and renders over no caller's pixels") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawRenderer* gpu = createRenderer(gpuDevice);
        PrDrawRenderer* cpu = prDrawCpuCreate(harnessMemoryDevice(), nullptr);
        CHECK_FALSE(prDrawRendererRendersInMemory(gpu));
        CHECK(prDrawRendererRendersInMemory(cpu));
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 2, 2}, {.color = PrColor{1, 0, 0, 1}});
        uint8_t texels[2 * 2 * 4] = {};
        PrPixels pixels{texels, 2 * 4, {2, 2}};
        CHECK(prDrawRendererRenderPixels(gpu, list, pixels, PrPixelFormat_Rgba8) == PrStatus_NotSupported);
        CHECK(texels[0] == 0);
        CHECK(prDrawRendererRenderPixels(cpu, list, pixels, PrPixelFormat_Rgba8) == PrStatus_Ok);
        CHECK(texels[0] == 255);
        prDrawListRelease(list);
        prDrawRendererDestroy(cpu);
        prDrawRendererDestroy(gpu);
    });
}

TEST_CASE("the fragment renderer evaluates superellipse corners as the cpu backend does, in fills and clips") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 96, 64);
        PrDrawList* list = prDrawListCreate();
        PrCorner squircle{{14, 14}, 2};
        PrCorner bevel{{10, 6}, 0};
        PrCorner scoop{{12, 12}, -1};
        PrCorner notch{{8, 8}, -kPrF32Infinity};
        prDrawListCornerRect(list, PrCornerRect{PrRect{4, 4, 44, 60}, {squircle, bevel, scoop, notch}},
            {.color = PrColor{0.2f, 0.4f, 0.8f, 1}});
        prDrawListPushTransformAffine2(list, prAffine2Concat(prAffine2Rotate(0.3f), prAffine2Translate(PrVec2{60, 6})));
        prDrawListPushClipCornerRect(list, PrCornerRect{PrRect{0, 0, 30, 40}, {scoop, squircle, squircle, bevel}},
            PrDrawEdges_Antialiased);
        prDrawListRect(list, PrRect{-10, -10, 50, 60}, {.color = PrColor{0.8f, 0.2f, 0.2f, 1}});
        prDrawListPopClip(list);
        prDrawListPopTransform(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 96, 64);
        CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.005));
        CHECK(fractionDiffering(drawn, expected, 24) <= 0.01);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer draws the host's texture as the cpu backend draws an image of its texels") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 32);
        // Straight texels: a translucent red over one half, and an opaque blue over the other.
        Array<uint8_t> texels(8 * 8 * 4);
        for (uint32_t i = 0; i < 64; ++i) {
            uint8_t* t = texels.data() + i * 4;
            bool left = i % 8 < 4;
            t[0] = left ? 255 : 0;
            t[1] = 0;
            t[2] = left ? 0 : 255;
            t[3] = left ? 128 : 255;
        }
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8), PrUVec2{8, 8},
            PrGpuTextureUsageFlag_Sampled);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(device.gpuDevice, &desc, &texture) == PrStatus_Ok);
        const PrTextureAlpha alphas[] = {PrTextureAlpha_Straight, PrTextureAlpha_None, PrTextureAlpha_Premultiplied};
        for (PrTextureAlpha alpha : alphas) {
            CAPTURE(int(alpha));
            // Premultiplied texels hold the red multiplied by its alpha.
            for (uint32_t i = 0; i < 64; ++i)
                texels[i * 4] = i % 8 < 4 ? (alpha == PrTextureAlpha_Premultiplied ? 128 : 255) : 0;
            PrPixels upload{texels.data(), 32, {8, 8}};
            prGpuTextureWrite(device.gpuDevice, texture, PrIVec2{0, 0}, prPixelsView(upload));
            const PrTextureSource* image =
                prTextureSourceCreateCopy(PrPixelView{texels.data(), 32, {8, 8}}, PrPixelFormat_Rgba8, alpha);
            auto draw = [&](PrDrawSource source) {
                PrDrawList* list = prDrawListCreate();
                PrDrawBrush brush = prDrawBrushImage(source, PrRect{4, 4, 60, 28}, PrDrawSampling_Nearest);
                prDrawListRect(list, PrRect{4, 4, 60, 28}, {.brush = &brush});
                return list;
            };
            PrTexture* drawn = harnessTexture(device.gpuDevice, texture, alpha);
            PrDrawList* fromTexture = draw(prDrawSourceTexture(drawn, PrRect{0, 0, 8, 8}, 0));
            prTextureRelease(drawn);
            PrDrawList* fromImage = draw(harnessMemoryImage(image, PrRect{0, 0, 8, 8}));
            Array<uint8_t> rendered = device.render(fromTexture);
            Array<uint8_t> expected = cpuRender(fromImage, 64, 32);
            CHECK(fractionDiffering(rendered, expected, 2) == 0);
            prDrawListRelease(fromTexture);
            prDrawListRelease(fromImage);
            prTextureSourceRelease(image);
        }
        prDrawFrameDestroy(device.frame);
        device.frame = nullptr;
        prGpuTextureRelease(device.gpuDevice, texture);
    });
}

TEST_CASE("the fragment renderer draws a texture of Y'CbCr as it draws the picture's RGB") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        const PrGpuTextureUsageFlags sampled = PrGpuTextureUsageFlag_Sampled;
        if (!prGpuDeviceSupportsFormat(gpuDevice, PrGpuFormat_Gbr8Biplanar420, sampled))
            return;
        Device device(gpuDevice, 64, 32);
        // 8 by 8 luma that steps along x and y, and chroma alike everywhere, so that its filtering changes nothing.
        uint8_t luma[8][8];
        for (uint32_t y = 0; y < 8; ++y) {
            for (uint32_t x = 0; x < 8; ++x)
                luma[y][x] = uint8_t(16 + 25 * x + 2 * y);
        }
        uint8_t chroma[4][8];
        for (uint32_t y = 0; y < 4; ++y) {
            for (uint32_t x = 0; x < 4; ++x) {
                chroma[y][2 * x] = 90;
                chroma[y][2 * x + 1] = 170;
            }
        }
        PrTextureView picture{.format = PrGpuFormat_Gbr8Biplanar420, .alpha = PrTextureAlpha_None};
        picture.ycbcr = PrColorYcbcr{
            .bitDepth = 8,
            .siting = PrColorChromaSiting_Left,
            .subsamplingX = 1,
            .subsamplingY = 1,
        };
        REQUIRE(prColorYcbcrFromCicp(1, 1, false, &picture.ycbcr));
        PrGpuTextureDesc pictureDesc = prGpuTextureDesc2d(PrGpuFormat_Gbr8Biplanar420, {8, 8}, sampled);
        REQUIRE(prGpuTextureCreate(device.gpuDevice, &pictureDesc, &picture.texture) == PrStatus_Ok);
        PrGpuTextureRegion lumaRegion = prGpuTextureRegion2d({0, 0}, {8, 8});
        prGpuTextureUpload(device.gpuDevice, picture.texture, &lumaRegion, luma, 8, 0);
        PrGpuTextureRegion chromaRegion = prGpuTextureRegion2d({0, 0}, {4, 4});
        chromaRegion.plane = 1;
        prGpuTextureUpload(device.gpuDevice, picture.texture, &chromaRegion, chroma, 8, 0);

        // The same picture converted on the CPU, as opaque RGB texels.
        float matrix[12];
        prColorYcbcrMatrix(&picture.ycbcr, 8, matrix);
        Array<uint8_t> texels(8 * 8 * 4);
        for (uint32_t y = 0; y < 8; ++y) {
            for (uint32_t x = 0; x < 8; ++x) {
                const float sample[3] = {float(luma[y][x]) / 255, 90.0f / 255, 170.0f / 255};
                for (uint32_t c = 0; c < 3; ++c) {
                    const float* row = matrix + c * 4;
                    float v = row[0] * sample[0] + row[1] * sample[1] + row[2] * sample[2] + row[3];
                    texels[(y * 8 + x) * 4 + c] = uint8_t(prF32Clamp(v, 0, 1) * 255 + 0.5f);
                }
                texels[(y * 8 + x) * 4 + 3] = 255;
            }
        }
        PrGpuTextureDesc rgbDesc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, {8, 8}, sampled);
        PrGpuTexture rgb{};
        REQUIRE(prGpuTextureCreate(device.gpuDevice, &rgbDesc, &rgb) == PrStatus_Ok);
        prGpuTextureWrite(device.gpuDevice, rgb, PrIVec2{0, 0}, PrPixelView{texels.data(), 32, {8, 8}});

        auto draw = [&](PrDrawSource source) {
            PrDrawList* list = prDrawListCreate();
            PrDrawBrush brush = prDrawBrushImage(source, PrRect{4, 4, 60, 28}, PrDrawSampling_Nearest);
            prDrawListRect(list, PrRect{4, 4, 60, 28}, {.brush = &brush});
            return list;
        };
        // The lists hold the textures.
        PrTextureView planesView = prTextureViewWhole(device.gpuDevice, picture.texture, PrTextureAlpha_None);
        planesView.ycbcr = picture.ycbcr;
        PrTexture* planes = prTextureCreate(device.gpuDevice, &planesView, 0);
        PrTexture* opaque = harnessTexture(device.gpuDevice, rgb, PrTextureAlpha_None);
        PrDrawList* fromPlanes = draw(prDrawSourceTexture(planes, PrRect{0, 0, 8, 8}, 0));
        PrDrawList* fromRgb = draw(prDrawSourceTexture(opaque, PrRect{0, 0, 8, 8}, 0));
        prTextureRelease(planes);
        prTextureRelease(opaque);
        Array<uint8_t> drawn = device.render(fromPlanes);
        Array<uint8_t> expected = device.render(fromRgb);
        CHECK(fractionDiffering(drawn, expected, 2) == 0);
        // The picture resolved into a texture of its own draws the same, where a device with bindless samples the
        // planes in the paint.
        {
            Device resolving(gpuDevice, 64, 32, PrDrawFragmentPaths_Tessellate,
                PrDrawFragmentReferenceFlag_ResolvePictures);
            CHECK(fractionDiffering(resolving.render(fromPlanes), drawn, 2) == 0);
        }
        // The picture's color shows: luma alone would leave the pixels gray.
        const uint8_t* middle = drawn.data() + (16 * 64 + 32) * 4;
        CHECK(middle[0] != middle[2]);
        prDrawListRelease(fromPlanes);
        prDrawListRelease(fromRgb);
        prDrawFrameDestroy(device.frame);
        device.frame = nullptr;
        prGpuTextureRelease(device.gpuDevice, rgb);
        prGpuTextureRelease(device.gpuDevice, picture.texture);
    });
}

TEST_CASE("the fragment renderer fills shapes as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 96, 64);
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{4.25f, 6.5f, 40.75f, 30}, {.color = PrColor{1, 0, 0, 1}});
        prDrawListEllipse(list, PrVec2{64, 32}, PrVec2{20, 14}, 0.3f, {.color = PrColor{0, 0, 1, 0.8f}});
        PrCornerRect shape{PrRect{6, 36, 44, 60}, {{{8, 8}, 1}, {{8, 4}, 1}, {{0, 0}, 1}, {{12, 12}, 1}}};
        prDrawListCornerRect(list, shape, {.color = PrColor{0, 0.5f, 0, 1}});
        PrPath* path = prPathCreate();
        prPathMoveTo(path, PrVec2{50, 50});
        prPathLineTo(path, PrVec2{90, 54});
        prPathLineTo(path, PrVec2{60, 62});
        prPathClose(path);
        prDrawListPath(list, path, PrPathFillRule_NonZero, {.color = PrColor{0.5f, 0.5f, 0, 1}});
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 96, 64);
        CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.005));
        CHECK(fractionDiffering(drawn, expected, 24) <= 0.01);
        prPathDestroy(path);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer paints each kind of gradient per pixel") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawColorStop stops[3] = {
            {.offset = 0, .color = PrColor{1, 0, 0, 1}},
            {.offset = 0.5f, .color = PrColor{0, 1, 0, 1}},
            {.offset = 1, .color = PrColor{0, 0, 1, 1}},
        };
        const PrDrawBrushKind kinds[] = {
            PrDrawBrushKind_Linear, PrDrawBrushKind_Radial, PrDrawBrushKind_Conic, PrDrawBrushKind_Diamond,
        };
        for (PrDrawBrushKind kind : kinds) {
            CAPTURE(int(kind));
            Device device(gpuDevice, 96, 96);
            PrDrawList* list = prDrawListCreate();
            PrDrawBrush brush = prDrawBrushDefault(kind);
            brush.extend = PrDrawExtend_Reflect;
            brush.transform = prAffine2Rotate(0.3f);
            brush.stops = stops;
            brush.stopCount = 3;
            brush.linear.start = PrVec2{10, 10};
            brush.linear.end = PrVec2{40, 20};
            if (kind == PrDrawBrushKind_Radial)
                brush.radial = {PrVec2{40, 25}, 0, PrVec2{50, 20}, 30};
            if (kind == PrDrawBrushKind_Conic)
                brush.conic = {PrVec2{50, 20}, 0.4f};
            if (kind == PrDrawBrushKind_Diamond)
                brush.diamond = {PrVec2{50, 20}, PrVec2{25, 15}};
            prDrawListRect(list, PrRect{0, 0, 96, 96}, {.brush = &brush});
            Array<uint8_t> drawn = device.render(list);
            Array<uint8_t> expected = cpuRender(list, 96, 96);
            CHECK(fractionDiffering(drawn, expected, 6) <= 0.01);
            prDrawListRelease(list);
        }
    });
}

TEST_CASE("the fragment renderer clips to rounded rectangles as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 64);
        PrDrawList* list = prDrawListCreate();
        prDrawListPushTransformAffine2(list, prAffine2Concat(prAffine2Rotate(0.4f), prAffine2Translate(PrVec2{30, 4})));
        PrCorner round = prCornerRound(PrVec2{8, 6});
        prDrawListPushClipCornerRect(list, PrCornerRect{PrRect{0, 0, 30, 36}, {round, round, round, round}},
            PrDrawEdges_Antialiased);
        prDrawListPushClipRect(list, PrRect{8.5f, -10, 64, 64}, PrDrawEdges_Antialiased);
        prDrawListRect(list, PrRect{-40, -40, 80, 80}, {.color = PrColor{0, 0, 0, 1}});
        prDrawListPopClip(list);
        prDrawListPopClip(list);
        prDrawListPopTransform(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 64, 64);
        CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.005));
        CHECK(fractionDiffering(drawn, expected, 24) <= 0.01);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer blurs shadows as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 128);
        PrDrawList* list = prDrawListCreate();
        PrDrawShadow shadow{};
        shadow.shape.rect = PrRect{32, 32, 96, 88};
        for (PrCorner& corner : shadow.shape.corners)
            corner = PrCorner{{10, 10}, 1};
        shadow.offset = PrVec2{4, 6};
        shadow.sigma = 8;
        shadow.spread = 2;
        prDrawListDropShadow(list, &shadow, {.color = PrColor{0, 0, 0, 0.8f}});
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 128, 128);
        // The cpu backend's blur is three box passes, whose tails are lighter than the Gaussian's tails.
        CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.05));
        CHECK(fractionDiffering(drawn, expected, 8) <= 0.02);

        prDrawListClear(list);
        prDrawListInnerShadow(list, &shadow, {.color = PrColor{0, 0, 0, 0.8f}});
        drawn = device.render(list);
        expected = cpuRender(list, 128, 128);
        CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.03));
        CHECK(fractionDiffering(drawn, expected, 8) <= 0.03);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer blurs a shadow by the Gaussian") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // Compares the outer shadow of a square-cornered rectangle with the Gaussian's integral at each pixel's center.
        Device device(gpuDevice, 128, 128);
        PrDrawList* list = prDrawListCreate();
        PrDrawShadow shadow{};
        shadow.shape.rect = PrRect{32, 32, 96, 88};
        shadow.sigma = 8;
        prDrawListDropShadow(list, &shadow, {.color = PrColor{0, 0, 0, 1}});
        double sigma = 8;
        auto profile = [&](double x, double a, double b) {
            double scale = sigma * prF64Sqrt(2.0);
            return 0.5 * (prF64Erf((x - a) / scale) - prF64Erf((x - b) / scale));
        };
        double ink = 0;
        for (int y = 0; y < 128; ++y) {
            for (int x = 0; x < 128; ++x) {
                if (x >= 32 && x < 96 && y >= 32 && y < 88)
                    continue;
                ink += profile(x + 0.5, 32, 96) * profile(y + 0.5, 32, 88);
            }
        }
        CHECK(inked(device.render(list)) == doctest::Approx(ink).epsilon(0.015));
        prDrawListRelease(list);
    });
}

TEST_CASE("every renderer draws a blur, a shadow and a glow within the bounds that the list gives them") {
    // Narrow and wide sigmas, under a scale and a move by fractions of a pixel, with an offset and a spread. What each
    // drawing draws lies within the bounds that hit testing and invalidation read.
    const float sigmas[] = {0.3f, 1.5f, 3.9f, 6, 24};
    const PrRect content{150.3f, 150.6f, 290.2f, 290.7f};
    const PrColor fill{0.9f, 0.7f, 0.1f, 1};
    const PrColor tint{0.2f, 0.1f, 0.6f, 1};
    const PrAffine2 placed = prAffine2Concat(prAffine2Translate(PrVec2{0.37f, 0.61f}), prAffine2Scale(PrVec2{1.25f, 1.25f}));
    // The drawing of `kind` at `sigma`: a shadow, then a group under a blur, a drop shadow, an outer glow and a
    // feather.
    auto drawing = [&](float sigma, uint32_t kind) {
        PrDrawList* list = prDrawListCreate();
        prDrawListPushTransformAffine2(list, placed);
        if (kind == 0) {
            PrDrawShadow shadow{
                .shape = prCornerRectRound(content, 6),
                .offset = PrVec2{5.5f, -3.25f},
                .sigma = sigma,
                .spread = 2,
            };
            prDrawListDropShadow(list, &shadow, {.color = tint});
        } else {
            PrDrawFilterNode node{};
            switch (kind) {
                case 1:
                    node = nodeOf(PrDrawFilterKind_Blur);
                    node.blur.sigma = PrVec2{sigma, sigma * 0.5f};
                    break;
                case 2:
                    node = nodeOf(PrDrawFilterKind_DropShadow);
                    node.shadow = PrDrawFilterShadow{
                        .offset = PrVec2{-7.25f, 4.5f},
                        .sigma = PrVec2{sigma, sigma},
                        .color = prColor16FromColor(tint),
                    };
                    break;
                case 3:
                    node = nodeOf(PrDrawFilterKind_OuterGlow);
                    node.glow.sigma = sigma;
                    node.glow.spread = 3;
                    node.glow.color = prColor16FromColor(tint);
                    break;
                default:
                    node = nodeOf(PrDrawFilterKind_Feather);
                    node.feather = sigma;
                    break;
            }
            PrDrawGroup group = prDrawGroupDefault();
            group.filter = filterOf(node);
            prDrawListPushGroup(list, &group);
            prDrawListRect(list, content, {.color = fill});
            prDrawListPopGroup(list);
            prDrawFilterRelease(group.filter);
        }
        prDrawListPopTransform(list);
        prDrawListFreeze(list);
        return list;
    };
    // Nothing lies past the bounds, and what lies at their edges is too faint to show: on the cpu renderer once, and on
    // the device of each tier.
    for (float sigma : sigmas) {
        for (uint32_t kind = 0; kind < 5; ++kind) {
            CAPTURE(sigma);
            CAPTURE(kind);
            PrDrawList* list = drawing(sigma, kind);
            PrRect bounds = prDrawListBounds(list);
            Array<uint8_t> expected = cpuRender(list, 512, 512);
            CHECK(drawnOutside(expected, 512, bounds) == 0);
            CHECK(edgeLevel(expected, 512, bounds) == 0);
            prDrawListRelease(list);
        }
    }
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 512, 512);
        for (float sigma : sigmas) {
            for (uint32_t kind = 0; kind < 5; ++kind) {
                CAPTURE(sigma);
                CAPTURE(kind);
                PrDrawList* list = drawing(sigma, kind);
                PrRect bounds = prDrawListBounds(list);
                Array<uint8_t> drawn = device.render(list);
                CHECK(drawnOutside(drawn, 512, bounds) == 0);
                CHECK(edgeLevel(drawn, 512, bounds) == 0);
                prDrawListRelease(list);
            }
        }
    });
}

TEST_CASE("the fragment renderer tiles an image brush in the shader") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 64);
        // Quadrants of red, green, blue and white, a texel to a pixel.
        Array<uint8_t> texels(16 * 16 * 4);
        for (uint32_t y = 0; y < 16; ++y) {
            for (uint32_t x = 0; x < 16; ++x) {
                uint8_t* t = texels.data() + (y * 16 + x) * 4;
                uint32_t quadrant = (y < 8 ? 0 : 2) + (x < 8 ? 0 : 1);
                t[0] = quadrant == 0 || quadrant == 3 ? 255 : 0;
                t[1] = quadrant == 1 || quadrant == 3 ? 255 : 0;
                t[2] = quadrant >= 2 ? 255 : 0;
                t[3] = 255;
            }
        }
        const PrTextureSource* image =
            prTextureSourceCreateCopy(PrPixelView{texels.data(), 64, {16, 16}}, PrPixelFormat_Rgba8,
                PrTextureAlpha_Premultiplied);
        const PrDrawExtend modes[] = {PrDrawExtend_None, PrDrawExtend_Repeat, PrDrawExtend_Reflect};
        for (PrDrawExtend mode : modes) {
            CAPTURE(int(mode));
            auto record = [&](PrTextureCache* textures) {
                PrDrawList* list = prDrawListCreate();
                PrDrawBrush brush = prDrawBrushDefault(PrDrawBrushKind_Image);
                brush.image.source = imageIn(textures, image, PrRect{0, 0, 16, 16});
                brush.image.tiles.tile = PrRect{8, 8, 24, 24};
                brush.image.tiles.spacing = PrVec2{4, 4};
                brush.image.tiles.x = brush.image.tiles.y = mode;
                brush.image.sampling = PrDrawSampling_Nearest;
                prDrawListRect(list, PrRect{0, 0, 64, 64}, {.brush = &brush});
                return list;
            };
            PrDrawList* list = record(device.textures);
            PrDrawList* cpuList = record(harnessMemoryTextures());
            Array<uint8_t> drawn = device.render(list);
            Array<uint8_t> expected = cpuRender(cpuList, 64, 64);
            prDrawListRelease(cpuList);
            CHECK(fractionDiffering(drawn, expected, 8) <= 0.01);
            // After the backend drops the resources that it created on the device, the next frame recreates them.
            prDrawFrameDestroy(device.frame);
            device.frame = nullptr;
            prDrawRendererDropResources(device.renderer);
            CHECK(device.render(list) == drawn);
            prDrawListRelease(list);
        }
        prTextureSourceRelease(image);
    });
}

TEST_CASE("the fragment renderer composites groups through layers, with masks, operators and blend modes") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 96, 96);
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 96, 96}, {.color = PrColor{0.9f, 0.9f, 0.8f, 1}});
        // Overlapping shapes in a translucent group. The overlap does not darken.
        PrDrawGroup group = prDrawGroupDefault();
        group.opacity = 0.5f;
        prDrawListPushGroup(list, &group);
        prDrawListEllipse(list, PrVec2{30, 30}, PrVec2{20, 20}, 0, {.color = PrColor{0, 0, 1, 1}});
        prDrawListRect(list, PrRect{30, 30, 60, 60}, {.color = PrColor{1, 0, 0, 1}});
        prDrawListPopGroup(list);
        // A group masked by a gradient's luminance, blended by multiply.
        PrDrawColorStop stops[2] = {
            {.offset = 0, .color = PrColor{1, 1, 1, 1}},
            {.offset = 1, .color = PrColor{0, 0, 0, 1}},
        };
        PrDrawBrush brush = prDrawBrushLinear(PrVec2{50, 0}, PrVec2{90, 0}, stops, 2);
        PrDrawMask mask = prDrawMaskDefault(&brush);
        mask.mode = PrDrawMaskMode_Luminance;
        PrDrawGroup masked = prDrawGroupDefault();
        masked.blendMode = PrDrawBlendMode_Multiply;
        masked.mask = &mask;
        masked.bounds = PrRect{50, 50, 90, 90};
        prDrawListPushGroup(list, &masked);
        prDrawListRect(list, PrRect{50, 50, 90, 90}, {.color = PrColor{0, 0.6f, 0.2f, 1}});
        prDrawListPopGroup(list);
        // An operator on a single command acts where the command's shape covers. A group's operator reaches the group's
        // bounds, which here are the clip's bounds.
        prDrawListEllipse(list, PrVec2{80, 15}, PrVec2{10, 10}, 0,
            {.color = PrColor{0, 0, 0, 1}, .composite = PrDrawComposite_DestinationOut});
        prDrawListPushClipRect(list, PrRect{0, 70, 40, 96}, PrDrawEdges_Antialiased);
        prDrawListEllipse(list, PrVec2{20, 84}, PrVec2{12, 8}, 0,
            {.color = PrColor{1, 0, 1, 1}, .composite = PrDrawComposite_SourceIn});
        prDrawListPopClip(list);
        prDrawListPushClipRect(list, PrRect{60, 60, 96, 96}, PrDrawEdges_Antialiased);
        PrDrawGroup sourceIn = prDrawGroupDefault();
        sourceIn.composite = PrDrawComposite_SourceIn;
        prDrawListPushGroup(list, &sourceIn);
        prDrawListEllipse(list, PrVec2{78, 78}, PrVec2{8, 8}, 0, {.color = PrColor{0, 1, 1, 1}});
        prDrawListPopGroup(list);
        prDrawListPopClip(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 96, 96);
        CHECK(fractionDiffering(drawn, expected, 8) <= 0.01);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer clips to paths through a mask layer") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 64);
        PrDrawList* list = prDrawListCreate();
        PrPath* star = prPathCreate();
        for (int i = 0; i < 5; ++i) {
            float angle = -1.5708f + float(i) * 4 * 3.14159f / 5;
            PrVec2 p{32 + 28 * prF32Cos(angle), 32 + 28 * prF32Sin(angle)};
            if (i == 0)
                prPathMoveTo(star, p);
            else
                prPathLineTo(star, p);
        }
        prPathClose(star);
        prDrawListPushClipPath(list, star, PrPathFillRule_EvenOdd, PrDrawEdges_Antialiased);
        prDrawListPushClipRect(list, PrRect{10, 10, 50.5f, 60}, PrDrawEdges_Antialiased);
        prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = PrColor{0, 0, 0, 1}});
        prDrawListPopClip(list);
        prDrawListPopClip(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 64, 64);
        CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.01));
        // The miters of the fringe at the star's points cover a little more than the star's area.
        CHECK(fractionDiffering(drawn, expected, 24) <= 0.03);
        prPathDestroy(star);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer runs filters as steps through layers") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 128);
        PrDrawList* list = prDrawListCreate();
        PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
        blur.blur.sigma = PrVec2{4, 2};
        pushFiltered(list, PrRect{0, 0, 64, 64}, filterOf(blur), false);
        subject(list, PrRect{0, 0, 64, 64});
        prDrawListPopGroup(list);
        // A color matrix computed in linear light.
        PrDrawFilterNode matrix = nodeOf(PrDrawFilterKind_ColorMatrix, PrColorSpace_SrgbLinear);
        const float gray[20] = {0.2f, 0.7f, 0.1f, 0, 0, 0.2f, 0.7f, 0.1f, 0, 0, 0.2f, 0.7f, 0.1f, 0, 0, 0, 0, 0, 0.8f, 0};
        for (uint32_t k = 0; k < 20; ++k)
            matrix.matrix.m[k / 5][k % 5] = gray[k];
        pushFiltered(list, PrRect{64, 0, 128, 64}, filterOf(matrix), false);
        subject(list, PrRect{64, 0, 128, 64});
        prDrawListPopGroup(list);
        PrDrawFilterNode drop = nodeOf(PrDrawFilterKind_DropShadow);
        drop.shadow.offset = PrVec2{4, 5};
        drop.shadow.sigma = PrVec2{3, 3};
        drop.shadow.color = PrColor{0, 0, 0, 0.6f};
        pushFiltered(list, PrRect{0, 64, 64, 128}, filterOf(drop), false);
        subject(list, PrRect{0, 64, 64, 128});
        prDrawListPopGroup(list);
        PrDrawFilterNode noise = nodeOf(PrDrawFilterKind_Turbulence);
        noise.turbulence.baseFrequency = PrVec2{0.05f, 0.08f};
        noise.turbulence.octaves = 3;
        noise.turbulence.seed = 7;
        pushFiltered(list, PrRect{64, 64, 128, 128}, filterOf(noise), false);
        subject(list, PrRect{64, 64, 128, 128});
        prDrawListPopGroup(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 128, 128);
        // The cpu backend's blur is three box blurs, which fall short of the Gaussian's tails. This backend samples the
        // Gaussian.
        CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.03));
        CHECK(fractionDiffering(drawn, expected, 32) <= 0.005);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer blurs a wide sigma at a reduced resolution, within a bound of the Gaussian") {
    // A blur of the region by each edge mode, a blur of the group's bounds, blurs of different sigmas along each axis
    // and a blur in linear light.
    const BlurCase cases[] = {
        {PrImageEdgeMode_None, PrVec2{24, 24}, false, PrColorSpace_Srgb},
        {PrImageEdgeMode_None, PrVec2{20, 20}, true, PrColorSpace_Srgb},
        {PrImageEdgeMode_Duplicate, PrVec2{20, 20}, true, PrColorSpace_Srgb},
        {PrImageEdgeMode_Wrap, PrVec2{20, 20}, true, PrColorSpace_Srgb},
        {PrImageEdgeMode_Mirror, PrVec2{20, 20}, true, PrColorSpace_Srgb},
        {PrImageEdgeMode_None, PrVec2{40, 3}, false, PrColorSpace_Srgb},
        {PrImageEdgeMode_Mirror, PrVec2{2, 16}, true, PrColorSpace_Srgb},
        {PrImageEdgeMode_None, PrVec2{24, 24}, false, PrColorSpace_SrgbLinear},
    };
    checkBlurs(cases, kWideBlurLevels);
}

TEST_CASE("the fragment renderer blurs a narrow sigma by pairs of taps, within a bound of the Gaussian") {
    // Kernels of an odd and an even number of taps on each side, which pair the last tap with nothing or with its
    // neighbor; the group's bounds, which are the layer's edges, read past by each edge mode; and a blur in linear
    // light, whose input converts each tap and so reads them one at a time.
    const BlurCase cases[] = {
        {PrImageEdgeMode_None, PrVec2{1, 1}, false, PrColorSpace_Srgb},
        {PrImageEdgeMode_None, PrVec2{2, 2}, false, PrColorSpace_Srgb},
        {PrImageEdgeMode_Duplicate, PrVec2{3, 3}, false, PrColorSpace_Srgb},
        {PrImageEdgeMode_Wrap, PrVec2{3, 2}, false, PrColorSpace_Srgb},
        {PrImageEdgeMode_Mirror, PrVec2{3.5f, 1.5f}, false, PrColorSpace_Srgb},
        {PrImageEdgeMode_Mirror, PrVec2{3, 3}, true, PrColorSpace_Srgb},
        {PrImageEdgeMode_None, PrVec2{3, 3}, false, PrColorSpace_SrgbLinear},
    };
    checkBlurs(cases, kNarrowBlurLevels);
}

TEST_CASE("the fragment renderer draws a drop shadow as the source over its blurred and tinted alpha, offset") {
    // Narrow and wide sigmas, at an offset of fractions of a pixel, in sRGB and in linear light. A shadow whose blur
    // does not halve its input blurs at full resolution in two steps after the contents. One that is wider blurs
    // through halvings, within a bound of the Gaussian.
    struct Case {
        float sigma;
        PrColorSpace space;
        bool direct;
    };
    const Case cases[] = {
        {2, PrColorSpace_Srgb, true}, {3.5f, PrColorSpace_SrgbLinear, true}, {6, PrColorSpace_SrgbLinear, false},
        {12, PrColorSpace_Srgb, false}, {120, PrColorSpace_Srgb, false},
    };
    const PrVec2 offset{5.5f, -3.25f};
    const PrColor tint{0.2f, 0.1f, 0.6f, 0.8f};
    const PrColor fill{0.9f, 0.7f, 0.1f, 1};
    const PrIRect bounds{0, 0, 160, 128};
    const PrIRect box{50, 40, 110, 90};
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 160, 128);
        for (const Case& c : cases) {
            CAPTURE(c.sigma);
            CAPTURE(int(c.space));
            PrDrawList* list = prDrawListCreate();
            PrDrawFilterNode drop = nodeOf(PrDrawFilterKind_DropShadow, c.space);
            drop.shadow = PrDrawFilterShadow{
                .offset = offset,
                .sigma = PrVec2{c.sigma, c.sigma},
                .color = prColor16FromColor(tint),
            };
            pushFiltered(list, prRectFromIRect(bounds), filterOf(drop), false);
            prDrawListRect(list, prRectFromIRect(box), {.color = fill});
            prDrawListPopGroup(list);
            Floats alpha = floatsOf(160, 128);
            fillFloats(alpha, box, PrColor{0, 0, 0, 1});
            Floats blurred = gaussianOf(alpha, PrVec2{c.sigma, c.sigma}, PrImageEdgeMode_None, bounds);
            Floats expected = floatsOf(160, 128);
            for (uint32_t y = 0; y < 128; ++y) {
                for (uint32_t x = 0; x < 160; ++x) {
                    // The blurred alpha between the four pixels nearest the point moved back by the offset.
                    float cx = float(x) - offset.x;
                    float cy = float(y) - offset.y;
                    int32_t qx = int32_t(prF32Floor(cx));
                    int32_t qy = int32_t(prF32Floor(cy));
                    float tx = cx - float(qx);
                    float ty = cy - float(qy);
                    auto at = [&](int32_t px, int32_t py) {
                        if (px < 0 || py < 0 || px >= 160 || py >= 128)
                            return 0.0f;
                        return blurred.rgba[(uint32_t(py) * 160 + uint32_t(px)) * 4 + 3];
                    };
                    float a = (at(qx, qy) * (1 - tx) + at(qx + 1, qy) * tx) * (1 - ty) +
                        (at(qx, qy + 1) * (1 - tx) + at(qx + 1, qy + 1) * tx) * ty;
                    float shade = a * tint.a;
                    float shadow[4] = {tint.r * shade, tint.g * shade, tint.b * shade, shade};
                    bool inside = int32_t(x) >= box.left && int32_t(x) < box.right && int32_t(y) >= box.top &&
                        int32_t(y) < box.bottom;
                    float* o = &expected.rgba[(y * 160 + x) * 4];
                    if (inside) {
                        o[0] = fill.r;
                        o[1] = fill.g;
                        o[2] = fill.b;
                        o[3] = 1;
                    } else {
                        // On transparency, in linear light too, the shadow converts there and back unchanged.
                        for (uint32_t k = 0; k < 4; ++k)
                            o[k] = shadow[k];
                    }
                }
            }
            Array<uint8_t> drawn = device.render(list);
            // The shadow's alpha blurs in half floats, and only the result rounds to 8 bits.
            CHECK(largestDifference(drawn, expected, bounds) <= (c.direct ? 1 : kWideBlurLevels));
            uint32_t layers = device.stats().layerCauses[PrDrawLayerCause_Filter].count;
            if (c.direct)
                CHECK(layers == 3);
            else
                CHECK(layers > 3);
            prDrawListRelease(list);
        }
    });
}

TEST_CASE("the fragment renderer reads a layer moved by whole pixels from its place, without a step") {
    // A part of the contents, moved by whole pixels within the graph's region, then blurred.
    const PrIRect bounds{0, 0, 128, 96};
    const PrIRect part{20, 20, 70, 60};
    const PrColor fill{0.2f, 0.6f, 0.9f, 1};
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 96);
        PrDrawList* list = prDrawListCreate();
        PrDrawFilterNode identity = nodeOf(PrDrawFilterKind_ColorMatrix);
        for (uint32_t k = 0; k < 4; ++k)
            identity.matrix.m[k][k] = 1;
        identity.region = prRectFromIRect(part);
        PrDrawFilterNode move = nodeOf(PrDrawFilterKind_Offset);
        move.inputs[0] = 0;
        move.offset = PrVec2{9, 7};
        PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
        blur.inputs[0] = 1;
        blur.blur.sigma = PrVec2{2, 2};
        const PrDrawFilterNode nodes[] = {identity, move, blur};
        pushFiltered(list, prRectFromIRect(bounds), filterOf(nodes), false);
        prDrawListRect(list, PrRect{0, 0, 128, 96}, {.color = fill});
        prDrawListPopGroup(list);
        Floats input = floatsOf(128, 96);
        fillFloats(input, PrIRect{29, 27, 79, 67}, fill);
        Floats expected = gaussianOf(input, PrVec2{2, 2}, PrImageEdgeMode_None, bounds);
        Array<uint8_t> drawn = device.render(list);
        CHECK(largestDifference(drawn, expected, bounds) <= kNarrowBlurLevels);
        // The contents, the part, and a step of the blur along each axis.
        CHECK(device.stats().layerCauses[PrDrawLayerCause_Filter].count == 4);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer draws a composed chain of color filters as the chain's steps compute it") {
    // Grayscale at half strength, an inversion of 0.3 and an opacity of 0.6, which the filter composes into one matrix,
    // over colors opaque and translucent.
    PrAffine4 gray{};
    const float luminance[3] = {0.2126f, 0.7152f, 0.0722f};
    for (uint32_t r = 0; r < 3; ++r) {
        for (uint32_t c = 0; c < 3; ++c)
            gray.m[r][c] = 0.5f * luminance[c] + (r == c ? 0.5f : 0);
    }
    gray.m[3][3] = 1;
    PrDrawFilterNode matrix = nodeOf(PrDrawFilterKind_ColorMatrix);
    matrix.matrix = gray;
    PrDrawFilterNode invert = nodeOf(PrDrawFilterKind_ComponentTransfer);
    invert.inputs[0] = 0;
    for (uint32_t c = 0; c < 3; ++c)
        invert.transfer[c] = PrDrawTransfer{.kind = PrDrawTransferKind_Linear, .slope = 0.4f, .intercept = 0.3f};
    PrDrawFilterNode opacity = nodeOf(PrDrawFilterKind_ComponentTransfer);
    opacity.inputs[0] = 1;
    opacity.transfer[PrDrawChannel_A] = PrDrawTransfer{.kind = PrDrawTransferKind_Linear, .slope = 0.6f};
    const PrDrawFilterNode nodes[] = {matrix, invert, opacity};
    const PrColor colors[] = {{0.9f, 0.2f, 0.1f, 1}, {0.1f, 0.5f, 0.9f, 0.5f}, {1, 1, 1, 0.25f}, {0, 0, 0, 1}};
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 32);
        PrDrawList* list = prDrawListCreate();
        const PrDrawFilter* filter = filterOf(nodes);
        CHECK(prDrawFilterNodeCount(filter) == 1);
        pushFiltered(list, PrRect{0, 0, 128, 32}, filter, false);
        Floats expected = floatsOf(128, 32);
        for (uint32_t i = 0; i < 4; ++i) {
            PrIRect cell{int32_t(i) * 32, 0, int32_t(i) * 32 + 32, 32};
            prDrawListRect(list, prRectFromIRect(cell), {.color = colors[i]});
            // Each step unpremultiplies its input, transforms it, and clamps and premultiplies its result.
            float s[4] = {colors[i].r, colors[i].g, colors[i].b, colors[i].a};
            float out[4];
            for (uint32_t r = 0; r < 4; ++r)
                out[r] = prF32Clamp(gray.m[r][0] * s[0] + gray.m[r][1] * s[1] + gray.m[r][2] * s[2] + gray.m[r][3] * s[3],
                    0, 1);
            for (uint32_t c = 0; c < 3; ++c)
                out[c] = prF32Clamp(0.4f * out[c] + 0.3f, 0, 1);
            out[3] = prF32Clamp(0.6f * out[3], 0, 1);
            fillFloats(expected, cell, PrColor{out[0], out[1], out[2], out[3]});
        }
        prDrawListPopGroup(list);
        Array<uint8_t> drawn = device.render(list);
        // The contents are drawn into an 8-bit layer, and the result rounded to 8 bits.
        CHECK(largestDifference(drawn, expected, PrIRect{0, 0, 128, 32}) <= 1);
        // The matrix applies as the group's layer composites, so the group draws into one layer and takes no step.
        CHECK(device.stats().layerCauses[PrDrawLayerCause_Filter].count == 1);
        CHECK(pipelineStats(device.stats(), "filter").primitives == 0);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer runs point filters in linear light over translucent saturated colors, within a level") {
    // A gamma, which does not compose, then a saturation, both in linear light: the first step reads encoded color and
    // writes linear, the second reads linear and writes encoded.
    PrDrawFilterNode gamma = nodeOf(PrDrawFilterKind_ComponentTransfer, PrColorSpace_SrgbLinear);
    for (uint32_t c = 0; c < 3; ++c)
        gamma.transfer[c] = PrDrawTransfer{
            .kind = PrDrawTransferKind_Gamma,
            .amplitude = 0.9f,
            .exponent = 0.7f,
            .offset = 0.05f,
        };
    PrDrawFilterNode saturate = nodeOf(PrDrawFilterKind_ColorMatrix, PrColorSpace_SrgbLinear);
    saturate.inputs[0] = 0;
    const float luminance[3] = {0.2126f, 0.7152f, 0.0722f};
    for (uint32_t r = 0; r < 3; ++r) {
        for (uint32_t c = 0; c < 3; ++c)
            saturate.matrix.m[r][c] = 0.6f * luminance[c] + (r == c ? 0.4f : 0);
    }
    saturate.matrix.m[3][3] = 1;
    const PrDrawFilterNode nodes[] = {gamma, saturate};
    const PrColor colors[] = {{1, 0, 0, 0.2f}, {0, 0.9f, 0.1f, 0.5f}, {0.1f, 0, 1, 0.05f}, {1, 0.8f, 0, 0.75f}};
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 32);
        PrDrawList* list = prDrawListCreate();
        const PrDrawFilter* filter = filterOf(nodes);
        CHECK(prDrawFilterNodeCount(filter) == 2);
        pushFiltered(list, PrRect{0, 0, 128, 32}, filter, false);
        Floats expected = floatsOf(128, 32);
        for (uint32_t i = 0; i < 4; ++i) {
            PrIRect cell{int32_t(i) * 32, 0, int32_t(i) * 32 + 32, 32};
            prDrawListRect(list, prRectFromIRect(cell), {.color = colors[i]});
            // Each step reads straight color in linear light, transforms it, and clamps it.
            float s[3] = {colors[i].r, colors[i].g, colors[i].b};
            float g[3];
            for (uint32_t c = 0; c < 3; ++c)
                g[c] = prF32Clamp(0.9f * prF32Pow(prColorTransferDecode(PrColorTransfer_Srgb, s[c]), 0.7f) + 0.05f, 0, 1);
            float out[3];
            for (uint32_t r = 0; r < 3; ++r) {
                float l = prF32Clamp(saturate.matrix.m[r][0] * g[0] + saturate.matrix.m[r][1] * g[1] +
                    saturate.matrix.m[r][2] * g[2], 0, 1);
                out[r] = prColorTransferEncode(PrColorTransfer_Srgb, l);
            }
            fillFloats(expected, cell, PrColor{out[0], out[1], out[2], colors[i].a});
        }
        prDrawListPopGroup(list);
        Array<uint8_t> drawn = device.render(list);
        // The contents are drawn into an 8-bit layer and the result rounded to 8 bits; between the steps, the layer
        // holds linear light in half floats.
        CHECK(largestDifference(drawn, expected, PrIRect{0, 0, 128, 32}) <= 1.5);
        // Two steps, and no conversion of their own: the first decodes as it reads and the second encodes as it writes.
        CHECK(device.stats().layerCauses[PrDrawLayerCause_Filter].count == 3);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer converts color between primitives in different spaces, once on each edge") {
    // A blur in linear light, a color matrix in sRGB of the blur, and the matrix composited over the source in linear
    // light, over translucent saturated colors.
    PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur, PrColorSpace_SrgbLinear);
    blur.blur.sigma = PrVec2{3, 3};
    PrDrawFilterNode matrix = nodeOf(PrDrawFilterKind_ColorMatrix);
    matrix.inputs[0] = 0;
    const float luminance[3] = {0.2126f, 0.7152f, 0.0722f};
    for (uint32_t r = 0; r < 3; ++r) {
        for (uint32_t c = 0; c < 3; ++c)
            matrix.matrix.m[r][c] = -0.5f * luminance[c] + (r == c ? 1.5f : 0);
    }
    matrix.matrix.m[3][3] = 0.8f;
    PrDrawFilterNode over = nodeOf(PrDrawFilterKind_Composite, PrColorSpace_SrgbLinear);
    over.inputs[0] = 1;
    over.inputs[1] = PrDrawFilterInput_Source;
    over.composite = PrDrawComposite_SourceOver;
    const PrDrawFilterNode nodes[] = {blur, matrix, over};
    const PrColor colors[] = {{1, 0, 0, 0.3f}, {0, 0.9f, 0.1f, 0.6f}, {0.1f, 0, 1, 0.15f}, {1, 0.8f, 0, 0.8f}};
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 160, 64);
        PrDrawList* list = prDrawListCreate();
        const PrDrawFilter* filter = filterOf(nodes);
        CHECK(prDrawFilterNodeCount(filter) == 3);
        pushFiltered(list, PrRect{0, 0, 160, 64}, filter, false);
        Floats source = floatsOf(160, 64);
        for (uint32_t i = 0; i < 4; ++i) {
            PrIRect cell{16 + int32_t(i) * 32, 16, 16 + int32_t(i) * 32 + 32, 48};
            prDrawListRect(list, prRectFromIRect(cell), {.color = colors[i]});
            fillFloats(source, cell, colors[i]);
        }
        prDrawListPopGroup(list);
        // The blur of the source in linear light, encoded for the matrix, which reads straight color and clamps.
        Floats linearSource = source;
        convertFloats(linearSource, true);
        Floats expected = gaussianOf(linearSource, blur.blur.sigma, PrImageEdgeMode_None, PrIRect{0, 0, 160, 64});
        convertFloats(expected, false);
        for (uint32_t i = 0; i < expected.rgba.count(); i += 4) {
            float* p = &expected.rgba[i];
            float a = p[3];
            float s[4] = {a > 0 ? p[0] / a : 0, a > 0 ? p[1] / a : 0, a > 0 ? p[2] / a : 0, a};
            float out[4];
            for (uint32_t r = 0; r < 4; ++r)
                out[r] = prF32Clamp(matrix.matrix.m[r][0] * s[0] + matrix.matrix.m[r][1] * s[1] +
                    matrix.matrix.m[r][2] * s[2] + matrix.matrix.m[r][3] * s[3], 0, 1);
            for (uint32_t c = 0; c < 3; ++c)
                p[c] = out[c] * out[3];
            p[3] = out[3];
        }
        // The matrix over the source, in linear light.
        convertFloats(expected, true);
        for (uint32_t i = 0; i < expected.rgba.count(); i += 4) {
            float a = expected.rgba[i + 3];
            for (uint32_t c = 0; c < 4; ++c)
                expected.rgba[i + c] += linearSource.rgba[i + c] * (1 - a);
        }
        convertFloats(expected, false);
        Array<uint8_t> drawn = device.render(list);
        // The contents are drawn into an 8-bit layer and the result rounded to 8 bits, and the blur's cut kernel and
        // pairs add a fraction of a level.
        CHECK(largestDifference(drawn, expected, PrIRect{0, 0, 160, 64}) <= kNarrowBlurLevels);
        // The contents, the source converted to linear light for the blur's taps, the blur's two steps, the matrix,
        // which encodes the blur as it reads it, and the composite, which decodes its inputs as it reads them and
        // encodes its result as it writes it.
        CHECK(device.stats().layerCauses[PrDrawLayerCause_Filter].count == 6);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer applies a group's last color filter as the group composites, over its region") {
    // A matrix that makes transparency half-opaque gray, over a region within the group, and an opacity.
    PrAffine4 lift{};
    for (uint32_t k = 0; k < 4; ++k)
        lift.m[k][k] = 0.5f;
    for (uint32_t k = 0; k < 3; ++k)
        lift.m[k][4] = 0.25f;
    lift.m[3][4] = 0.5f;
    const PrIRect region{16, 8, 112, 56};
    const PrColor fill{0.8f, 0.3f, 0.2f, 1};
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 64);
        PrDrawList* list = prDrawListCreate();
        PrDrawFilterNode matrix = nodeOf(PrDrawFilterKind_ColorMatrix);
        matrix.matrix = lift;
        matrix.region = prRectFromIRect(region);
        pushFiltered(list, PrRect{0, 0, 128, 64}, filterOf(matrix), false);
        prDrawListRect(list, PrRect{40, 20, 80, 44}, {.color = fill});
        prDrawListPopGroup(list);
        Floats expected = floatsOf(128, 64);
        // Within the region, transparency becomes (0.25, 0.25, 0.25) at 0.5, and the fill (0.65, 0.4, 0.35) at 1.
        fillFloats(expected, region, PrColor{0.25f, 0.25f, 0.25f, 0.5f});
        fillFloats(expected, PrIRect{40, 20, 80, 44}, PrColor{0.65f, 0.4f, 0.35f, 1});
        Array<uint8_t> drawn = device.render(list);
        CHECK(largestDifference(drawn, expected, PrIRect{0, 0, 128, 64}) <= 1);
        CHECK(device.stats().layerCauses[PrDrawLayerCause_Filter].count == 1);
        prDrawListRelease(list);
        // An opacity within [0, 1] is the composite's color, which the Layer pipeline draws.
        list = prDrawListCreate();
        PrDrawFilterNode opacity = nodeOf(PrDrawFilterKind_ComponentTransfer);
        opacity.transfer[PrDrawChannel_A] = PrDrawTransfer{.kind = PrDrawTransferKind_Linear, .slope = 0.5f};
        pushFiltered(list, PrRect{0, 0, 128, 64}, filterOf(opacity), false);
        prDrawListRect(list, PrRect{40, 20, 80, 44}, {.color = fill});
        prDrawListPopGroup(list);
        expected = floatsOf(128, 64);
        fillFloats(expected, PrIRect{40, 20, 80, 44}, PrColor{fill.r, fill.g, fill.b, 0.5f});
        drawn = device.render(list);
        CHECK(largestDifference(drawn, expected, PrIRect{0, 0, 128, 64}) <= 1);
        CHECK(pipelineStats(device.stats(), "layer").primitives == 1);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer blurs an edge that moves by a pixel at a time alike, at a reduced resolution") {
    // Sigmas at the least that halves its input, and past it.
    const float sigmas[] = {4, 5, 9, 30};
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 256, 64);
        const PrIRect bounds{0, 0, 256, 64};
        for (float sigma : sigmas) {
            Array<uint8_t> first;
            for (int32_t shift = 0; shift < 8; ++shift) {
                CAPTURE(sigma);
                CAPTURE(shift);
                PrDrawList* list = prDrawListCreate();
                PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
                blur.blur.sigma = PrVec2{sigma, 0};
                pushFiltered(list, prRectFromIRect(bounds), filterOf(blur), false);
                PrIRect bar{100 + shift, 0, 160 + shift, 64};
                prDrawListRect(list, prRectFromIRect(bar), {.color = PrColor{1, 1, 1, 1}});
                prDrawListPopGroup(list);
                Floats input = floatsOf(256, 64);
                fillFloats(input, bar, PrColor{1, 1, 1, 1});
                Floats expected = gaussianOf(input, PrVec2{sigma, 0}, PrImageEdgeMode_None, bounds);
                Array<uint8_t> drawn = device.render(list);
                CHECK(largestDifference(drawn, expected, bounds) <= kWideBlurLevels);
            // The render moves with the bar: each pixel matches the first render's pixel `shift` to its left.
                if (shift == 0) {
                    first = drawn;
                } else {
                    uint32_t most = 0;
                    for (uint32_t y = 0; y < 64; ++y) {
                        for (uint32_t x = uint32_t(shift); x < 256; ++x) {
                            for (uint32_t k = 0; k < 4; ++k) {
                                uint32_t a = drawn[(y * 256 + x) * 4 + k];
                                uint32_t b = first[(y * 256 + x - uint32_t(shift)) * 4 + k];
                                most = max(most, a > b ? a - b : b - a);
                            }
                        }
                    }
                    CHECK(most <= 1);
                }
                prDrawListRelease(list);
            }
        }
    });
}

TEST_CASE("the fragment renderer blurs a narrow sigma at full resolution, as the Gaussian") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 96);
        const PrIRect bounds{0, 0, 128, 96};
        PrDrawList* list = prDrawListCreate();
        PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
        blur.blur.sigma = PrVec2{3.5f, 3};
        pushFiltered(list, prRectFromIRect(bounds), filterOf(blur), false);
        prDrawListRect(list, PrRect{30, 20, 90, 70}, {.color = PrColor{0.9f, 0.2f, 0.1f, 1}});
        prDrawListPopGroup(list);
        Floats input = floatsOf(128, 96);
        fillFloats(input, PrIRect{30, 20, 90, 70}, PrColor{0.9f, 0.2f, 0.1f, 1});
        Floats expected = gaussianOf(input, PrVec2{3.5f, 3}, PrImageEdgeMode_None, bounds);
        Array<uint8_t> drawn = device.render(list);
        CHECK(largestDifference(drawn, expected, bounds) <= kNarrowBlurLevels);
        // The group's contents and one step along each axis.
        CHECK(device.stats().layerCauses[PrDrawLayerCause_Filter].count == 3);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer blurs a backdrop of a wide sigma, within a bound of the Gaussian") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 256, 160);
        const PrIRect panel{40, 30, 220, 130};
        const PrColor colors[] = {{0.9f, 0.2f, 0.1f, 1}, {0.1f, 0.3f, 0.9f, 1}, {0.95f, 0.9f, 0.3f, 1}};
        const PrIRect bands[] = {{0, 0, 256, 160}, {60, 0, 130, 160}, {150, 50, 256, 90}};
        PrDrawList* list = prDrawListCreate();
        Floats under = floatsOf(256, 160);
        for (uint32_t i = 0; i < 3; ++i) {
            prDrawListRect(list, prRectFromIRect(bands[i]), {.color = colors[i]});
            fillFloats(under, bands[i], colors[i]);
        }
        // CSS's backdrop-filter reads past the backdrop's edges by mirroring.
        PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
        blur.blur.sigma = PrVec2{20, 20};
        blur.blur.edge = PrImageEdgeMode_Mirror;
        pushFiltered(list, prRectFromIRect(panel), filterOf(blur), true);
        prDrawListPopGroup(list);
        Floats blurred = gaussianOf(under, PrVec2{20, 20}, PrImageEdgeMode_Mirror, panel);
        for (int32_t y = panel.top; y < panel.bottom; ++y) {
            for (int32_t x = panel.left; x < panel.right; ++x) {
                uint32_t i = (uint32_t(y) * 256 + uint32_t(x)) * 4;
                for (uint32_t k = 0; k < 4; ++k)
                    under.rgba[i + k] = blurred.rgba[i + k];
            }
        }
        Array<uint8_t> drawn = device.render(list);
        CHECK(largestDifference(drawn, under, PrIRect{0, 0, 256, 160}) <= kWideBlurLevels);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer reuses a layer's texture for the frame's later layers once nothing reads it") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // Layers of their own, which the groups' passes draw in the order that the list draws the groups.
        Device device(gpuDevice, 128, 128, prDrawFragmentOptionsDefault(), PrDrawFragmentReferenceFlag_OwnLayers);
        PrDrawList* list = prDrawListCreate();
        // Groups one after another over the whole target, each blurred through layers that only it reads.
        constexpr uint32_t kGroups = 8;
        const PrIRect bounds{0, 0, 128, 128};
        Floats expected = floatsOf(128, 128);
        for (uint32_t i = 0; i < kGroups; ++i) {
            PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
            blur.blur.sigma = PrVec2{2, 2};
            pushFiltered(list, prRectFromIRect(bounds), filterOf(blur), false);
            int32_t x = int32_t(i % 4) * 32;
            int32_t y = int32_t(i / 4) * 64;
            PrIRect bar{x + 4, y + 4, x + 28, y + 60};
            PrColor color{0.2f + 0.1f * float(i), 0.4f, 0.9f, 1};
            prDrawListRect(list, prRectFromIRect(bar), {.color = color});
            prDrawListPopGroup(list);
            Floats input = floatsOf(128, 128);
            fillFloats(input, bar, color);
            Floats blurred = gaussianOf(input, PrVec2{2, 2}, PrImageEdgeMode_None, bounds);
            for (uint32_t k = 0; k < expected.rgba.count(); k += 4) {
                float a = blurred.rgba[k + 3];
                for (uint32_t c = 0; c < 4; ++c)
                    expected.rgba[k + c] = blurred.rgba[k + c] + expected.rgba[k + c] * (1 - a);
            }
        }
        Array<uint8_t> drawn = device.render(list);
        // Each group's layer is rounded to 8 bits, and so is the target after each composite.
        CHECK(largestDifference(drawn, expected, bounds) <= 2);
        PrDrawStats stats = device.stats();
        // Each group draws its contents into an 8-bit layer and two blur steps into half-float layers, each the
        // target's size. The pass into the target, which runs after every pass into a layer, reads each group's last
        // step, so those stay. The contents and the first step of each group are free once the group's last step is
        // drawn, and the next group takes their textures.
        REQUIRE(stats.layerCauses[PrDrawLayerCause_Filter].count == 3 * kGroups);
        uint64_t eight = 128 * 128 * 4;
        uint64_t half = 128 * 128 * 8;
        CHECK(stats.layerBytes == kGroups * half + half + eight);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer draws each filter step of small groups under one parent in one pass, however many") {
    // Drop shadows over small groups: each group's contents, its shadow's blur along x, and the step that blurs it
    // along y and composites the contents over it. Every group's layers share three passes, one for each.
    PrDrawFilterNode drop = nodeOf(PrDrawFilterKind_DropShadow);
    drop.shadow = PrDrawFilterShadow{.offset = {2, 3}, .sigma = {3, 3}, .color = PR_COLOR16(0, 0, 0, .5f)};
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 512, 512);
        const uint32_t counts[] = {2, 9, 40};
        for (uint32_t count : counts) {
            CAPTURE(count);
            const PrDrawFilter* filter = filterOf(drop);
            PrDrawList* list = prDrawListCreate();
            sharedGroups(list, count, 24, 40, 512, filter);
            prDrawFilterRelease(filter);
            device.render(list);
            PrDrawStats stats = device.stats();
            CHECK(stats.layers == 3 * count);
            CHECK(stats.sharedLayers == 3 * count);
            CHECK(stats.sharedPasses == 3);
            CHECK(stats.passes == 4);
            prDrawListRelease(list);
        }
    });
}

TEST_CASE("the fragment renderer reads a shared layer only within its box, whatever its neighbors hold") {
    // Groups whose contents fill their whole layers in contrasting colors, under filters that read past the edges of
    // their inputs: blurs under each edge mode, a move by whole pixels that the next step reads from another place, a
    // move by a fraction, and a drop shadow. Each filter computes within the group's bounds, or over the group's whole
    // layer. Each render matches that of layers of their own, which the device checks.
    struct Case {
        PrDrawFilterKind kind;
        PrImageEdgeMode edge;
        PrVec2 offset;
    };
    const Case cases[] = {
        {PrDrawFilterKind_Blur, PrImageEdgeMode_None, {}},
        {PrDrawFilterKind_Blur, PrImageEdgeMode_Duplicate, {}},
        {PrDrawFilterKind_Blur, PrImageEdgeMode_Wrap, {}},
        {PrDrawFilterKind_Blur, PrImageEdgeMode_Mirror, {}},
        {PrDrawFilterKind_Offset, PrImageEdgeMode_None, {3, -2}},
        {PrDrawFilterKind_Offset, PrImageEdgeMode_None, {2.5f, 1.25f}},
        {PrDrawFilterKind_Offset, PrImageEdgeMode_None, {-1.5f, -3.25f}},
        {PrDrawFilterKind_DropShadow, PrImageEdgeMode_None, {1.5f, 2}},
        {PrDrawFilterKind_DropShadow, PrImageEdgeMode_None, {-2.5f, -1.75f}},
    };
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 256, 256);
        for (const Case& c : cases) {
            CAPTURE(int(c.kind));
            CAPTURE(int(c.edge));
            CAPTURE(c.offset.x);
            PrDrawFilterNode nodes[2] = {nodeOf(c.kind), nodeOf(PrDrawFilterKind_Blur)};
            uint32_t count = 1;
            if (c.kind == PrDrawFilterKind_Blur) {
                nodes[0].blur = PrDrawFilterBlur{.sigma = {2, 2}, .edge = c.edge};
            } else if (c.kind == PrDrawFilterKind_Offset) {
                // The blur after the move reads the moved layer, which a move by whole pixels leaves in place.
                nodes[0].offset = c.offset;
                nodes[1].inputs[0] = 0;
                nodes[1].blur.sigma = PrVec2{1.5f, 1.5f};
                count = 2;
            } else {
                nodes[0].shadow = PrDrawFilterShadow{.offset = c.offset, .sigma = {2, 2}, .color = PR_COLOR16(0, 0, 0, 1)};
            }
            const PrDrawFilter* filter = filterOf(Span<const PrDrawFilterNode>(nodes, count));
            const float spills[] = {0, 40};
            for (float spill : spills) {
                CAPTURE(spill);
                PrDrawList* list = prDrawListCreate();
                sharedGroups(list, 12, 20, 2, 256, filter, spill);
                device.render(list);
                CHECK(device.stats().sharedLayers >= 12);
                prDrawListRelease(list);
            }
            prDrawFilterRelease(filter);
        }
    });
}

TEST_CASE("the fragment renderer shares the layers of the groups on each side of a backdrop, not across it") {
    // Small drop-shadowed groups, a group whose backdrop reads what the target holds there, and more small groups. The
    // backdrop splits the list, so the groups before it draw before the split, and those after it after.
    PrDrawFilterNode drop = nodeOf(PrDrawFilterKind_DropShadow);
    drop.shadow = PrDrawFilterShadow{.offset = {2, 3}, .sigma = {3, 3}, .color = PR_COLOR16(0, 0, 0, .5f)};
    PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
    blur.blur.sigma = PrVec2{3, 3};
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 256, 256);
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 256, 256}, {.color = PrColor{0.9f, 0.8f, 0.6f, 1}});
        const PrDrawFilter* shadow = filterOf(drop);
        sharedGroups(list, 6, 20, 16, 256, shadow);
        pushFiltered(list, PrRect{20, 100, 236, 140}, filterOf(blur), true);
        prDrawListRect(list, PrRect{20, 100, 236, 140}, {.color = PrColor{1, 1, 1, 0.3f}});
        prDrawListPopGroup(list);
        prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{0, 150}));
        sharedGroups(list, 6, 20, 16, 256, shadow);
        prDrawListPopTransform(list);
        prDrawFilterRelease(shadow);
        device.render(list);
        PrDrawStats stats = device.stats();
        CHECK(stats.listSplits == 1);
        // Three passes for each side's groups.
        CHECK(stats.sharedLayers == 36);
        CHECK(stats.sharedPasses == 6);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer draws a large group's layers in passes of their own beside small groups") {
    PrDrawFilterNode drop = nodeOf(PrDrawFilterKind_DropShadow);
    drop.shadow = PrDrawFilterShadow{.offset = {2, 3}, .sigma = {3, 3}, .color = PR_COLOR16(0, 0, 0, .5f)};
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 512, 512);
        PrDrawList* list = prDrawListCreate();
        const PrDrawFilter* filter = filterOf(drop);
        sharedGroups(list, 4, 24, 40, 512, filter);
        // A group past the size that shares a layer.
        PrRect large{40, 120, 440, 480};
        prDrawFilterRetain(filter);
        pushFiltered(list, large, filter, false);
        prDrawListRect(list, large, {.color = PrColor{0.2f, 0.5f, 0.9f, 1}});
        prDrawListPopGroup(list);
        prDrawFilterRelease(filter);
        device.render(list);
        PrDrawStats stats = device.stats();
        CHECK(stats.layers == 15);
        CHECK(stats.sharedLayers == 12);
        CHECK(stats.sharedPasses == 3);
        CHECK(stats.passes == 1 + 3 + 3);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer sizes a filtered group's layers to the bounds that its list gives it") {
    // Filters that keep transparency, and one that does not, over small contents in a large target, each in a group
    // whose list gives it its contents' bounds, and in a group bounded to the target, which draws into layers over the
    // clip as a group without bounds did.
    PrDrawFilterNode shadow = nodeOf(PrDrawFilterKind_DropShadow);
    shadow.shadow = PrDrawFilterShadow{.offset = {24, 30}, .sigma = {4, 4}, .color = PR_COLOR16(0, 0, 0, 0.8f)};
    PrDrawFilterNode narrow = nodeOf(PrDrawFilterKind_Blur, PrColorSpace_SrgbLinear);
    narrow.blur.sigma = PrVec2{3, 2};
    PrDrawFilterNode wide = nodeOf(PrDrawFilterKind_Blur);
    wide.blur.sigma = PrVec2{9, 9};
    PrDrawFilterNode dilate = nodeOf(PrDrawFilterKind_Morphology);
    dilate.morphology = PrDrawFilterMorphology{.radius = {3, 2}, .op = PrDrawMorphologyOp_Dilate};
    PrDrawFilterNode flood = nodeOf(PrDrawFilterKind_Flood);
    flood.flood = PR_COLOR16(0.2f, 0.4f, 0.9f, 0.5f);
    PrDrawFilterNode in = nodeOf(PrDrawFilterKind_Composite);
    in.inputs[0] = 0;
    in.composite = PrDrawComposite_SourceIn;
    PrDrawFilterNode under = nodeOf(PrDrawFilterKind_Composite);
    under.inputs[1] = 0;
    const PrDrawFilterNode tinted[] = {flood, in};
    const PrDrawFilterNode backed[] = {flood, under};
    struct Case {
        const PrDrawFilter* filter;
        bool keeps;
    };
    const Case cases[] = {
        {filterOf(shadow), true}, {filterOf(narrow), true}, {filterOf(wide), true}, {filterOf(dilate), true},
        {filterOf(tinted), true}, {filterOf(backed), false},
    };
    const PrRect target{0, 0, 256, 256};
    auto record = [&](const Case& c, bool bounded) {
        PrDrawList* list = prDrawListCreate();
        PrDrawGroup group = prDrawGroupDefault();
        group.filter = c.filter;
        if (bounded)
            group.bounds = target;
        prDrawListPushGroup(list, &group);
        prDrawListRect(list, PrRect{40, 40, 72, 72}, {.color = PrColor{0.9f, 0.2f, 0.1f, 1}});
        prDrawListEllipse(list, PrVec2{70, 70}, PrVec2{12, 9}, 0, {.color = PrColor{0.1f, 0.6f, 0.2f, 0.7f}});
        prDrawListPopGroup(list);
        return list;
    };
    onEachTier([&](PrGpuDevice* gpuDevice) {
        for (const Case& c : cases) {
            CAPTURE(prDrawFilterNodes(c.filter)[prDrawFilterNodeCount(c.filter) - 1].kind);
            PrDrawList* derived = record(c, false);
            PrDrawList* bounded = record(c, true);
            Device device(gpuDevice, 256, 256);
            Array<uint8_t> drawn = device.render(derived);
            PrDrawLayerStats tight = device.stats().layerCauses[PrDrawLayerCause_Filter];
            Array<uint8_t> expected = device.render(bounded);
            PrDrawLayerStats clip = device.stats().layerCauses[PrDrawLayerCause_Filter];
            // A blur reads pairs of texels through the sampler, whose weights between texels are rounded by where the
            // layer lies, so that a pixel may differ by a level.
            CHECK(maxChannelDifference(drawn, expected) <= 1);
            CHECK(fractionDiffering(drawn, expected, 0) <= 0.005);
            if (c.keeps) {
                // The contents span 42 pixels with antialiasing, and the shadow reaches 46 more on one axis.
                CHECK(tight.pixels <= tight.count * uint64_t(42 + 2 * 46 + 2) * uint64_t(42 + 2 * 46 + 2));
                CHECK(tight.pixels * 4 < clip.pixels);
            } else {
                CHECK(tight.pixels >= clip.pixels);
            }
            prDrawListRelease(derived);
            prDrawListRelease(bounded);
        }
    });
    for (const Case& c : cases)
        prDrawFilterRelease(c.filter);
}

TEST_CASE("the fragment renderer cuts a filter's result to its region, and floods the whole region") {
    // A drop shadow whose region cuts it, and a flood under the contents over a region larger than them, each in a
    // group without bounds over small contents, as the cpu backend draws them.
    PrDrawFilterNode shadow = nodeOf(PrDrawFilterKind_DropShadow);
    shadow.shadow = PrDrawFilterShadow{.offset = {24, 30}, .sigma = {4, 4}, .color = PR_COLOR16(0, 0, 0, 1)};
    PrDrawFilterNode flood = nodeOf(PrDrawFilterKind_Flood);
    flood.flood = PR_COLOR16(0.2f, 0.4f, 0.9f, 1);
    PrDrawFilterNode over = nodeOf(PrDrawFilterKind_Composite);
    over.inputs[1] = 0;
    const PrDrawFilterNode backed[] = {flood, over};
    auto regioned = [](Span<const PrDrawFilterNode> nodes, PrRect region) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        prDrawFilterBuilderSetRegion(builder, region);
        for (const PrDrawFilterNode& node : nodes)
            prDrawFilterBuilderAdd(builder, &node);
        const PrDrawFilter* filter = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        return filter;
    };
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 256, 128);
        PrDrawList* list = prDrawListCreate();
        PrDrawGroup cut = prDrawGroupDefault();
        cut.filter = regioned(Span<const PrDrawFilterNode>(&shadow, 1), PrRect{0, 0, 80, 128});
        prDrawListPushGroup(list, &cut);
        prDrawListRect(list, PrRect{20, 20, 52, 52}, {.color = PrColor{0.9f, 0.2f, 0.1f, 1}});
        prDrawListPopGroup(list);
        prDrawFilterRelease(cut.filter);
        PrDrawGroup flooded = prDrawGroupDefault();
        flooded.filter = regioned(backed, PrRect{140, 10, 250, 120});
        prDrawListPushGroup(list, &flooded);
        prDrawListRect(list, PrRect{180, 50, 200, 70}, {.color = PrColor{0.9f, 0.2f, 0.1f, 1}});
        prDrawListPopGroup(list);
        prDrawFilterRelease(flooded.filter);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 256, 128);
        auto alphaAt = [&](uint32_t x, uint32_t y) { return drawn[(y * 256 + x) * 4 + 3]; };
        // The shadow reaches to the region's edge and no further.
        CHECK(alphaAt(70, 70) > 128);
        CHECK(alphaAt(79, 70) > 0);
        CHECK(alphaAt(82, 70) == 0);
        // The flood fills its region, far past the contents.
        CHECK(alphaAt(142, 12) == 255);
        CHECK(alphaAt(248, 118) == 255);
        CHECK(alphaAt(138, 12) == 0);
        // The cpu backend's blur is three box blurs, which fall short of the Gaussian's tails.
        CHECK(fractionDiffering(drawn, expected, 32) <= 0.01);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer blurs progressively over a wide sigma as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 256, 128);
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 256, 128}, {.color = PrColor{0.95f, 0.95f, 0.9f, 1}});
        for (uint32_t i = 0; i < 6; ++i)
            subject(list, PrRect{float(i) * 44, 30, float(i) * 44 + 64, 94});
        PrDrawColorStop stops[2] = {
            {.offset = 0, .color = PrColor{0, 0, 0, 0}},
            {.offset = 1, .color = PrColor{0, 0, 0, 1}},
        };
        PrDrawFilterNode progressive = nodeOf(PrDrawFilterKind_ProgressiveBlur);
        progressive.progressive.sigma = 24;
        progressive.progressive.brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{256, 0}, stops, 2);
        pushFiltered(list, PrRect{0, 0, 256, 128}, filterOf(progressive), true);
        prDrawListPopGroup(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 256, 128);
        // The two renderers approximate a wide Gaussian differently: the cpu backend by three box blurs, and this one
        // at a reduced resolution. They agree within a few levels where the blur is narrow, and within a sixteenth of
        // the range where it is widest.
        CHECK(fractionDiffering(drawn, expected, 16) <= 0.01);
        CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.01));
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer lights a surface as cpu does, under a transform that scales its axes differently") {
    // Returns a lighting node of `kind`, cast by `light`, in white.
    auto lighting = [](PrDrawLightingKind kind, PrDrawLight light) {
        PrDrawFilterNode node = nodeOf(PrDrawFilterKind_Lighting);
        node.lighting = PrDrawFilterLighting{
            .kind = kind,
            .surfaceScale = 4,
            .constant = 1,
            .specularExponent = 8,
            .color = prColor16FromColor(PrColor{1, 1, 1, 1}),
            .light = light,
        };
        return node;
    };
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 128);
        PrDrawList* list = prDrawListCreate();
        // A spot and a point light, in group spaces stretched twice as wide as they are tall, where a light's angles
        // hold only if its vectors are measured in the group's units.
        PrDrawLight spot{
            .kind = PrDrawLightKind_Spot,
            .position = PrVec3{16, 20, 30},
            .pointsAt = PrVec3{16, 40, 0},
            .spotExponent = 1,
            .coneAngle = 0.5f,
        };
        PrDrawLight point{.kind = PrDrawLightKind_Point, .position = PrVec3{40, 16, 20}};
        prDrawListPushTransformAffine2(list, prAffine2Scale(PrVec2{2, 1}));
        pushFiltered(list, PrRect{0, 0, 32, 64}, filterOf(lighting(PrDrawLightingKind_Diffuse, spot)), false);
        subject(list, PrRect{-8, 0, 56, 64});
        prDrawListPopGroup(list);
        pushFiltered(list, PrRect{32, 0, 64, 64}, filterOf(lighting(PrDrawLightingKind_Specular, point)), false);
        subject(list, PrRect{24, 0, 88, 64});
        prDrawListPopGroup(list);
        prDrawListPopTransform(list);
        PrDrawLight distant{.kind = PrDrawLightKind_Distant, .azimuth = 0.8f, .elevation = 0.6f};
        pushFiltered(list, PrRect{0, 64, 128, 128}, filterOf(lighting(PrDrawLightingKind_Diffuse, distant)), false);
        subject(list, PrRect{32, 64, 96, 128});
        prDrawListPopGroup(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 128, 128);
        CHECK(fractionDiffering(drawn, expected, 16) <= 0.01);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer reads past an input's region by its edge mode, and displaces by a map in its space, as cpu does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 64);
        PrDrawList* list = prDrawListCreate();
        // A region of the subject at the cell's top left, blurred across the cell by each edge mode.
        PrImageEdgeMode edges[3] = {PrImageEdgeMode_Duplicate, PrImageEdgeMode_Wrap, PrImageEdgeMode_Mirror};
        for (uint32_t i = 0; i < 3; ++i) {
            PrRect cell{float(i) * 32, 0, float(i) * 32 + 32, 32};
            PrDrawFilterNode part = nodeOf(PrDrawFilterKind_Offset);
            part.region = PrRect{cell.left + 4, 4, cell.left + 20, 20};
            PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
            blur.inputs[0] = 0;
            blur.blur.sigma = PrVec2{2, 2};
            blur.blur.edge = edges[i];
            const PrDrawFilterNode nodes[] = {part, blur};
            pushFiltered(list, cell, filterOf(nodes), false);
            prDrawListRect(list, PrRect{cell.left + 4, 4, cell.left + 12, 20}, {.color = PrColor{0.9f, 0.2f, 0.1f, 1}});
            prDrawListRect(list, PrRect{cell.left + 12, 4, cell.left + 20, 20}, {.color = PrColor{0.1f, 0.3f, 0.9f, 1}});
            prDrawListPopGroup(list);
        }
        // A map whose red, in linear light, moves the subject to the right.
        PrDrawFilterNode map = nodeOf(PrDrawFilterKind_Flood, PrColorSpace_SrgbLinear);
        map.flood = prColor16FromColor(PrColor{0.5f, 0.5f, 0.5f, 0.5f});
        PrDrawFilterNode displace = nodeOf(PrDrawFilterKind_DisplacementMap, PrColorSpace_SrgbLinear);
        displace.inputs[1] = 0;
        displace.displacement = PrDrawFilterDisplacement{.scale = 20, .x = PrDrawChannel_R, .y = PrDrawChannel_A};
        const PrDrawFilterNode nodes[] = {map, displace};
        pushFiltered(list, PrRect{96, 0, 128, 64}, filterOf(nodes), false);
        prDrawListRect(list, PrRect{96, 8, 112, 56}, {.color = PrColor{0.5f, 0.6f, 0.2f, 1}});
        prDrawListPopGroup(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 128, 64);
        CHECK(fractionDiffering(drawn, expected, 32) <= 0.01);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer stitches turbulence over its tile as cpu does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 64);
        PrDrawList* list = prDrawListCreate();
        // Two tiles, each stitched over its own region, whose lattice wraps at bounds past the lattice's mask.
        for (uint32_t i = 0; i < 2; ++i) {
            PrRect cell{float(i) * 64, 0, float(i) * 64 + 64, 64};
            PrDrawFilterNode noise = nodeOf(PrDrawFilterKind_Turbulence);
            noise.region = cell;
            noise.turbulence.baseFrequency = PrVec2{0.05f, 0.08f};
            noise.turbulence.octaves = 3;
            noise.turbulence.seed = 7;
            noise.turbulence.kind = i == 0 ? PrDrawTurbulenceKind_FractalNoise : PrDrawTurbulenceKind_Turbulence;
            noise.turbulence.stitch = true;
            pushFiltered(list, cell, filterOf(noise), false);
            subject(list, cell);
            prDrawListPopGroup(list);
        }
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 128, 64);
        CHECK(fractionDiffering(drawn, expected, 4) <= 0.005);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer filters what lies beneath a group as its backdrop") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 64);
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 128, 64}, {.color = PrColor{0.95f, 0.95f, 0.9f, 1}});
        subject(list, PrRect{0, 0, 64, 64});
        subject(list, PrRect{64, 0, 128, 64});
        PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
        blur.blur.sigma = PrVec2{5, 5};
        pushFiltered(list, PrRect{8, 8, 56, 56}, filterOf(blur), true);
        prDrawListRect(list, PrRect{8, 8, 56, 56}, {.color = PrColor{1, 1, 1, 0.3f}});
        prDrawListPopGroup(list);
        // The backdrop is sharp at the top and most blurred at the bottom.
        PrDrawColorStop stops[2] = {
            {.offset = 0, .color = PrColor{0, 0, 0, 0}},
            {.offset = 1, .color = PrColor{0, 0, 0, 1}},
        };
        PrDrawFilterNode progressive = nodeOf(PrDrawFilterKind_ProgressiveBlur);
        progressive.progressive.sigma = 8;
        progressive.progressive.brush = prDrawBrushLinear(PrVec2{0, 4}, PrVec2{0, 60}, stops, 2);
        pushFiltered(list, PrRect{68, 4, 124, 60}, filterOf(progressive), true);
        prDrawListPopGroup(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 128, 64);
        // The cpu backend's box blurs fall short of the Gaussian's tails here, too.
        CHECK(fractionDiffering(drawn, expected, 32) <= 0.005);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer clears to a translucent color, mixing with what lies beneath only at a clip's edges") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 32);
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 64, 32}, {.color = PrColor{0.2f, 0.4f, 0.8f, 1}});
        // Whole pixels: the color replaces what lies there.
        prDrawListClearRect(list, PrRect{4, 4, 28, 28}, prColor16FromColor(PrColor{1, 0.5f, 0, 0.5f}));
        // Turned, so that its edges cover pixels in part.
        prDrawListPushTransformAffine2(list, prAffine2Concat(prAffine2Rotate(0.4f), prAffine2Translate(PrVec2{46, 16})));
        prDrawListClearRect(list, PrRect{-10, -10, 10, 10}, prColor16FromColor(PrColor{0, 0, 0, 0}));
        prDrawListPopTransform(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 64, 32);
        // The turned edges' coverage differs from the cpu backend's by a few levels.
        CHECK(fractionDiffering(drawn, expected, 16) <= 0.01);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer stacks backdrops, each reading what lies beneath it, as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 64);
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 128, 64}, {.color = PrColor{0.95f, 0.95f, 0.9f, 1}});
        subject(list, PrRect{0, 0, 64, 64});
        subject(list, PrRect{64, 0, 128, 64});
        PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
        blur.blur.sigma = PrVec2{3, 3};
        PrDrawFilterNode invert = nodeOf(PrDrawFilterKind_ColorMatrix);
        const float matrix[20] = {-1, 0, 0, 0, 1, 0, -1, 0, 0, 1, 0, 0, -1, 0, 1, 0, 0, 0, 1, 0};
        for (uint32_t i = 0; i < 20; ++i)
            invert.matrix.m[i / 5][i % 5] = matrix[i];
        // Nested: the inner backdrop reads what the outer group drew over its own backdrop.
        pushFiltered(list, PrRect{8, 8, 56, 56}, filterOf(blur), true);
        prDrawListRect(list, PrRect{8, 8, 56, 56}, {.color = PrColor{1, 1, 1, 0.3f}});
        pushFiltered(list, PrRect{20, 20, 44, 44}, filterOf(invert), true);
        prDrawListRect(list, PrRect{24, 24, 40, 40}, {.color = PrColor{0.1f, 0.6f, 0.1f, 0.5f}});
        prDrawListPopGroup(list);
        prDrawListPopGroup(list);
        // Siblings that overlap: the second reads the first where they meet, and blends by multiply.
        pushFiltered(list, PrRect{68, 4, 108, 44}, filterOf(blur), true);
        prDrawListRect(list, PrRect{68, 4, 108, 44}, {.color = PrColor{1, 1, 1, 0.2f}});
        prDrawListPopGroup(list);
        PrDrawGroup multiply = prDrawGroupDefault();
        multiply.bounds = PrRect{84, 20, 124, 60};
        multiply.backdrop = filterOf(invert);
        multiply.blendMode = PrDrawBlendMode_Multiply;
        prDrawListPushGroup(list, &multiply);
        prDrawListRect(list, PrRect{90, 26, 118, 54}, {.color = PrColor{0.9f, 0.8f, 0.2f, 0.6f}});
        prDrawListPopGroup(list);
        prDrawFilterRelease(multiply.backdrop);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 128, 64);
        // The cpu backend's box blurs fall short of the Gaussian's tails.
        CHECK(fractionDiffering(drawn, expected, 32) <= 0.005);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer reads a backdrop through an isolated group that is not a root, as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawFilterNode invert = nodeOf(PrDrawFilterKind_ColorMatrix);
        const float matrix[20] = {-1, 0, 0, 0, 1, 0, -1, 0, 0, 1, 0, 0, -1, 0, 1, 0, 0, 0, 1, 0};
        for (uint32_t i = 0; i < 20; ++i)
            invert.matrix.m[i / 5][i % 5] = matrix[i];
        const PrDrawFilter* filter = filterOf(invert);
        // The group draws into a layer, since a square in it blends. A backdrop inside reads the square beneath the
        // group through the layer, unless the group is a backdrop root.
        const bool roots[] = {false, true};
        for (bool root : roots) {
            CAPTURE(root);
            Device device(gpuDevice, 64, 64);
            PrDrawList* list = prDrawListCreate();
            prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = PrColor{0.95f, 0.95f, 0.9f, 1}});
            prDrawListRect(list, PrRect{8, 8, 32, 32}, {.color = PrColor{0.8f, 0.1f, 0.1f, 1}});
            PrDrawGroup isolated = prDrawGroupDefault();
            isolated.isolated = true;
            isolated.backdropRoot = root;
            prDrawListPushGroup(list, &isolated);
            prDrawListRect(list, PrRect{28, 28, 52, 52},
                {.color = PrColor{0.1f, 0.6f, 0.1f, 1}, .blendMode = PrDrawBlendMode_Multiply});
            PrDrawGroup inner = prDrawGroupDefault();
            inner.bounds = PrRect{16, 16, 48, 48};
            inner.backdrop = filter;
            prDrawListPushGroup(list, &inner);
            prDrawListRect(list, PrRect{16, 16, 48, 48}, {.color = PrColor{1, 1, 0, 0.25f}});
            prDrawListPopGroup(list);
            prDrawListPopGroup(list);
            Array<uint8_t> drawn = device.render(list);
            Array<uint8_t> expected = cpuRender(list, 64, 64);
            CHECK(fractionDiffering(drawn, expected, 4) == 0);
            prDrawListRelease(list);
        }
        prDrawFilterRelease(filter);
    });
}

TEST_CASE("the fragment renderer composites a group in sRGB-linear as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 32);
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 64, 32}, {.color = PrColor{0, 0, 0.2f, 1}});
        PrDrawGroup group = prDrawGroupDefault();
        group.space = PrColorSpace_SrgbLinear;
        group.opacity = 0.75f;
        prDrawListPushGroup(list, &group);
        prDrawListEllipse(list, PrVec2{20, 16}, PrVec2{14, 12}, 0, {.color = PrColor{1, 0.8f, 0.4f, 0.6f}});
        prDrawListPopGroup(list);
        group.opacity = 1;
        group.blendMode = PrDrawBlendMode_Screen;
        prDrawListPushGroup(list, &group);
        prDrawListRect(list, PrRect{36, 4, 60, 28}, {.color = PrColor{0.5f, 0.5f, 0.5f, 1}});
        prDrawListPopGroup(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 64, 32);
        CHECK(fractionDiffering(drawn, expected, 4) <= 0.01);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer reads what the host provides beneath a render at its place, as a texture or drawn again") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // Stripes, and over them at (16, 0) a panel whose backdrop inverts what lies beneath it and what the panel drew
        // before it.
        constexpr uint32_t kWidth = 48;
        constexpr uint32_t kHeight = 16;
        constexpr uint32_t kPanel = 16;
        constexpr int32_t kAt = 16;
        Device device(gpuDevice, kWidth, kHeight);
        PrDrawList* background = prDrawListCreate();
        for (uint32_t x = 0; x < kWidth; x += 4) {
            PrColor color = (x / 4) % 2 == 0 ? PrColor{0.8f, 0.2f, 0.2f, 1} : PrColor{0.2f, 0.2f, 0.8f, 1};
            prDrawListRect(background, PrRect{float(x), 0, float(x + 4), float(kHeight)}, {.color = color});
        }
        PrDrawList* shifted = prDrawListCreate();
        prDrawListPushTransformAffine2(shifted, prAffine2Translate(PrVec2{-float(kAt), 0}));
        for (uint32_t x = 0; x < kWidth; x += 4) {
            PrColor color = (x / 4) % 2 == 0 ? PrColor{0.8f, 0.2f, 0.2f, 1} : PrColor{0.2f, 0.2f, 0.8f, 1};
            prDrawListRect(shifted, PrRect{float(x), 0, float(x + 4), float(kHeight)}, {.color = color});
        }
        prDrawListPopTransform(shifted);
        PrDrawList* panel = prDrawListCreate();
        prDrawListRect(panel, PrRect{2, 2, 8, 8}, {.color = PrColor{0.1f, 0.7f, 0.1f, 1}});
        PrDrawFilterNode invert = nodeOf(PrDrawFilterKind_ColorMatrix);
        invert.inputs[0] = PrDrawFilterInput_Backdrop;
        const float matrix[20] = {-1, 0, 0, 0, 1, 0, -1, 0, 0, 1, 0, 0, -1, 0, 1, 0, 0, 0, 1, 0};
        for (uint32_t i = 0; i < 20; ++i)
            invert.matrix.m[i / 5][i % 5] = matrix[i];
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{1, 1, 15, 15};
        group.backdrop = filterOf(invert);
        prDrawListPushGroup(panel, &group);
        prDrawListRect(panel, PrRect{4, 4, 12, 12}, {.color = PrColor{1, 1, 1, 0.5f}});
        prDrawListPopGroup(panel);
        prDrawFilterRelease(group.backdrop);

        // A second backend redraws the background, in the way that a host would draw its own content.
        PrDrawRenderer* redraw = createRenderer(device.gpuDevice);
        PrDrawFrame* again = nullptr;
        PrDrawFrame* backgroundTarget = nullptr;
        PrDrawFrame* overTexture = nullptr;
        PrDrawFrame* overRedraw = nullptr;
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8), PrUVec2{kWidth, kHeight},
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture backgroundTexture{};
        PrGpuTexture second{};
        REQUIRE(prGpuTextureCreate(device.gpuDevice, &desc, &backgroundTexture) == PrStatus_Ok);
        REQUIRE(prGpuTextureCreate(device.gpuDevice, &desc, &second) == PrStatus_Ok);

        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device.gpuDevice, nullptr, &commands));
        PrDrawTarget whole{.extent = {kWidth, kHeight}, .format = PrPixelFormat_Rgba8, .commands = commands};
        if (backgroundTarget == nullptr)
            backgroundTarget = prDrawFrameCreate(device.renderer);
        REQUIRE(prDrawFramePrepare(backgroundTarget, background, &whole) == PrStatus_Ok);
        PrGpuPassDesc backgroundPass = prGpuPassDescColor(backgroundTexture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
        PrGpuPass* pass = beginPass(commands, &backgroundPass);
        prDrawFrameRender(backgroundTarget, pass, PrIVec2{0, 0});
        endPass(pass, &backgroundPass);
        PrDrawBeneath texture{};
        texture.kind = PrDrawBeneathKind_Texture;
        texture.texture = backgroundTexture;
        texture.extent = prGpuTextureExtent(device.gpuDevice, backgroundTexture);
        texture.origin = PrIVec2{kAt, 0};
        PrDrawTarget part{.extent = {kPanel, kPanel}, .format = PrPixelFormat_Rgba8, .commands = commands};
        if (again == nullptr)
            again = prDrawFrameCreate(redraw);
        REQUIRE(prDrawFramePrepare(again, shifted, &part) == PrStatus_Ok);
        PrDrawBeneath drawn{};
        drawn.kind = PrDrawBeneathKind_Draw;
        drawn.draw = renderBeneath;
        drawn.context = again;
        part.beneath = &texture;
        if (overTexture == nullptr)
            overTexture = prDrawFrameCreate(device.renderer);
        REQUIRE(prDrawFramePrepare(overTexture, panel, &part) == PrStatus_Ok);
        part.beneath = &drawn;
        if (overRedraw == nullptr)
            overRedraw = prDrawFrameCreate(device.renderer);
        REQUIRE(prDrawFramePrepare(overRedraw, panel, &part) == PrStatus_Ok);
        PrDrawFrame* panels[2] = {overTexture, overRedraw};
        PrGpuTexture frames[2] = {device.texture, second};
        for (uint32_t i = 0; i < 2; ++i) {
            PrGpuPassDesc framePass = prGpuPassDescColor(frames[i], PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
            pass = beginPass(commands, &framePass);
            prDrawFrameRender(backgroundTarget, pass, PrIVec2{0, 0});
            prDrawFrameRender(panels[i], pass, PrIVec2{kAt, 0});
            endPass(pass, &framePass);
        }
        gpuSubmitAndWait(commands);
        Array<uint8_t> results[2];
        for (uint32_t i = 0; i < 2; ++i) {
            results[i].resize(size_t(kWidth) * kHeight * 4);
            PrPixels out{results[i].data(), size_t(kWidth) * 4, {kWidth, kHeight}};
            gpuTextureRead(device.gpuDevice, frames[i], PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, out);
        }

        // The cpu backend reads what lies beneath from the pixels it draws into.
        Array<uint8_t> expected = cpuRender(background, kWidth, kHeight);
        PrDrawRenderer* cpu = prDrawCpuCreate(harnessMemoryDevice(), nullptr);
        PrPixels place{expected.data() + size_t(kAt) * 4, size_t(kWidth) * 4, {kPanel, kPanel}};
        REQUIRE(prDrawRendererRenderPixels(cpu, panel, place, PrPixelFormat_Rgba8) == PrStatus_Ok);
        prDrawRendererDestroy(cpu);
        CHECK(results[0] == results[1]);
        // The backdrop reads the host's texture under the panel's layer without a pass to combine them. Redrawing what
        // lies beneath takes one pass into one layer, and nothing else.
        CHECK(prDrawFrameStats(overRedraw).passes == prDrawFrameStats(overTexture).passes + 1);
        CHECK(prDrawFrameStats(overRedraw).layers == prDrawFrameStats(overTexture).layers + 1);
        CHECK(fractionDiffering(results[0], expected, 2) == 0);
        // The inverted red stripe beneath the panel is cyan, and the stripes beside it are unchanged.
        CHECK(int(results[0][(5 * kWidth + 17) * 4 + 1]) > 150);
        CHECK(results[0][(5 * kWidth + 1) * 4] == expected[(5 * kWidth + 1) * 4]);
        // Preparing again returns the resources that the last preparation took, except the host's texture.
        REQUIRE(prGpuCommandsBegin(device.gpuDevice, nullptr, &commands));
        part.commands = commands;
        part.beneath = &texture;
        if (overTexture == nullptr)
            overTexture = prDrawFrameCreate(device.renderer);
        CHECK(prDrawFramePrepare(overTexture, panel, &part) == PrStatus_Ok);
        gpuSubmitAndWait(commands);

        prGpuTextureRelease(device.gpuDevice, second);
        prGpuTextureRelease(device.gpuDevice, backgroundTexture);
        prDrawFrameDestroy(overRedraw);
        prDrawFrameDestroy(overTexture);
        prDrawFrameDestroy(backgroundTarget);
        prDrawFrameDestroy(again);
        prDrawRendererDestroy(redraw);
        prDrawListRelease(panel);
        prDrawListRelease(shifted);
        prDrawListRelease(background);
    });
}

TEST_CASE("the fragment renderer reads the host's texture alone beneath a backdrop where the list drew nothing") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // The host's columns, copied into the target before the pass, and a backdrop over them that inverts them.
        constexpr uint32_t kSize = 16;
        Device device(gpuDevice, kSize, kSize);
        Array<uint8_t> columns(size_t(kSize) * kSize * 4);
        for (uint32_t i = 0; i < kSize * kSize; ++i) {
            bool red = (i % kSize) / 4 % 2 == 0;
            columns[i * 4] = red ? 200 : 40;
            columns[i * 4 + 1] = 60;
            columns[i * 4 + 2] = red ? 40 : 200;
            columns[i * 4 + 3] = 255;
        }
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8), PrUVec2{kSize, kSize},
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture host{};
        REQUIRE(prGpuTextureCreate(device.gpuDevice, &desc, &host) == PrStatus_Ok);
        PrPixels texels{columns.data(), size_t(kSize) * 4, {kSize, kSize}};
        prGpuTextureWrite(device.gpuDevice, host, PrIVec2{0, 0}, prPixelsView(texels));
        PrDrawList* list = prDrawListCreate();
        PrDrawFilterNode invert = nodeOf(PrDrawFilterKind_ColorMatrix);
        invert.inputs[0] = PrDrawFilterInput_Backdrop;
        const float matrix[20] = {-1, 0, 0, 0, 1, 0, -1, 0, 0, 1, 0, 0, -1, 0, 1, 0, 0, 0, 1, 0};
        for (uint32_t i = 0; i < 20; ++i)
            invert.matrix.m[i / 5][i % 5] = matrix[i];
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{2, 2, 14, 14};
        group.backdrop = filterOf(invert);
        prDrawListPushGroup(list, &group);
        prDrawListPopGroup(list);
        prDrawFilterRelease(group.backdrop);

        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device.gpuDevice, nullptr, &commands));
        PrDrawBeneath beneath{};
        beneath.kind = PrDrawBeneathKind_Texture;
        beneath.texture = host;
        beneath.extent = prGpuTextureExtent(device.gpuDevice, host);
        PrDrawTarget prepared{
            .extent = {kSize, kSize},
            .format = PrPixelFormat_Rgba8,
            .commands = commands,
            .beneath = &beneath,
        };
        if (device.frame == nullptr)
            device.frame = prDrawFrameCreate(device.renderer);
        REQUIRE(prDrawFramePrepare(device.frame, list, &prepared) == PrStatus_Ok);
        copyTexture(commands, host, device.texture);
        PrGpuPassDesc passDesc = prGpuPassDescColor(device.texture, PrGpuLoad_Keep, PrColor{});
        PrGpuPass* pass = beginPass(commands, &passDesc);
        prDrawFrameRender(device.frame, pass, PrIVec2{0, 0});
        endPass(pass, &passDesc);
        gpuSubmitAndWait(commands);
        Array<uint8_t> drawn(columns.count());
        PrPixels out{drawn.data(), size_t(kSize) * 4, {kSize, kSize}};
        gpuTextureRead(device.gpuDevice, device.texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, out);

        Array<uint8_t> expected = columns;
        PrDrawRenderer* cpu = prDrawCpuCreate(harnessMemoryDevice(), nullptr);
        PrPixels into{expected.data(), size_t(kSize) * 4, {kSize, kSize}};
        REQUIRE(prDrawRendererRenderPixels(cpu, list, into, PrPixelFormat_Rgba8) == PrStatus_Ok);
        prDrawRendererDestroy(cpu);
        CHECK(fractionDiffering(drawn, expected, 2) == 0);
        CHECK(int(drawn[(8 * kSize + 8) * 4]) == 255 - 200);
        prDrawListRelease(list);
        prGpuTextureRelease(device.gpuDevice, host);
    });
}

TEST_CASE("the fragment renderer reads what lies beneath a turned group, as a texture or drawn again") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // The host's columns, beneath a group turned a quarter turn about the center. The group's backdrop moves what
        // lies beneath along the group's x axis, which points down on the device.
        constexpr uint32_t kSize = 32;
        Device device(gpuDevice, kSize, kSize);
        PrDrawList* columns = prDrawListCreate();
        for (uint32_t x = 0; x < kSize; x += 4) {
            PrColor color = (x / 4) % 2 == 0 ? PrColor{0.8f, 0.2f, 0.2f, 1} : PrColor{0.2f, 0.2f, 0.8f, 1};
            prDrawListRect(columns, PrRect{float(x), 0, float(x + 4), float(kSize / 2)}, {.color = color});
        }
        PrDrawList* list = prDrawListCreate();
        PrDrawFilterNode offset = nodeOf(PrDrawFilterKind_Offset);
        offset.inputs[0] = PrDrawFilterInput_Backdrop;
        offset.offset = PrVec2{6, 0};
        PrAffine2 turn = prAffine2Concat(
            prAffine2Concat(prAffine2Translate(PrVec2{-16, -16}), prAffine2Rotate(3.14159265f / 2)),
            prAffine2Translate(PrVec2{16, 16}));
        prDrawListPushTransformAffine2(list, turn);
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{4, 4, 28, 28};
        group.backdrop = filterOf(offset);
        prDrawListPushGroup(list, &group);
        prDrawListPopGroup(list);
        prDrawListPopTransform(list);
        prDrawFilterRelease(group.backdrop);

        // The host's texture of the columns, and a frame of another backend that redraws them.
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8), PrUVec2{kSize, kSize},
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture host{};
        PrGpuTexture second{};
        REQUIRE(prGpuTextureCreate(device.gpuDevice, &desc, &host) == PrStatus_Ok);
        REQUIRE(prGpuTextureCreate(device.gpuDevice, &desc, &second) == PrStatus_Ok);
        PrDrawRenderer* redraw = createRenderer(device.gpuDevice);
        PrDrawFrame* hostTarget = nullptr;
        PrDrawFrame* again = nullptr;
        PrDrawFrame* overRedraw = nullptr;
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device.gpuDevice, nullptr, &commands));
        PrDrawTarget whole{.extent = {kSize, kSize}, .format = PrPixelFormat_Rgba8, .commands = commands};
        if (hostTarget == nullptr)
            hostTarget = prDrawFrameCreate(redraw);
        REQUIRE(prDrawFramePrepare(hostTarget, columns, &whole) == PrStatus_Ok);
        if (again == nullptr)
            again = prDrawFrameCreate(redraw);
        REQUIRE(prDrawFramePrepare(again, columns, &whole) == PrStatus_Ok);
        PrGpuPassDesc hostPass = prGpuPassDescColor(host, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
        PrGpuPass* pass = beginPass(commands, &hostPass);
        prDrawFrameRender(hostTarget, pass, PrIVec2{0, 0});
        endPass(pass, &hostPass);
        PrDrawBeneath texture{};
        texture.kind = PrDrawBeneathKind_Texture;
        texture.texture = host;
        texture.extent = prGpuTextureExtent(device.gpuDevice, host);
        PrDrawBeneath drawn{};
        drawn.kind = PrDrawBeneathKind_Draw;
        drawn.draw = renderBeneath;
        drawn.context = again;
        whole.beneath = &texture;
        if (device.frame == nullptr)
            device.frame = prDrawFrameCreate(device.renderer);
        REQUIRE(prDrawFramePrepare(device.frame, list, &whole) == PrStatus_Ok);
        whole.beneath = &drawn;
        if (overRedraw == nullptr)
            overRedraw = prDrawFrameCreate(device.renderer);
        REQUIRE(prDrawFramePrepare(overRedraw, list, &whole) == PrStatus_Ok);
        PrDrawFrame* renders[2] = {device.frame, overRedraw};
        PrGpuTexture frames[2] = {device.texture, second};
        for (uint32_t i = 0; i < 2; ++i) {
            copyTexture(commands, host, frames[i]);
            PrGpuPassDesc framePass = prGpuPassDescColor(frames[i], PrGpuLoad_Keep, PrColor{});
            pass = beginPass(commands, &framePass);
            prDrawFrameRender(renders[i], pass, PrIVec2{0, 0});
            endPass(pass, &framePass);
        }
        gpuSubmitAndWait(commands);
        Array<uint8_t> results[2];
        for (uint32_t i = 0; i < 2; ++i) {
            results[i].resize(size_t(kSize) * kSize * 4);
            PrPixels out{results[i].data(), size_t(kSize) * 4, {kSize, kSize}};
            gpuTextureRead(device.gpuDevice, frames[i], PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, out);
        }

        Array<uint8_t> expected = cpuRender(columns, kSize, kSize);
        PrDrawRenderer* cpu = prDrawCpuCreate(harnessMemoryDevice(), nullptr);
        PrPixels into{expected.data(), size_t(kSize) * 4, {kSize, kSize}};
        REQUIRE(prDrawRendererRenderPixels(cpu, list, into, PrPixelFormat_Rgba8) == PrStatus_Ok);
        prDrawRendererDestroy(cpu);
        CHECK(results[0] == results[1]);
        CHECK(fractionDiffering(results[0], expected, 8) <= 0.01);
        // The columns reach below their own bottom, moved down by the backdrop.
        CHECK(results[0][(20 * kSize + 10) * 4 + 3] == 255);

        prDrawFrameDestroy(overRedraw);
        prDrawFrameDestroy(again);
        prDrawFrameDestroy(hostTarget);
        prDrawRendererDestroy(redraw);
        prGpuTextureRelease(device.gpuDevice, second);
        prGpuTextureRelease(device.gpuDevice, host);
        prDrawListRelease(list);
        prDrawListRelease(columns);
    });
}

TEST_CASE("the fragment renderer reads a solid color beneath a render as the cpu backend reads pixels of it") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // A disc, and a backdrop that inverts what lies beneath it: both the disc and the color that the pass clears
        // to.
        constexpr uint32_t kSize = 32;
        const PrColor color{0.9f, 0.6f, 0.1f, 1};
        Device device(gpuDevice, kSize, kSize);
        PrDrawList* list = prDrawListCreate();
        prDrawListEllipse(list, PrVec2{12, 12}, PrVec2{8, 8}, 0, {.color = PrColor{0.1f, 0.2f, 0.8f, 1}});
        PrDrawFilterNode invert = nodeOf(PrDrawFilterKind_ColorMatrix);
        invert.inputs[0] = PrDrawFilterInput_Backdrop;
        const float matrix[20] = {-1, 0, 0, 0, 1, 0, -1, 0, 0, 1, 0, 0, -1, 0, 1, 0, 0, 0, 1, 0};
        for (uint32_t i = 0; i < 20; ++i)
            invert.matrix.m[i / 5][i % 5] = matrix[i];
        // The backdrop's region is where it draws.
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        prDrawFilterBuilderSetRegion(builder, PrRect{8, 8, 28, 28});
        prDrawFilterBuilderAdd(builder, &invert);
        PrDrawGroup group = prDrawGroupDefault();
        group.backdrop = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        prDrawListPushGroup(list, &group);
        prDrawListPopGroup(list);
        prDrawFilterRelease(group.backdrop);

        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device.gpuDevice, nullptr, &commands));
        PrDrawBeneath beneath{};
        beneath.color = color;
        PrDrawTarget prepared{
            .extent = {kSize, kSize},
            .format = PrPixelFormat_Rgba8,
            .commands = commands,
            .beneath = &beneath,
        };
        if (device.frame == nullptr)
            device.frame = prDrawFrameCreate(device.renderer);
        REQUIRE(prDrawFramePrepare(device.frame, list, &prepared) == PrStatus_Ok);
        PrGpuPassDesc desc = prGpuPassDescColor(device.texture, PrGpuLoad_Clear, PrColor{color.r, color.g, color.b, color.a});
        PrGpuPass* pass = beginPass(commands, &desc);
        prDrawFrameRender(device.frame, pass, PrIVec2{0, 0});
        endPass(pass, &desc);
        gpuSubmitAndWait(commands);
        Array<uint8_t> drawn(size_t(kSize) * kSize * 4);
        PrPixels out{drawn.data(), size_t(kSize) * 4, {kSize, kSize}};
        gpuTextureRead(device.gpuDevice, device.texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, out);

        Array<uint8_t> expected(drawn.count());
        for (uint32_t i = 0; i < expected.count(); i += 4) {
            expected[i] = drawn[0];
            expected[i + 1] = drawn[1];
            expected[i + 2] = drawn[2];
            expected[i + 3] = drawn[3];
        }
        PrDrawRenderer* cpu = prDrawCpuCreate(harnessMemoryDevice(), nullptr);
        PrPixels into{expected.data(), size_t(kSize) * 4, {kSize, kSize}};
        REQUIRE(prDrawRendererRenderPixels(cpu, list, into, PrPixelFormat_Rgba8) == PrStatus_Ok);
        prDrawRendererDestroy(cpu);
        // The disc's edge differs by the backends' coverage, in the same way as for fills.
        CHECK(fractionDiffering(drawn, expected, 12) == 0);
        // Beneath the backdrop and beside the disc, the color is inverted.
        CHECK(int(drawn[(24 * kSize + 24) * 4 + 2]) > 200);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer composites a knockout group's children against its initial state") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 64);
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = PrColor{0.9f, 0.9f, 0.8f, 1}});
        PrDrawGroup group = prDrawGroupDefault();
        group.knockout = true;
        prDrawListPushGroup(list, &group);
        prDrawListEllipse(list, PrVec2{24, 28}, PrVec2{16, 16}, 0, {.color = PrColor{0, 0, 1, 0.5f}});
        prDrawListEllipse(list, PrVec2{40, 36}, PrVec2{16, 16}, 0, {.color = PrColor{1, 0, 0, 0.5f}});
        prDrawListPopGroup(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 64, 64);
        CHECK(fractionDiffering(drawn, expected, 8) <= 0.01);
        // Where the shapes overlap, only the later shape covers the group's initial state, so the result is half the
        // background's blue.
        const uint8_t* overlap = drawn.data() + (size_t(32) * 64 + 32) * 4;
        CHECK(absDifference(overlap[2], uint8_t(102)) <= 2);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer fills paths alike whether tessellated, in strips or in tiles") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* list = prDrawListCreate();
        // Overlapping contours under each rule, curves, a thin stroke and a path crossing the target's edge.
        PrPath* star = prPathCreate();
        for (int i = 0; i < 5; ++i) {
            float angle = -1.5708f + float(i) * 4 * 3.14159f / 5;
            PrVec2 p{40 + 34 * prF32Cos(angle), 40 + 34 * prF32Sin(angle)};
            if (i == 0)
                prPathMoveTo(star, p);
            else
                prPathLineTo(star, p);
        }
        prPathClose(star);
        prDrawListPath(list, star, PrPathFillRule_EvenOdd, {.color = PrColor{0.8f, 0.1f, 0.1f, 1}});
        prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{70, 3.3f}));
        prDrawListPath(list, star, PrPathFillRule_NonZero, {.color = PrColor{0.1f, 0.2f, 0.8f, 0.7f}});
        prDrawListPopTransform(list);
        PrPath* wave = prPathCreate();
        prPathMoveTo(wave, PrVec2{-10, 100});
        prPathCubicTo(wave, PrVec2{30, 60}, PrVec2{60, 140}, PrVec2{150, 96.5f});
        PrDrawStroke stroke = prDrawStrokeDefault();
        stroke.shape.width = 1.5f;
        stroke.shape.join = PrPathJoin_Round;
        stroke.shape.startCap = stroke.shape.endCap = stroke.shape.dashCap = PrPathCap_Round;
        prDrawListPath(list, wave, PrPathFillRule_NonZero, {.color = PrColor{0, 0.5f, 0.2f, 1}, .stroke = &stroke});
        Array<uint8_t> expected = cpuRender(list, 144, 112);
        PrDrawFragmentPaths modes[] = {
            PrDrawFragmentPaths_Tessellate, PrDrawFragmentPaths_Strips,
            PrDrawFragmentPaths_Tiles,
        };
        for (PrDrawFragmentPaths paths : modes) {
            Device device(gpuDevice, 144, 112, paths);
            Array<uint8_t> drawn = device.render(list);
            INFO("paths " << int(paths));
            CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.005));
            // Strips and tiles compute the rasterizer's coverage. Tessellation flattens curves more coarsely, and the
            // miters of its fringe cover a little more at sharp points.
            CHECK(fractionDiffering(drawn, expected, paths == PrDrawFragmentPaths_Tessellate ? 40 : 16) <= 0.005);
        }
        prPathDestroy(wave);
        prPathDestroy(star);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer draws glyphs from the atlas as the cpu backend fills them, in a color or a brush") {
    // A gradient across the text, from red to blue, which each glyph samples where it lies.
    const PrDrawColorStop stops[] = {
        {.offset = 0, .color = PR_COLOR16(0.9f, 0.1f, 0.1f, 1)},
        {.offset = 1, .color = PR_COLOR16(0.1f, 0.1f, 0.9f, 1)},
    };
    const PrDrawBrush across = prDrawBrushLinear(PrVec2{4, 0}, PrVec2{124, 0}, stops, 2);
    const PrDrawPaint paints[] = {{.color = PR_COLOR16(0.1f, 0.1f, 0.1f, 1)}, {.brush = &across}};
    onEachTier([&](PrGpuDevice* gpuDevice) {
        for (const PrDrawPaint& paint : paints) {
            CAPTURE(paint.brush != nullptr);
            const PrFont* font = load("NotoSans[wdth,wght].ttf");
            PrDrawList* list = prDrawListCreate();
            const char* text = "Handgloves";
            Array<PrFontGlyph> glyphs;
            float x = 4.3f;
            for (const char* c = text; *c != 0; ++c) {
                uint16_t id = prFontCodePointGlyph(font, uint32_t(*c));
                glyphs.push(PrFontGlyph{id, {x, 30.6f}});
                x += prFontGlyphAdvance(font, id, 0) * 22;
            }
            PrFontGlyphRun run{};
            run.font = font;
            run.size = 22;
            run.glyphs = glyphs.data();
            run.glyphCount = glyphs.count();
            prDrawListGlyphs(list, &run, PrVec2{}, paint);
            Device device(gpuDevice, 128, 40);
            Array<uint8_t> drawn = device.render(list);
            Array<uint8_t> expected = cpuRender(list, 128, 40);
            CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.01));
        // Glyphs land within an eighth of a pixel of where they are drawn, in the colors that the paint gives there.
            CHECK(fractionDiffering(drawn, expected, 48) <= 0.01);
            prDrawListRelease(list);
            prFontRelease(font);
        }
    });
}

TEST_CASE("the fragment renderer draws small paths from the atlas as the cpu backend fills and strokes them") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // Icons on a grid of 24 units, at several sizes and offsets within a pixel. The last offset is between quarter
        // pixels.
        PrPath* check = prPathCreate();
        prPathMoveTo(check, PrVec2{20, 6});
        prPathLineTo(check, PrVec2{9, 17});
        prPathLineTo(check, PrVec2{4, 12});
        PrPath* circle = prPathCreate();
        prPathAddEllipse(circle, PrVec2{12, 12}, PrVec2{9, 9}, 0);
        PrPath* star = prPathCreate();
        for (int i = 0; i < 5; ++i) {
            float angle = -1.5708f + float(i) * 4 * 3.14159f / 5;
            PrVec2 p{12 + 10 * prF32Cos(angle), 12 + 10 * prF32Sin(angle)};
            if (i == 0)
                prPathMoveTo(star, p);
            else
                prPathLineTo(star, p);
        }
        prPathClose(star);
        PrDrawStroke stroke = prDrawStrokeDefault();
        stroke.shape.width = 2;
        stroke.shape.join = PrPathJoin_Round;
        stroke.shape.startCap = stroke.shape.endCap = PrPathCap_Round;
        PrDrawStroke inside = stroke;
        inside.align = PrDrawStrokeAlign_Inside;
        PrDrawList* list = prDrawListCreate();
        const float sizes[] = {12, 16, 20, 24, 37};
        const PrVec2 offsets[] = {{0, 0}, {0.25f, 0.5f}, {0.75f, 0.25f}, {0.4f, 0.9f}};
        float y = 2;
        for (PrVec2 offset : offsets) {
            float x = 2;
            for (float size : sizes) {
                PrAffine2 scale = prAffine2Scale(PrVec2{size / 24, size / 24});
                prDrawListPushTransformAffine2(list,
                    prAffine2Concat(scale, prAffine2Translate(PrVec2{x + offset.x, y + offset.y})));
                prDrawListPath(list, check, PrPathFillRule_NonZero, {.color = PrColor{0.1f, 0.1f, 0.1f, 1}, .stroke = &stroke});
                prDrawListPopTransform(list);
                prDrawListPushTransformAffine2(list,
                    prAffine2Concat(scale, prAffine2Translate(PrVec2{x + offset.x, y + 40 + offset.y})));
                prDrawListPath(list, circle, PrPathFillRule_NonZero, {.color = PrColor{0.1f, 0.4f, 0.8f, 1}, .stroke = &inside});
                prDrawListPath(list, star, PrPathFillRule_EvenOdd, {.color = PrColor{0.8f, 0.2f, 0.1f, 0.7f}});
                prDrawListPopTransform(list);
                x += size + 6;
            }
            y += 80;
        }
        Array<uint8_t> expected = cpuRender(list, 128, 320);
        Device device(gpuDevice, 128, 320, PrDrawFragmentPaths_Tiles);
        // The second frame draws the coverage that the first frame rasterized.
        for (int frame = 0; frame < 2; ++frame) {
            Array<uint8_t> drawn = device.render(list);
            INFO("frame " << frame);
            CHECK(prDrawFrameStats(device.frame).pathFills == (frame == 0 ? 60u : 0u));
            CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.005));
            // Paths land within an eighth of a pixel of where they are drawn, and exactly at quarter pixels.
            CHECK(fractionDiffering(drawn, expected, 48) <= 0.01);
        }
        prDrawListRelease(list);
        prPathDestroy(star);
        prPathDestroy(circle);
        prPathDestroy(check);
    });
}

TEST_CASE("the fragment renderer samples a whole image whose tiles cover the plane as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // Tiles that abut and pad, repeat or reflect need no sampler that is transparent past the texture's edge.
        const TiledTexels whole[] = {{PrRect{0, 0, 12, 10}, PrVec2{0, 0}}};
        const PrDrawExtend modes[] = {PrDrawExtend_Pad, PrDrawExtend_Repeat, PrDrawExtend_Reflect};
        checkImageSampling(gpuDevice, whole, modes);
    });
}

TEST_CASE("the fragment renderer samples images whose tiles leave gaps as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // A part of the image, and the whole image as spaced tiles, in every tile mode.
        const TiledTexels spaced[] = {{PrRect{1, 1, 11, 9}, PrVec2{2, 3}}, {PrRect{0, 0, 12, 10}, PrVec2{2, 3}}};
        const PrDrawExtend modes[] = {PrDrawExtend_None, PrDrawExtend_Pad, PrDrawExtend_Repeat, PrDrawExtend_Reflect};
        checkImageSampling(gpuDevice, spaced, modes);
        // The whole image as tiles that abut. The tiles do not extend past the first tile.
        const TiledTexels whole[] = {{PrRect{0, 0, 12, 10}, PrVec2{0, 0}}};
        const PrDrawExtend none[] = {PrDrawExtend_None};
        checkImageSampling(gpuDevice, whole, none);
    });
}

TEST_CASE("the fragment renderer draws a run of instances that read more textures than a draw binds, as cpu does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // Twelve images, each a pattern of its own, drawn in one run of instances. Through slots, the run takes several
        // draws, each binding the textures that its instances read.
        constexpr uint32_t kImages = 12;
        const PrTextureSource* images[kImages] = {};
        for (uint32_t i = 0; i < kImages; ++i) {
            uint8_t texels[4 * 4 * 4];
            for (uint32_t t = 0; t < 16; ++t) {
                texels[t * 4] = uint8_t(i * 20);
                texels[t * 4 + 1] = uint8_t(t * 15);
                texels[t * 4 + 2] = uint8_t(255 - i * 20);
                texels[t * 4 + 3] = 255;
            }
            images[i] = prTextureSourceCreateCopy(PrPixelView{texels, 16, {4, 4}}, PrPixelFormat_Rgba8,
                PrTextureAlpha_Premultiplied);
        }
        Device device(gpuDevice, 96, 64);
        // Each image is a texture of its own, so a draw binds every image that it draws. Images packed into the slots
        // of a page would share one texture.
        PrTextureCacheDesc separate = prTextureCacheDescDefault(gpuDevice);
        separate.pack = PrTextureCachePack_Never;
        PrTextureCache* textures = prTextureCacheCreate(&separate);
        auto record = [&](PrTextureCache* in) {
            PrDrawList* list = prDrawListCreate();
            for (uint32_t i = 0; i < kImages; ++i) {
                PrRect cell{float(i % 6) * 16, float(i / 6) * 32, float(i % 6) * 16 + 16, float(i / 6) * 32 + 32};
                PrDrawBrush brush = prDrawBrushImage(imageIn(in, images[i], PrRect{0, 0, 4, 4}), cell,
                    PrDrawSampling_Linear);
                prDrawListRect(list, cell, {.brush = &brush});
            }
            return list;
        };
        PrDrawList* list = record(textures);
        PrDrawList* cpuList = record(harnessMemoryTextures());
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(cpuList, 96, 64);
        prDrawListRelease(cpuList);
        CHECK(fractionDiffering(drawn, expected, 2) <= 0.002);
        prDrawListRelease(list);
        prDrawFrameDestroy(device.frame);
        device.frame = nullptr;
        prTextureCacheDestroy(textures);
        for (const PrTextureSource* image : images)
            prTextureSourceRelease(image);
    });
}

TEST_CASE("the fragment renderer tiles an image from its snapped parts between pixels, as it draws the whole image") {
    // As a terminal draws an image that a program places a cell at a time: each cell's part of the image is a source
    // rect, drawn into the cell under a clip of the cell, and the cells abut between pixels. Snapped edges meet on a
    // pixel's edge. Antialiased edges would each cover the shared pixel in part, which lets what is beneath show.
    onEachTier([&](PrGpuDevice* gpuDevice) {
        constexpr uint32_t kCellW = 8;
        constexpr uint32_t kCellH = 18;
        constexpr uint32_t kColumns = 3;
        constexpr uint32_t kRows = 3;
        constexpr uint32_t kW = kCellW * kColumns;
        constexpr uint32_t kH = kCellH * kRows;
        Array<uint8_t> texels(size_t(kW) * kH * 4);
        for (uint32_t y = 0; y < kH; ++y) {
            for (uint32_t x = 0; x < kW; ++x) {
                uint8_t* t = texels.data() + (y * kW + x) * 4;
                t[0] = uint8_t(x * 10);
                t[1] = uint8_t(y * 4);
                t[2] = 200;
                t[3] = 255;
            }
        }
        const PrTextureSource* image = prTextureSourceCreateCopy(PrPixelView{texels.data(), kW * 4, {kW, kH}},
            PrPixelFormat_Rgba8, PrTextureAlpha_Premultiplied);
        Device device(gpuDevice, 48, 80);
        const PrVec2 origins[] = {{4, 4}, {4.5f, 4.5f}, {4.25f, 4.75f}};
        constexpr PrDrawEdges edges = PrDrawEdges_Snapped;
        for (PrVec2 origin : origins) {
            CAPTURE(origin.x);
            CAPTURE(origin.y);
            auto recordTiled = [&](PrTextureCache* textures) {
                PrDrawList* list = prDrawListCreate();
                for (uint32_t row = 0; row < kRows; ++row) {
                    for (uint32_t column = 0; column < kColumns; ++column) {
                        PrRect cell{
                            origin.x + float(column * kCellW), origin.y + float(row * kCellH),
                            origin.x + float((column + 1) * kCellW), origin.y + float((row + 1) * kCellH),
                        };
                        PrRect source{
                            float(column * kCellW), float(row * kCellH), float((column + 1) * kCellW),
                            float((row + 1) * kCellH),
                        };
                        PrDrawBrush brush =
                            prDrawBrushImage(imageIn(textures, image, source), cell, PrDrawSampling_Linear);
                        prDrawListPushClipRect(list, cell, edges);
                        prDrawListRect(list, cell, {.brush = &brush, .edges = edges});
                        prDrawListPopClip(list);
                    }
                }
                return list;
            };
            PrRect whole{origin.x, origin.y, origin.x + float(kW), origin.y + float(kH)};
            PrDrawList* single = prDrawListCreate();
            PrDrawSource all = imageIn(harnessMemoryTextures(), image, PrRect{0, 0, float(kW), float(kH)});
            PrDrawBrush brush = prDrawBrushImage(all, whole, PrDrawSampling_Linear);
            prDrawListRect(single, whole, {.brush = &brush, .edges = edges});
            PrDrawList* tiled = recordTiled(device.textures);
            PrDrawList* cpuTiled = recordTiled(harnessMemoryTextures());
            Array<uint8_t> drawn = device.render(tiled);
            Array<uint8_t> cpu = cpuRender(cpuTiled, 48, 80);
            Array<uint8_t> expected = cpuRender(single, 48, 80);
            prDrawListRelease(cpuTiled);
            // The interior, a pixel in from the outer edges, where the tiles meet.
            auto interior = [&](const Array<uint8_t>& pixels) {
                Array<uint8_t> out;
                for (uint32_t y = uint32_t(origin.y) + 1; y + 1 < uint32_t(origin.y) + kH; ++y) {
                    for (uint32_t x = uint32_t(origin.x) + 1; x + 1 < uint32_t(origin.x) + kW; ++x) {
                        for (uint32_t k = 0; k < 4; ++k)
                            out.push(pixels[(y * 48 + x) * 4 + k]);
                    }
                }
                return out;
            };
            CHECK(fractionDiffering(interior(cpu), interior(expected), 8) == 0);
            CHECK(fractionDiffering(interior(drawn), interior(expected), 8) == 0);
            prDrawListRelease(tiled);
            prDrawListRelease(single);
        }
        prTextureSourceRelease(image);
    });
}

TEST_CASE("the fragment renderer samples a sub-rectangle with a gutter as the cpu backend samples its taps") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // A motif of 8 texels repeated over 32: the texels around the middle 8 continue its tiles for Repeat, four
        // texels wide, which covers the bilinear and cubic filters and the first two mip levels.
        Array<uint8_t> texels(32 * 32 * 4);
        for (uint32_t y = 0; y < 32; ++y) {
            for (uint32_t x = 0; x < 32; ++x) {
                uint8_t* t = texels.data() + (y * 32 + x) * 4;
                t[0] = uint8_t((x % 8) * 30);
                t[1] = uint8_t((y % 8) * 30);
                t[2] = (x % 8) > (y % 8) ? 200 : 20;
                t[3] = 255;
            }
        }
        const PrTextureSource* image =
            prTextureSourceCreateCopy(PrPixelView{texels.data(), 128, {32, 32}}, PrPixelFormat_Rgba8,
                PrTextureAlpha_Premultiplied);
        Device device(gpuDevice, 96, 96);
        const PrDrawSampling samplings[] = {PrDrawSampling_Linear, PrDrawSampling_Cubic, PrDrawSampling_Mipmap};
        for (PrDrawSampling sampling : samplings) {
            CAPTURE(int(sampling));
            auto record = [&](PrTextureCache* textures) {
                PrDrawList* list = prDrawListCreate();
                PrDrawBrush brush = prDrawBrushDefault(PrDrawBrushKind_Image);
                brush.transform = prAffine2Concat(prAffine2Scale(PrVec2{1.7f, 0.6f}), prAffine2Rotate(0.2f));
                brush.image.source = imageIn(textures, image, PrRect{8, 8, 16, 16}, sampling);
                brush.image.tiles.tile = PrRect{3, 2, 19, 18};
                brush.image.tiles.x = brush.image.tiles.y = PrDrawExtend_Repeat;
                brush.image.sampling = PrDrawSampling(sampling | PrDrawSamplingFlag_Gutter);
                prDrawListRect(list, PrRect{0, 0, 96, 96}, {.brush = &brush});
                return list;
            };
            PrDrawList* list = record(device.textures);
            PrDrawList* cpuList = record(harnessMemoryTextures());
            Array<uint8_t> drawn = device.render(list);
            Array<uint8_t> expected = cpuRender(cpuList, 96, 96);
            prDrawListRelease(cpuList);
            CHECK(samplesAgree(gpuDevice, drawn, expected, sampling));
            prDrawListRelease(list);
        }
        prTextureSourceRelease(image);
    });
}

TEST_CASE("the fragment renderer maps a brush along strokes by each pixel's nearest point of the centerline") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* list = prDrawListCreate();
        // Closed contours that end on their start, as font contours do, and one contour that retraces an edge.
        PrPath* path = prPathCreate();
        prPathMoveTo(path, PrVec2{10, 10});
        prPathLineTo(path, PrVec2{50, 12});
        prPathQuadTo(path, PrVec2{60, 40}, PrVec2{30, 50});
        prPathLineTo(path, PrVec2{10, 10});
        prPathClose(path);
        prPathMoveTo(path, PrVec2{70, 10});
        prPathLineTo(path, PrVec2{90, 50});
        prPathLineTo(path, PrVec2{70, 10});
        prPathClose(path);
        PrDrawColorStop stops[3] = {
            {.offset = 0, .color = PrColor{1, 0, 0, 1}},
            {.offset = 0.5f, .color = PrColor{0, 1, 0, 1}},
            {.offset = 1, .color = PrColor{0, 0, 1, 1}},
        };
        PrDrawBrush along = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{1, 0}, stops, 3);
        PrDrawStroke stroke = prDrawStrokeDefault();
        stroke.shape.width = 6;
        stroke.shape.join = PrPathJoin_Round;
        stroke.shape.startCap = stroke.shape.endCap = stroke.shape.dashCap = PrPathCap_Round;
        stroke.mapping = PrDrawStrokeMapping_Along;
        prDrawListPath(list, path, PrPathFillRule_NonZero, {.brush = &along, .stroke = &stroke});
        // Across, with a width profile.
        PrPathWidthPoint profile[2] = {{0, 0.2f, 0.2f}, {1, 0.8f, 0.4f}};
        stroke.shape.profile = profile;
        stroke.shape.profileCount = 2;
        stroke.mapping = PrDrawStrokeMapping_Across;
        prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{0, 50}));
        prDrawListPath(list, path, PrPathFillRule_NonZero, {.brush = &along, .stroke = &stroke});
        prDrawListPopTransform(list);
        Array<uint8_t> expected = cpuRender(list, 100, 110);
        // Sparse coverage matches the rasterizer's coverage, so any difference comes from the mapping.
        const PrDrawFragmentPaths pathModes[] = {PrDrawFragmentPaths_Strips, PrDrawFragmentPaths_Tiles};
        for (PrDrawFragmentPaths paths : pathModes) {
            CAPTURE(int(paths));
            Device device(gpuDevice, 100, 110, paths);
            Array<uint8_t> drawn = device.render(list);
            CHECK(fractionDiffering(drawn, expected, 16) <= 0.001);
        }
        prPathDestroy(path);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer draws a list source as a texture at its scale in target pixels, as a brush and as a mask") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        const PrFont* font = load("NotoSans[wdth,wght].ttf");
        PrDrawList* maskList = prDrawListCreate();
        PrFontGlyph glyphs[1] = {{prFontCodePointGlyph(font, 'H'), {30, 70}}};
        PrFontGlyphRun run{};
        run.font = font;
        run.size = 60;
        run.glyphs = glyphs;
        run.glyphCount = 1;
        prDrawListGlyphs(maskList, &run, PrVec2{}, {.color = PrColor{1, 1, 1, 1}});
        PrRect photo{20, 20, 90, 90};
        PrDrawSource maskSource = prDrawSourceList(maskList, photo);
        PrDrawBrush maskBrush = prDrawBrushImage(maskSource, photo, PrDrawSampling_Linear);
        PrDrawMask mask = prDrawMaskDefault(&maskBrush);
        PrDrawGroup masked = prDrawGroupDefault();
        masked.mask = &mask;
        masked.bounds = photo;
        PrDrawList* list = prDrawListCreate();
        prDrawListPushTransformAffine2(list, prAffine2Scale(PrVec2{1.3f, 1.3f}));
        prDrawListPushGroup(list, &masked);
        prDrawListRect(list, photo, {.color = PrColor{1, 1, 1, 200.0f / 255}});
        prDrawListPopGroup(list);
        prDrawListPopTransform(list);
        Device device(gpuDevice, 100, 100);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 100, 100);
        CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.01));
        CHECK(fractionDiffering(drawn, expected, 8) <= 0.01);
        // A brush of the list on a plain rect.
        PrDrawList* plain = prDrawListCreate();
        prDrawListPushTransformAffine2(plain, prAffine2Scale(PrVec2{1.3f, 1.3f}));
        prDrawListRect(plain, photo, {.brush = &mask.brush});
        prDrawListPopTransform(plain);
        Array<uint8_t> drawn2 = device.render(plain);
        Array<uint8_t> expected2 = cpuRender(plain, 100, 100);
        CHECK(inked(drawn2) == doctest::Approx(inked(expected2)).epsilon(0.01));
        CHECK(fractionDiffering(drawn2, expected2, 8) <= 0.01);
        prDrawListRelease(plain);
        prDrawListRelease(list);
        prDrawListRelease(maskList);
        prFontRelease(font);
    });
}

TEST_CASE("the fragment renderer keeps the layer of a settled list source, which later frames read without drawing") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* icon = iconList(PrColor{0.8f, 0.2f, 0.1f, 1});
        PrDrawList* page = iconPage(icon, PrVec2{10, 12});
        Device device(gpuDevice, 64, 64);
        Device drawn(gpuDevice, 64, 64, sourceBudgetOf(0), PrDrawFragmentReferenceFlag_RedrawLayers);
        Array<uint8_t> first = device.render(page);
        PrDrawStats stats = device.stats();
        CHECK(stats.keptLayersDrawn == 1);
        CHECK(stats.keptLayers == 0);
        CHECK(stats.layerCauses[PrDrawLayerCause_ListSource].count == 1);
        CHECK(stats.keptTexels == 32 * 32);
        CHECK(first == drawn.render(page));
        CHECK(drawn.stats().keptTexels == 0);
        CHECK(fractionDiffering(first, cpuRender(page, 64, 64), 8) <= 0.01);
        // The second frame reads the kept layer. It draws no layer, and no cause counts the read.
        Array<uint8_t> second = device.render(page);
        stats = device.stats();
        CHECK(second == first);
        CHECK(stats.keptLayersDrawn == 0);
        CHECK(stats.keptLayers == 1);
        CHECK(stats.keptLayerPixels == 32 * 32);
        CHECK(stats.layers == 0);
        CHECK(stats.layerPasses == 0);
        CHECK(stats.layerCauses[PrDrawLayerCause_ListSource].count == 0);
        CHECK(stats.keptTexels == 32 * 32);
        // Two draws of the area in one frame read one layer.
        PrDrawList* twice = iconPage(icon, PrVec2{2, 2});
        drawIcon(twice, icon, PrVec2{30, 30});
        CHECK(device.render(twice) == drawn.render(twice));
        CHECK(device.stats().keptLayers == 1);
        CHECK(device.stats().layers == 0);
        // A list that changes is a new list, whose new picture the frame draws.
        PrDrawList* changed = iconList(PrColor{0.1f, 0.6f, 0.2f, 1});
        PrDrawList* changedPage = iconPage(changed, PrVec2{10, 12});
        Array<uint8_t> third = device.render(changedPage);
        stats = device.stats();
        CHECK(stats.keptLayersDrawn == 1);
        CHECK(stats.keptLayers == 0);
        CHECK(third != first);
        CHECK(third == drawn.render(changedPage));
        CHECK(device.render(changedPage) == third);
        CHECK(device.stats().keptLayers == 1);
        PrDrawList* lists[] = {icon, page, twice, changed, changedPage};
        for (PrDrawList* l : lists)
            prDrawListRelease(l);
    });
}

TEST_CASE("the fragment renderer draws a list source that is not settled, or that reads a backdrop, in every frame") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 64);
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8), PrUVec2{4, 4},
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(gpuDevice, &desc, &texture) == PrStatus_Ok);
        // An icon that awaits its image: a cache without a device answers every ask with Pending.
        const uint8_t texel[4] = {255, 255, 255, 255};
        const PrTextureSource* image =
            prTextureSourceCreateCopy(PrPixelView{texel, 4, {1, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
        PrTextureCacheDesc cacheDesc = prTextureCacheDescDefault(nullptr);
        PrTextureCache* cache = prTextureCacheCreate(&cacheDesc);
        PrDrawList* awaiting = prDrawListCreate();
        const PrTexture* pending = nullptr;
        REQUIRE(prDrawListRealize(awaiting, cache, image, prTextureCacheAskEncoded(0), &pending) ==
            PrTextureCacheState_Pending);
        prTextureRelease(pending);
        prDrawListEllipse(awaiting, PrVec2{16, 16}, PrVec2{12, 10}, 0, {.color = PrColor{0.5f, 0.5f, 0.5f, 1}});
        // An icon whose group draws into the host's texture.
        uint64_t revision = 0;
        PrDrawGroupLayer layer{.texture = texture, .extent = {4, 4}, .drawn = &revision, .revision = 1};
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{0, 0, 32, 32};
        group.layer = &layer;
        PrDrawList* layered = prDrawListCreate();
        prDrawListPushGroup(layered, &group);
        prDrawListRect(layered, PrRect{0, 0, 32, 32}, {.color = PrColor{0, 0, 1, 1}});
        prDrawListPopGroup(layered);
        // An icon that reads a backdrop.
        PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
        blur.inputs[0] = PrDrawFilterInput_Backdrop;
        blur.blur.sigma = PrVec2{2, 2};
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        prDrawFilterBuilderAdd(builder, &blur);
        const PrDrawFilter* backdrop = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        PrDrawList* backdropped = prDrawListCreate();
        prDrawListEllipse(backdropped, PrVec2{16, 16}, PrVec2{12, 10}, 0, {.color = PrColor{1, 0, 0, 1}});
        PrDrawGroup reads = prDrawGroupDefault();
        reads.bounds = PrRect{4, 4, 28, 28};
        reads.backdrop = backdrop;
        prDrawListPushGroup(backdropped, &reads);
        prDrawListRect(backdropped, PrRect{4, 4, 28, 28}, {.color = PrColor{0, 0, 0, 0.2f}});
        prDrawListPopGroup(backdropped);
        struct Case {
            const char* name;
            PrDrawList* icon;
        };
        const Case cases[] = {{"an awaited ask", awaiting}, {"the host's layer", layered}, {"a backdrop", backdropped}};
        for (const Case& c : cases) {
            CAPTURE(c.name);
            PrDrawList* page = iconPage(c.icon, PrVec2{10, 12});
            for (uint32_t frame = 0; frame < 2; ++frame) {
                device.render(page);
                PrDrawStats stats = device.stats();
                CHECK(stats.keptLayersDrawn == 0);
                CHECK(stats.keptLayers == 0);
                CHECK(stats.keptTexels == 0);
                CHECK(stats.layerCauses[PrDrawLayerCause_ListSource].count == 1);
            }
            prDrawListRelease(page);
        }
        PrDrawList* icons[] = {awaiting, layered, backdropped};
        for (PrDrawList* l : icons)
            prDrawListRelease(l);
        prDrawFilterRelease(backdrop);
        prTextureCacheDestroy(cache);
        prTextureSourceRelease(image);
        prGpuTextureRelease(gpuDevice, texture);
    });
}

TEST_CASE("the fragment renderer keeps a list source that samples a still texture, and not one that animates") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 64);
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8), PrUVec2{4, 4},
            PrGpuTextureUsageFlag_Sampled);
        PrGpuTexture texels{};
        REQUIRE(prGpuTextureCreate(gpuDevice, &desc, &texels) == PrStatus_Ok);
        uint8_t red[4 * 4 * 4];
        for (uint32_t i = 0; i < 16; ++i) {
            red[i * 4] = 255;
            red[i * 4 + 1] = 0;
            red[i * 4 + 2] = 0;
            red[i * 4 + 3] = 255;
        }
        prGpuTextureWrite(gpuDevice, texels, PrIVec2{0, 0}, PrPixelView{red, 16, {4, 4}});
        // An icon that draws the host's texture, which is still: the renderer keeps its layer.
        auto icon = [&](const PrTexture* texture) {
            PrDrawList* list = prDrawListCreate();
            PrDrawBrush brush = prDrawBrushImage(prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0),
                PrRect{0, 0, 32, 32}, PrDrawSampling_Nearest);
            prDrawListRect(list, PrRect{0, 0, 32, 32}, {.brush = &brush});
            return list;
        };
        PrTexture* still = harnessTexture(gpuDevice, texels, PrTextureAlpha_Premultiplied);
        PrDrawList* stillIcon = icon(still);
        PrDrawList* stillPage = iconPage(stillIcon, PrVec2{10, 12});
        Array<uint8_t> before = device.render(stillPage);
        CHECK(device.stats().keptLayersDrawn == 1);
        device.render(stillPage);
        CHECK(device.stats().keptLayersDrawn == 0);
        CHECK(device.stats().keptLayers == 1);

        // The same texels in a texture that animates: the host renders into it, and each frame draws what it holds.
        PrTexture* animated = harnessTexture(gpuDevice, texels, PrTextureAlpha_Premultiplied, PrTextureFlag_Animates);
        PrDrawList* animatedIcon = icon(animated);
        PrDrawList* animatedPage = iconPage(animatedIcon, PrVec2{10, 12});
        device.render(animatedPage);
        CHECK(device.stats().keptLayersDrawn == 0);
        CHECK(device.stats().keptLayers == 0);
        uint8_t blue[4 * 4 * 4];
        for (uint32_t i = 0; i < 16; ++i) {
            blue[i * 4] = 0;
            blue[i * 4 + 1] = 0;
            blue[i * 4 + 2] = 255;
            blue[i * 4 + 3] = 255;
        }
        prGpuTextureWrite(gpuDevice, texels, PrIVec2{0, 0}, PrPixelView{blue, 16, {4, 4}});
        Array<uint8_t> after = device.render(animatedPage);
        CHECK(device.stats().keptLayersDrawn == 0);
        const uint8_t* was = before.data() + (28 * 64 + 26) * 4;
        const uint8_t* now = after.data() + (28 * 64 + 26) * 4;
        CHECK(was[0] > 200);
        CHECK(now[2] > 200);
        CHECK(now[0] < 50);
        prDrawListRelease(animatedPage);
        prDrawListRelease(animatedIcon);
        prDrawListRelease(stillPage);
        prDrawListRelease(stillIcon);
        prDrawFrameDestroy(device.frame);
        device.frame = nullptr;
        prTextureRelease(animated);
        prTextureRelease(still);
        prGpuTextureRelease(gpuDevice, texels);
    });
}

TEST_CASE("the fragment renderer evicts kept list sources past its budget and after builds without use") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* red = iconList(PrColor{0.8f, 0.2f, 0.1f, 1});
        PrDrawList* green = iconList(PrColor{0.1f, 0.6f, 0.2f, 1});
        PrDrawList* redPage = iconPage(red, PrVec2{10, 12});
        PrDrawList* greenPage = iconPage(green, PrVec2{10, 12});
        {
            INFO("a budget of one layer");
            Device device(gpuDevice, 64, 64, sourceBudgetOf(32 * 32));
            Array<uint8_t> redPixels = device.render(redPage);
            CHECK(device.stats().keptTexels == 32 * 32);
            // The frame no longer pins the red layer once it draws green, which takes the red layer's place.
            device.render(greenPage);
            CHECK(device.stats().keptLayersDrawn == 1);
            CHECK(device.stats().keptTexels == 32 * 32);
            CHECK(device.render(redPage) == redPixels);
            CHECK(device.stats().keptLayersDrawn == 1);
            CHECK(device.stats().keptLayers == 0);
        }
        {
            INFO("a layer larger than the budget");
            Device device(gpuDevice, 64, 64, sourceBudgetOf(32 * 32 - 1));
            for (uint32_t frame = 0; frame < 2; ++frame) {
                device.render(redPage);
                CHECK(device.stats().keptLayersDrawn == 0);
                CHECK(device.stats().keptTexels == 0);
                CHECK(device.stats().layerCauses[PrDrawLayerCause_ListSource].count == 1);
            }
        }
        {
            INFO("builds without use");
            Device device(gpuDevice, 64, 64);
            device.render(redPage);
            PrDrawList* plain = prDrawListCreate();
            prDrawListRect(plain, PrRect{0, 0, 8, 8}, {.color = PrColor{1, 0, 0, 1}});
            uint32_t builds = 0;
            while (builds < 1000 && device.stats().keptTexels != 0) {
                device.renderFrame(device.frame, plain);
                ++builds;
            }
            CHECK(builds > 1);
            CHECK(builds < 1000);
            device.render(redPage);
            CHECK(device.stats().keptLayersDrawn == 1);
            prDrawListRelease(plain);
        }
        PrDrawList* lists[] = {red, green, redPage, greenPage};
        for (PrDrawList* l : lists)
            prDrawListRelease(l);
    });
}

TEST_CASE("the frames of a renderer keep their own layers of a list source, whichever is submitted first") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* red = iconList(PrColor{0.8f, 0.2f, 0.1f, 1});
        PrDrawList* pageA = iconPage(red, PrVec2{4, 6});
        PrDrawList* pageB = iconPage(red, PrVec2{24, 20});
        Device drawn(gpuDevice, 64, 64, sourceBudgetOf(0), PrDrawFragmentReferenceFlag_RedrawLayers);
        Array<uint8_t> expectedA = drawn.render(pageA);
        Array<uint8_t> expectedB = drawn.render(pageB);
        Device device(gpuDevice, 64, 64);
        PrDrawFrame* a = prDrawFrameCreate(device.renderer);
        PrDrawFrame* b = prDrawFrameCreate(device.renderer);
        // Prepares the list into the frame and renders it into new commands, which it returns.
        auto record = [&](PrDrawFrame* frame, const PrDrawList* list) {
            PrGpuCommands* commands = nullptr;
            REQUIRE(prGpuCommandsBegin(gpuDevice, nullptr, &commands));
            PrDrawTarget target{.extent = {64, 64}, .format = PrPixelFormat_Rgba8, .commands = commands};
            REQUIRE(prDrawFramePrepare(frame, list, &target) == PrStatus_Ok);
            PrGpuPassDesc desc = prGpuPassDescColor(device.texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
            PrGpuPass* pass = beginPass(commands, &desc);
            prDrawFrameRender(frame, pass, PrIVec2{0, 0});
            endPass(pass, &desc);
            return commands;
        };
        // Submits the commands and reads the target back.
        auto submit = [&](PrGpuCommands* commands) {
            gpuSubmitAndWait(commands);
            Array<uint8_t> pixels(size_t(64) * 64 * 4);
            PrPixels out{pixels.data(), size_t(64) * 4, {64, 64}};
            gpuTextureRead(gpuDevice, device.texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, out);
            return pixels;
        };
        // Each frame draws a layer of its own in the first round and reads it in the second, and B's commands run
        // before A's in both.
        for (uint32_t round = 0; round < 2; ++round) {
            CAPTURE(round);
            PrGpuCommands* first = record(a, pageA);
            PrGpuCommands* second = record(b, pageB);
            PrDrawFrame* frames[] = {a, b};
            for (PrDrawFrame* frame : frames) {
                PrDrawStats stats = prDrawFrameStats(frame);
                CHECK(stats.keptLayersDrawn == (round == 0 ? 1 : 0));
                CHECK(stats.keptLayers == (round == 0 ? 0 : 1));
                CHECK(stats.keptTexels == 32 * 32);
            }
            CHECK(submit(second) == expectedB);
            CHECK(submit(first) == expectedA);
        }
        prDrawFrameDestroy(a);
        prDrawFrameDestroy(b);
        PrDrawList* lists[] = {red, pageA, pageB};
        for (PrDrawList* l : lists)
            prDrawListRelease(l);
    });
}

TEST_CASE("a full atlas keeps the pages that a prepared frame reads, whichever frame is submitted first") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // A wedge of a unit square, which the atlas holds once for each scale that it is drawn at.
        PrPath* wedge = prPathCreate();
        prPathMoveTo(wedge, PrVec2{0, 0});
        prPathLineTo(wedge, PrVec2{1, 0.25f});
        prPathLineTo(wedge, PrVec2{0.3f, 1});
        prPathClose(wedge);
        // Draws the wedge at each scale.
        auto wedges = [&](Span<const float> scales) {
            PrDrawList* list = prDrawListCreate();
            for (float scale : scales) {
                prDrawListPushTransformAffine2(list,
                    prAffine2Concat(prAffine2Scale(PrVec2{scale, scale}), prAffine2Translate(PrVec2{2, 2})));
                prDrawListPath(list, wedge, PrPathFillRule_NonZero, {.color = PrColor{0.1f, 0.4f, 0.8f, 1}});
                prDrawListPopTransform(list);
            }
            return list;
        };
        // Each wedge takes a page of its own, so A's fills the first page, and B's fill the other three pages and then
        // need a page that B does not read, which only A's is.
        const float scalesA[] = {58};
        const float scalesB[] = {56, 52, 48, 44};
        PrDrawList* listA = wedges(scalesA);
        PrDrawList* listB = wedges(scalesB);
        PrDrawFragmentOptions options = prDrawFragmentOptionsDefault();
        options.atlasSize = kPrDrawFragmentAtlasMinSize;
        Array<uint8_t> expected = Device(gpuDevice, 64, 64, options).render(listA);
        Device device(gpuDevice, 64, 64, options);
        PrDrawFrame* a = prDrawFrameCreate(device.renderer);
        PrDrawFrame* b = prDrawFrameCreate(device.renderer);
        // Prepares the list into the frame and renders it into new commands, which it returns.
        auto record = [&](PrDrawFrame* frame, const PrDrawList* list) {
            PrGpuCommands* commands = nullptr;
            REQUIRE(prGpuCommandsBegin(gpuDevice, nullptr, &commands));
            PrDrawTarget target{.extent = {64, 64}, .format = PrPixelFormat_Rgba8, .commands = commands};
            REQUIRE(prDrawFramePrepare(frame, list, &target) == PrStatus_Ok);
            PrGpuPassDesc desc = prGpuPassDescColor(device.texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
            PrGpuPass* pass = beginPass(commands, &desc);
            prDrawFrameRender(frame, pass, PrIVec2{0, 0});
            endPass(pass, &desc);
            return commands;
        };
        PrGpuCommands* first = record(a, listA);
        CHECK(prDrawFrameStats(a).pathFills == 1);
        PrGpuCommands* second = record(b, listB);
        // B's uploads land ahead of B's commands, and A's commands, submitted after them, read A's page unchanged.
        gpuSubmitAndWait(second);
        gpuSubmitAndWait(first);
        Array<uint8_t> pixels(size_t(64) * 64 * 4);
        PrPixels out{pixels.data(), size_t(64) * 4, {64, 64}};
        gpuTextureRead(gpuDevice, device.texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, out);
        CHECK(pixels == expected);
        prDrawFrameDestroy(a);
        prDrawFrameDestroy(b);
        prDrawListRelease(listA);
        prDrawListRelease(listB);
        prPathDestroy(wedge);
    });
}

TEST_CASE("a frame whose command buffer is cancelled reads none of the layers that the cancelled build drew") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* icon = iconList(PrColor{0.8f, 0.2f, 0.1f, 1});
        PrDrawList* page = iconPage(icon, PrVec2{10, 12});
        Device device(gpuDevice, 64, 64);
        Array<uint8_t> expected = cpuRender(page, 64, 64);
        PrDrawFrame* frame = prDrawFrameCreate(device.renderer);
        // The first build draws the kept layer, and its commands are cancelled.
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(gpuDevice, nullptr, &commands));
        PrDrawTarget target{.extent = {64, 64}, .format = PrPixelFormat_Rgba8, .commands = commands};
        REQUIRE(prDrawFramePrepare(frame, page, &target) == PrStatus_Ok);
        CHECK(prDrawFrameStats(frame).keptLayersDrawn == 1);
        PrGpuPassDesc desc = prGpuPassDescColor(device.texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
        PrGpuPass* pass = beginPass(commands, &desc);
        prDrawFrameRender(frame, pass, PrIVec2{0, 0});
        endPass(pass, &desc);
        prGpuCommandsCancel(commands);
        // The next build draws the layer again, in place of the cancelled one, and the build after it reads it.
        Array<uint8_t> second = device.renderFrame(frame, page);
        PrDrawStats stats = prDrawFrameStats(frame);
        CHECK(stats.keptLayersDrawn == 1);
        CHECK(stats.keptLayers == 0);
        CHECK(stats.keptTexels == 32 * 32);
        CHECK(fractionDiffering(second, expected, 8) <= 0.01);
        CHECK(device.renderFrame(frame, page) == second);
        CHECK(prDrawFrameStats(frame).keptLayers == 1);
        CHECK(prDrawFrameStats(frame).keptLayersDrawn == 0);
        prDrawFrameDestroy(frame);
        prDrawListRelease(page);
        prDrawListRelease(icon);
    });
}

TEST_CASE("a cancelled build of a group into the host's texture leaves the group's revision to be drawn again") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8), PrUVec2{4, 4},
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(gpuDevice, &desc, &texture) == PrStatus_Ok);
        uint64_t revision = 0;
        PrDrawGroupLayer layer{.texture = texture, .extent = {4, 4}, .drawn = &revision, .revision = 1};
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{0, 0, 32, 32};
        group.layer = &layer;
        PrDrawList* list = prDrawListCreate();
        prDrawListPushGroup(list, &group);
        prDrawListRect(list, PrRect{0, 0, 32, 32}, {.color = PrColor{0, 0, 1, 1}});
        prDrawListPopGroup(list);
        Device device(gpuDevice, 64, 64);
        PrDrawFrame* frame = prDrawFrameCreate(device.renderer);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(gpuDevice, nullptr, &commands));
        PrDrawTarget target{.extent = {64, 64}, .format = PrPixelFormat_Rgba8, .commands = commands};
        REQUIRE(prDrawFramePrepare(frame, list, &target) == PrStatus_Ok);
        CHECK(revision == 1);
        prGpuCommandsCancel(commands);
        CHECK(revision == 0);
        // A submitted build claims the revision for good, and draws the group's contents into the texture.
        Array<uint8_t> pixels = device.renderFrame(frame, list);
        CHECK(revision == 1);
        const uint8_t blue[4] = {0, 0, 255, 255};
        CHECK(prMemEquals(&pixels[(size_t(16) * 64 + 16) * 4], blue, 4));
        prDrawFrameDestroy(frame);
        prDrawListRelease(list);
        prGpuTextureRelease(gpuDevice, texture);
    });
}

TEST_CASE("the fragment renderer renders no more of a mask's area than its group can show, however large the area") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* shape = iconList(PrColor{1, 1, 1, 1});
        // The group at (10, 12), 32 pixels on a side, under a clip that cuts it, masked over `area`.
        auto pageOf = [&](PrRect area) {
            PrDrawMask mask = prDrawMaskFromList(shape, area, PrDrawMaskMode_Alpha, PrColorSpace_Srgb);
            PrDrawGroup group = prDrawGroupDefault();
            group.mask = &mask;
            group.bounds = PrRect{0, 0, 32, 32};
            PrDrawList* page = prDrawListCreate();
            prDrawListPushClipRect(page, PrRect{0, 0, 30, 64}, PrDrawEdges_Antialiased);
            prDrawListPushTransformAffine2(page, prAffine2Translate(PrVec2{10, 12}));
            prDrawListPushGroup(page, &group);
            prDrawListRect(page, PrRect{0, 0, 32, 32}, {.color = PrColor{0.2f, 0.4f, 0.9f, 1}});
            prDrawListPopGroup(page);
            prDrawListPopTransform(page);
            prDrawListPopClip(page);
            return page;
        };
        // An area 100000 pixels on a side, and the same area cut to the group's bounds by hand.
        PrDrawList* huge = pageOf(PrRect{-50000, -50000, 50000, 50000});
        PrDrawList* cut = pageOf(PrRect{0, 0, 32, 32});
        Device hugeDevice(gpuDevice, 64, 64);
        Device cutDevice(gpuDevice, 64, 64);
        Array<uint8_t> drawn = hugeDevice.render(huge);
        CHECK(drawn == cutDevice.render(cut));
        PrDrawStats hugeStats = hugeDevice.stats();
        PrDrawStats cutStats = cutDevice.stats();
        // The layers hold about what the group shows: the list's rendering covers the group's layer and a pixel more.
        CHECK(hugeStats.layerPixels <= cutStats.layerPixels + 2 * 64 * 64);
        CHECK(hugeStats.layerBytes <= cutStats.layerBytes + 2 * 64 * 64 * 8);
        CHECK(hugeStats.keptTexels <= 64 * 64);
        prDrawListRelease(huge);
        prDrawListRelease(cut);
        prDrawListRelease(shape);
    });
}

TEST_CASE("the fragment renderer renders no more of a pattern's tile than can show, however large the tile") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* icon = iconList(PrColor{0.2f, 0.5f, 0.9f, 1});
        // A rectangle at (10, 12), 32 pixels on a side, under a clip that cuts it, filled with a tile of `period`
        // pixels on a side that shows the icon in its corner, extended by `extend`.
        auto pageOf = [&](float period, PrDrawExtend extend) {
            PrRect tile{0, 0, period, period};
            PrDrawBrush brush = prDrawBrushImage(prDrawSourceList(icon, tile), tile, PrDrawSampling_Linear);
            brush.image.tiles.x = extend;
            brush.image.tiles.y = extend;
            PrDrawList* page = prDrawListCreate();
            prDrawListPushClipRect(page, PrRect{0, 0, 30, 64}, PrDrawEdges_Antialiased);
            prDrawListPushTransformAffine2(page, prAffine2Translate(PrVec2{10, 12}));
            prDrawListRect(page, PrRect{0, 0, 32, 32}, {.brush = &brush});
            prDrawListPopTransform(page);
            prDrawListPopClip(page);
            return page;
        };
        // Tiles 100000 pixels on a side that repeat, which no pixel sees past the first, and the icon's own tile.
        PrDrawList* huge = pageOf(100000, PrDrawExtend_Repeat);
        PrDrawList* cut = pageOf(32, PrDrawExtend_None);
        Device hugeDevice(gpuDevice, 64, 64);
        Device cutDevice(gpuDevice, 64, 64);
        // The kept part of the large tile reaches a texel past the icon's tile, so its texture's normalized coordinates
        // round apart from the icon's, by a level or two in a few channels.
        Array<uint8_t> drawn = hugeDevice.render(huge);
        CHECK(fractionDiffering(drawn, cutDevice.render(cut), 2) == 0);
        PrDrawStats hugeStats = hugeDevice.stats();
        PrDrawStats cutStats = cutDevice.stats();
        CHECK(hugeStats.layerPixels <= cutStats.layerPixels + 2 * 33);
        CHECK(hugeStats.keptTexels <= 64 * 64);
        prDrawListRelease(huge);
        prDrawListRelease(cut);
        prDrawListRelease(icon);
    });
}

TEST_CASE("the fragment renderer keeps the rendering of a mask's list, and draws the mask's own layers in each frame") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* shape = iconList(PrColor{1, 1, 1, 1});
        PrDrawMask mask = prDrawMaskFromList(shape, PrRect{0, 0, 32, 32}, PrDrawMaskMode_Alpha, PrColorSpace_Srgb);
        PrDrawGroup group = prDrawGroupDefault();
        group.mask = &mask;
        group.bounds = PrRect{0, 0, 32, 32};
        PrDrawList* page = prDrawListCreate();
        prDrawListPushTransformAffine2(page, prAffine2Translate(PrVec2{10, 12}));
        prDrawListPushGroup(page, &group);
        prDrawListRect(page, PrRect{0, 0, 32, 32}, {.color = PrColor{0.2f, 0.4f, 0.9f, 1}});
        prDrawListPopGroup(page);
        prDrawListPopTransform(page);
        Device device(gpuDevice, 64, 64);
        Array<uint8_t> first = device.render(page);
        PrDrawStats stats = device.stats();
        CHECK(stats.keptLayersDrawn == 1);
        CHECK(stats.layerCauses[PrDrawLayerCause_ListSource].count == 1);
        uint32_t masks = stats.layerCauses[PrDrawLayerCause_Mask].count;
        CHECK(masks != 0);
        CHECK(fractionDiffering(first, cpuRender(page, 64, 64), 8) <= 0.01);
        CHECK(device.render(page) == first);
        stats = device.stats();
        CHECK(stats.keptLayers == 1);
        CHECK(stats.keptLayersDrawn == 0);
        CHECK(stats.layerCauses[PrDrawLayerCause_ListSource].count == 0);
        CHECK(stats.layerCauses[PrDrawLayerCause_Mask].count == masks);
        CHECK(stats.layers == masks);
        prDrawListRelease(page);
        prDrawListRelease(shape);
    });
}

TEST_CASE("the fragment renderer keeps a list source with mip levels apart from one without, and each precision apart") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* icon = iconList(PrColor{0.8f, 0.2f, 0.1f, 1});
        PrDrawList* levels = iconPage(icon, PrVec2{10, 12}, PrDrawSampling_Mipmap);
        PrDrawList* linear = iconPage(icon, PrVec2{10, 12});
        Device device(gpuDevice, 64, 64);
        constexpr uint64_t kMipmapped = 32 * 32 + 16 * 16 + 8 * 8 + 4 * 4 + 2 * 2 + 1;
        Array<uint8_t> first = device.render(levels);
        CHECK(device.stats().keptLayersDrawn == 1);
        CHECK(device.stats().keptTexels == kMipmapped);
        CHECK(device.render(levels) == first);
        CHECK(device.stats().keptLayers == 1);
        CHECK(device.stats().keptLayersDrawn == 0);
        device.render(linear);
        CHECK(device.stats().keptLayersDrawn == 1);
        CHECK(device.stats().keptTexels == kMipmapped + 32 * 32);
        // A frame for a half-float target draws precise layers, which an 8-bit target's frames do not read.
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_RgbaF16), PrUVec2{64, 64},
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture precise{};
        REQUIRE(prGpuTextureCreate(gpuDevice, &desc, &precise) == PrStatus_Ok);
        PrDrawFrame* frame = prDrawFrameCreate(device.renderer);
        for (uint32_t pass = 0; pass < 2; ++pass) {
            PrGpuCommands* commands = nullptr;
            REQUIRE(prGpuCommandsBegin(gpuDevice, nullptr, &commands));
            PrDrawTarget target{.extent = {64, 64}, .format = PrPixelFormat_RgbaF16, .commands = commands};
            REQUIRE(prDrawFramePrepare(frame, linear, &target) == PrStatus_Ok);
            PrGpuPassDesc passDesc = prGpuPassDescColor(precise, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
            PrGpuPass* encoder = beginPass(commands, &passDesc);
            prDrawFrameRender(frame, encoder, PrIVec2{0, 0});
            endPass(encoder, &passDesc);
            gpuSubmitAndWait(commands);
            PrDrawStats stats = prDrawFrameStats(frame);
            CHECK(stats.keptLayersDrawn == (pass == 0 ? 1 : 0));
            CHECK(stats.keptLayers == (pass == 0 ? 0 : 1));
        }
        prDrawFrameDestroy(frame);
        prGpuTextureRelease(gpuDevice, precise);
        prDrawListRelease(levels);
        prDrawListRelease(linear);
        prDrawListRelease(icon);
    });
}

TEST_CASE("the fragment renderer copies an embed's records that read a kept layer, and walks it once the layer is gone") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* red = iconList(PrColor{0.8f, 0.2f, 0.1f, 1});
        PrDrawList* green = iconList(PrColor{0.1f, 0.6f, 0.2f, 1});
        PrDrawList* inner = prDrawListCreate();
        drawIcon(inner, red, PrVec2{10, 12});
        PrDrawList* page = prDrawListCreate();
        prDrawListRect(page, PrRect{0, 0, 64, 64}, {.color = PrColor{0.9f, 0.9f, 0.8f, 1}});
        prDrawListEmbed(page, inner, PrDVec2{0, 0});
        PrDrawList* greenPage = iconPage(green, PrVec2{10, 12});
        Device walked(gpuDevice, 64, 64, PrDrawFragmentPaths_Tessellate, PrDrawFragmentReferenceFlag_WalkEmbeds);
        Array<uint8_t> expected = walked.render(page);
        // The second frame keeps the embed's records, which read the kept layer, and the third copies them.
        Device device(gpuDevice, 64, 64, sourceBudgetOf(32 * 32));
        for (uint32_t frame = 0; frame < 3; ++frame) {
            CAPTURE(frame);
            CHECK(device.render(page) == expected);
            CHECK(device.stats().keptLayers == (frame == 0 ? 0 : 1));
            CHECK(device.stats().layers == (frame == 0 ? 1 : 0));
        }
        // The green layer evicts the red one, whose number then names no texture. The kept records are not copied, and
        // the embed is walked again, which draws the layer again.
        device.render(greenPage);
        CHECK(device.stats().keptTexels == 32 * 32);
        for (uint32_t frame = 0; frame < 3; ++frame) {
            CAPTURE(frame);
            CHECK(device.render(page) == expected);
            CHECK(device.stats().keptLayersDrawn == (frame == 0 ? 1 : 0));
            CHECK(device.stats().keptLayers == (frame == 0 ? 0 : 1));
        }
        PrDrawList* lists[] = {red, green, inner, page, greenPage};
        for (PrDrawList* l : lists)
            prDrawListRelease(l);
    });
}

TEST_CASE("the fragment renderer forgets its kept list sources when it drops its resources") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* icon = iconList(PrColor{0.8f, 0.2f, 0.1f, 1});
        PrDrawList* page = iconPage(icon, PrVec2{10, 12});
        Device device(gpuDevice, 64, 64);
        Array<uint8_t> first = device.render(page);
        CHECK(device.render(page) == first);
        CHECK(device.stats().keptLayers == 1);
        prDrawFrameDestroy(device.frame);
        device.frame = nullptr;
        prDrawRendererDropResources(device.renderer);
        CHECK(device.render(page) == first);
        CHECK(device.stats().keptLayersDrawn == 1);
        CHECK(device.stats().keptTexels == 32 * 32);
        CHECK(device.render(page) == first);
        CHECK(device.stats().keptLayers == 1);
        prDrawListRelease(page);
        prDrawListRelease(icon);
    });
}

TEST_CASE("the fragment renderer filters a rotated group in the group's own space") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawList* list = prDrawListCreate();
        prDrawListPushTransformAffine2(list, prAffine2Concat(prAffine2Rotate(0.5f), prAffine2Translate(PrVec2{64, 64})));
        PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
        blur.blur.sigma = PrVec2{6, 0};
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{-60, -60, 60, 60};
        group.filter = filterOf(blur);
        prDrawListPushGroup(list, &group);
        prDrawFilterRelease(group.filter);
        prDrawListRect(list, PrRect{-25, -25, 25, 25}, {.color = PrColor{0.5f, 0.2f, 0.8f, 1}});
        prDrawListPopGroup(list);
        prDrawListPopTransform(list);
        Device device(gpuDevice, 128, 128);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 128, 128);
        // The blur runs along the group's x axis, including the part of its space left of its origin.
        CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.005));
        CHECK(fractionDiffering(drawn, expected, 16) <= 0.002);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer composites a projected group's layer through the projection, as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 128);
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 128, 128}, {.color = PrColor{0.9f, 0.9f, 0.8f, 1}});
        // A plane tilted back, whose far part samples smaller mip levels.
        PrMatrix4 tilted = tiltedPlane(1.1f, 90, PrVec2{36, 40});
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{-30, -30, 30, 30};
        group.projection = &tilted;
        prDrawListPushGroup(list, &group);
        planeContent(list, group.bounds);
        prDrawListPopGroup(list);
        // A plane partly behind the eye, translucent and blended by multiply through a clip.
        PrMatrix4 steep = tiltedPlane(1.0f, 20, PrVec2{96, 36});
        PrDrawGroup cut = prDrawGroupDefault();
        cut.bounds = PrRect{-16, -60, 16, 60};
        cut.projection = &steep;
        cut.opacity = 0.75f;
        cut.blendMode = PrDrawBlendMode_Multiply;
        prDrawListPushClipRect(list, PrRect{70, 0, 128, 64}, PrDrawEdges_Antialiased);
        prDrawListPushGroup(list, &cut);
        planeContent(list, cut.bounds);
        prDrawListPopGroup(list);
        prDrawListPopClip(list);
        // A projected group inside another, under a rotation.
        PrMatrix4 outer = tiltedPlane(0.6f, 120, PrVec2{0, 0});
        PrMatrix4 inner = tiltedPlane(-0.5f, 150, PrVec2{4, -4});
        prDrawListPushTransformAffine2(list, prAffine2Concat(prAffine2Rotate(0.3f), prAffine2Translate(PrVec2{64, 96})));
        PrDrawGroup outerGroup = prDrawGroupDefault();
        outerGroup.bounds = PrRect{-28, -28, 28, 28};
        outerGroup.projection = &outer;
        prDrawListPushGroup(list, &outerGroup);
        prDrawListRect(list, outerGroup.bounds, {.color = PrColor{0.2f, 0.6f, 0.3f, 1}});
        PrDrawGroup innerGroup = prDrawGroupDefault();
        innerGroup.bounds = PrRect{-16, -16, 16, 16};
        innerGroup.projection = &inner;
        prDrawListPushGroup(list, &innerGroup);
        planeContent(list, innerGroup.bounds);
        prDrawListPopGroup(list);
        prDrawListPopGroup(list);
        prDrawListPopTransform(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 128, 128);
        CHECK(fractionDiffering(drawn, expected, 16) <= 0.002);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer composites only the part of a projected group's layer that its contents drew") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // Contents that stop short of the bounds, at fractional edges, over an opaque background. The composite ends
        // where the contents end, so their edge fades as the cpu backend fades it.
        Device device(gpuDevice, 96, 96);
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 96, 96}, {.color = PrColor{0.9f, 0.9f, 0.8f, 1}});
        PrMatrix4 tilted = tiltedPlane(0.7f, 120, PrVec2{48, 48});
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{-40, -40, 40, 40};
        group.projection = &tilted;
        prDrawListPushGroup(list, &group);
        planeContent(list, PrRect{-20.4f, -15.6f, 19.7f, 24.3f});
        prDrawListPopGroup(list);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 96, 96);
        CHECK(fractionDiffering(drawn, expected, 8) <= 0.002);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer reads what lies beneath through a projected group's plane, as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawFilterNode offset = nodeOf(PrDrawFilterKind_Offset);
        offset.inputs[0] = PrDrawFilterInput_Backdrop;
        offset.offset = PrVec2{16, 0};
        const PrDrawFilter* filter = filterOf(offset);
        PrMatrix4 seen = tiltedPlane(0.4f, 200, PrVec2{32, 32});
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 32, 64}, {.color = PrColor{1, 0, 0, 1}});
        PrDrawGroup projected = prDrawGroupDefault();
        projected.bounds = PrRect{-32, -32, 32, 32};
        projected.projection = &seen;
        projected.backdrop = filter;
        prDrawListPushGroup(list, &projected);
        prDrawListRect(list, PrRect{-32, 0, 0, 32}, {.color = PrColor{0, 1, 0, 1}});
        PrDrawGroup inner = prDrawGroupDefault();
        inner.bounds = projected.bounds;
        inner.backdrop = filter;
        prDrawListPushGroup(list, &inner);
        prDrawListPopGroup(list);
        prDrawListPopGroup(list);
        Device device(gpuDevice, 64, 64);
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 64, 64);
        // The hardware's trilinear filter may blend in the next level at a hard edge where cpu reads the first level
        // alone.
        CHECK(fractionDiffering(drawn, expected, 32) <= 0.002);
        // Red beneath the plane shows on the plane's right, where both backdrops move it.
        CHECK(fractionDiffering(drawn, Array<uint8_t>(drawn.count()), 16) > 0.5);
        prDrawListRelease(list);

        // A plane drawn at twice its size reads what lies beneath in its own units.
        PrMatrix4 doubled = prMatrix4Scale(PrVec3{2, 2, 1});
        list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 16, 64}, {.color = PrColor{1, 0, 0, 1}});
        PrDrawGroup plane = prDrawGroupDefault();
        plane.bounds = PrRect{0, 0, 32, 32};
        plane.projection = &doubled;
        prDrawListPushGroup(list, &plane);
        prDrawListPushGroup(list, &inner);
        prDrawListPopGroup(list);
        prDrawListPopGroup(list);
        drawn = device.render(list);
        expected = cpuRender(list, 64, 64);
        CHECK(fractionDiffering(drawn, expected, 2) <= 0.002);
        // The backdrop reads the list's own layer, which the red rectangle drew into, and the plane, which nothing has
        // drawn into yet. Only the first read splits the list.
        CHECK(device.stats().listSplits == 1);
        prDrawListRelease(list);
        prDrawFilterRelease(filter);
    });
}

TEST_CASE("the fragment renderer draws a kept embed, in place and moved by whole pixels, as it draws the embed walked") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        const PrFont* font = load("NotoSans[wdth,wght].ttf");
        Array<PrFontGlyph> glyphs;
        float x = 2.3f;
        for (const char* c = "Kept"; *c != 0; ++c) {
            uint16_t id = prFontCodePointGlyph(font, uint32_t(*c));
            glyphs.push(PrFontGlyph{id, {x, 14.6f}});
            x += prFontGlyphAdvance(font, id, 0) * 14;
        }
        PrFontGlyphRun run{};
        run.font = font;
        run.size = 14;
        run.glyphs = glyphs.data();
        run.glyphCount = glyphs.count();
        PrDrawList* inner = prDrawListCreate();
        prDrawListRect(inner, PrRect{0, 20, 30, 26}, {.color = PrColor{0.8f, 0.2f, 0.1f, 1}});
        prDrawListGlyphs(inner, &run, PrVec2{}, {.color = PrColor{0.1f, 0.1f, 0.1f, 1}});
        PrDrawList* content = prDrawListCreate();
        prDrawListRect(content, PrRect{0, 0, 60, 40}, {.color = PrColor{0.9f, 0.9f, 0.8f, 1}});
        PrCornerRect rounded = prCornerRectRound(PrRect{36, 4, 56, 24}, 6);
        prDrawListCornerRect(content, rounded, {.color = PrColor{0.2f, 0.4f, 0.9f, 1}});
        prDrawListPushClipRect(content, PrRect{0, 0, 44, 40}, PrDrawEdges_Antialiased);
        prDrawListEmbed(content, inner, PrDVec2{0, 0});
        prDrawListPopClip(content);
        // Frames that embed the same list where the last frame did, moved by whole pixels, moved by part of a pixel,
        // partly past the clip and back, and at another scale.
        struct Place {
            PrVec2 at;
            float scale;
        };
        const Place places[] = {
            {{10, 10}, 1}, {{10, 10}, 1}, {{13, 6}, 1}, {{13, 6}, 1}, {{13.5f, 6}, 1},
            {{13.5f, 6}, 1}, {{120, 50}, 1}, {{120, 50}, 1}, {{20, 20}, 1}, {{20, 20}, 2},
        };
        Device kept(gpuDevice, 160, 80);
        Device walked(gpuDevice, 160, 80, PrDrawFragmentPaths_Tessellate, PrDrawFragmentReferenceFlag_WalkEmbeds);
        for (const Place& place : places) {
            PrDrawList* frame = prDrawListCreate();
            prDrawListPushClipRect(frame, PrRect{4, 4, 150, 76}, PrDrawEdges_Antialiased);
            prDrawListPushTransformAffine2(frame, prAffine2Concat(prAffine2Scale(PrVec2{place.scale, place.scale}),
                prAffine2Translate(place.at)));
            prDrawListEmbed(frame, content, PrDVec2{0, 0});
            prDrawListPopTransform(frame);
            prDrawListPopClip(frame);
            CHECK(kept.render(frame) == walked.render(frame));
            prDrawListRelease(frame);
        }
        prDrawListRelease(content);
        prDrawListRelease(inner);
        prFontRelease(font);
    });
}

// A decoder whose pictures are textures that arrive late: until `arrived`, it draws nothing, for one use, as a decoder
// does while it waits for a glyph's texture. Then it draws a green square that the glyph cache keeps.
struct LateDecoder : PrDrawGlyphDecoder {
    bool arrived = false;

    LateDecoder() : PrDrawGlyphDecoder{} {
        decodeFn = [](PrDrawGlyphDecoder* decoder, const PrFont*, uint16_t, float, const PrFontPalette*, PrColor,
                PrDrawList* list) -> PrDrawGlyphDecoded {
            if (!static_cast<LateDecoder*>(decoder)->arrived)
                return PrDrawGlyphDecoded_Use;
            prDrawListRect(list, PrRect{0, -1, 1, 0}, {.color = PrColor{0, 1, 0, 1}});
            return PrDrawGlyphDecoded_Kept;
        };
    }
};

TEST_CASE("the fragment renderer keeps nothing that drew a glyph whose picture was for one build, and shows it later") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // The glyph is an image, so the glyph cache asks the decoder for its picture.
        const PrFont* font = load("TwemojiSmileySbix.ttf");
        PrFontGlyph glyph{2, {8, 28}};
        PrFontGlyphRun run{};
        run.font = font;
        run.size = 20;
        run.glyphs = &glyph;
        run.glyphCount = 1;
        PrDrawList* inner = prDrawListCreate();
        prDrawListGlyphs(inner, &run, PrVec2{}, {.color = PrColor{0, 0, 0, 1}});
        // The glyph is drawn by an embed, whose records the renderer keeps, and in a list source, whose layer it keeps.
        PrDrawList* frame = prDrawListCreate();
        prDrawListEmbed(frame, inner, PrDVec2{0, 0});
        PrDrawBrush brush = prDrawBrushImage(prDrawSourceList(inner, PrRect{0, 0, 40, 40}), PrRect{40, 0, 80, 40},
            PrDrawSampling_Linear);
        prDrawListRect(frame, PrRect{40, 0, 80, 40}, {.brush = &brush});
        LateDecoder decoder;
        PrDrawFragmentOptions options = optionsOf(PrDrawFragmentPaths_Tessellate);
        options.glyphDecoder = &decoder;
        Device device(gpuDevice, 80, 40, options);
        // Green in the middle of the glyph's square, in the embed and in the list source.
        auto green = [&](const Array<uint8_t>& pixels, uint32_t x) {
            const uint8_t* p = pixels.data() + (size_t(18) * 80 + x) * 4;
            return p[0] < 32 && p[1] > 224 && p[2] < 32;
        };
        // Builds while the picture waits, past the build that would keep what it drew.
        for (int i = 0; i < 3; ++i) {
            Array<uint8_t> pixels = device.render(frame);
            CHECK_FALSE(green(pixels, 18));
            CHECK_FALSE(green(pixels, 58));
        }
        decoder.arrived = true;
        Array<uint8_t> pixels = device.render(frame);
        CHECK(green(pixels, 18));
        CHECK(green(pixels, 58));
        prDrawListRelease(frame);
        prDrawListRelease(inner);
        prFontRelease(font);
    });
}

TEST_CASE("the fragment renderer copies an embed's records only into a surface that tracks what is drawn as it did") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // The embedded list covers the target, so that the walk's transform and clip around it are the same in an
        // opacity group's layer and in the list's own layer, and each is the first layer of its frame.
        PrDrawList* inner = prDrawListCreate();
        prDrawListRect(inner, PrRect{0, 0, 64, 64}, {.color = PrColor{0.8f, 0.2f, 0.1f, 1}});
        PrDrawList* grouped = prDrawListCreate();
        PrDrawGroup faded = prDrawGroupDefault();
        faded.opacity = 0.5f;
        prDrawListPushGroup(grouped, &faded);
        prDrawListEmbed(grouped, inner, PrDVec2{0, 0});
        prDrawListRect(grouped, PrRect{8, 8, 24, 24}, {.color = PrColor{0, 0, 1, 1}});
        prDrawListPopGroup(grouped);
        // A backdrop reads the list's own layer only where the walk saw something drawn into it.
        PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
        blur.inputs[0] = PrDrawFilterInput_Backdrop;
        blur.blur.sigma = PrVec2{2, 2};
        const PrDrawFilter* backdrop = filterOf(blur);
        PrDrawList* read = prDrawListCreate();
        prDrawListEmbed(read, inner, PrDVec2{0, 0});
        PrDrawGroup reads = prDrawGroupDefault();
        reads.bounds = PrRect{16, 16, 48, 48};
        reads.backdrop = backdrop;
        prDrawListPushGroup(read, &reads);
        prDrawListRect(read, PrRect{16, 16, 48, 48}, {.color = PrColor{0, 0, 0, 0.2f}});
        prDrawListPopGroup(read);
        // The host draws nothing beneath, so that a backdrop reads the list's layer only where it holds something.
        PrDrawBeneath beneath{.kind = PrDrawBeneathKind_Draw, .draw = [](void*, PrGpuPass*, PrIRect) {}};
        Device device(gpuDevice, 64, 64);
        Device walked(gpuDevice, 64, 64, PrDrawFragmentPaths_Tessellate, PrDrawFragmentReferenceFlag_WalkEmbeds);
        device.beneath = &beneath;
        walked.beneath = &beneath;
        // The second frame keeps the embed's records in the group's layer, and the third embeds the list in its own.
        for (uint32_t frame = 0; frame < 2; ++frame)
            CHECK(device.render(grouped) == walked.render(grouped));
        CHECK(device.render(read) == walked.render(read));
        PrDrawList* lists[] = {inner, grouped, read};
        for (PrDrawList* l : lists)
            prDrawListRelease(l);
        prDrawFilterRelease(backdrop);
    });
}

TEST_CASE("the fragment renderer keeps colors past white in a half-float target, as drawn") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // A bright solid, a gradient up to three times white, and a half-float image of twice white, each over a column
        // of the target.
        constexpr uint32_t kWidth = 48;
        constexpr uint32_t kHeight = 8;
        const PrColor bright{4, 2, 0.5f, 1};
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 16, 8}, {.color = bright});
        PrDrawColorStop stops[2] = {
            {.offset = 0, .color = PrColor{3, 3, 3, 1}},
            {.offset = 1, .color = PrColor{3, 3, 3, 1}},
        };
        PrDrawBrush gradient = prDrawBrushLinear(PrVec2{16, 0}, PrVec2{32, 0}, stops, 2);
        prDrawListRect(list, PrRect{16, 0, 32, 8}, {.brush = &gradient});
        PrFloat16 texels[4 * 4];
        for (uint32_t i = 0; i < 4; ++i) {
            for (uint32_t k = 0; k < 4; ++k)
                texels[i * 4 + k] = prFloat16FromFloat(k < 3 ? prColorTransferDecode(PrColorTransfer_Srgb, 2) : 1.0f);
        }
        const PrTextureSource* image =
            prTextureSourceCreateCopy(PrPixelView{reinterpret_cast<const uint8_t*>(texels), 16, {2, 2}},
                PrPixelFormat_RgbaF16, PrTextureAlpha_Premultiplied);
        PrTextureCache* textures = harnessTextureCacheCreate(gpuDevice);
        PrDrawBrush brush = prDrawBrushImage(imageIn(textures, image, PrRect{0, 0, 2, 2}), PrRect{32, 0, 48, 8},
            PrDrawSampling_Nearest);
        prDrawListRect(list, PrRect{32, 0, 48, 8}, {.brush = &brush});

        PrDrawRenderer* renderer = createRenderer(gpuDevice);
        PrGpuTextureDesc textureDesc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_RgbaF16),
            PrUVec2{kWidth, kHeight}, PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(gpuDevice, &textureDesc, &texture) == PrStatus_Ok);
        PrDrawFrame* frame = prDrawFrameCreate(renderer);
        // Returns the color of the pixel at the center of each column.
        auto render = [&](PrColor out[3]) {
            PrGpuCommands* commands = nullptr;
            REQUIRE(prGpuCommandsBegin(gpuDevice, nullptr, &commands));
            PrDrawTarget target{.extent = {kWidth, kHeight}, .format = PrPixelFormat_RgbaF16, .commands = commands};
            REQUIRE(prDrawFramePrepare(frame, list, &target) == PrStatus_Ok);
            PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
            PrGpuPass* encoder = beginPass(commands, &pass);
            prDrawFrameRender(frame, encoder, PrIVec2{0, 0});
            endPass(encoder, &pass);
            gpuSubmitAndWait(commands);
            Array<PrFloat16> pixels(size_t(kWidth) * kHeight * 4);
            PrPixels read{reinterpret_cast<uint8_t*>(pixels.data()), size_t(kWidth) * 8, {kWidth, kHeight}};
            gpuTextureRead(gpuDevice, texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, read);
            for (uint32_t column = 0; column < 3; ++column) {
                const PrFloat16* p = pixels.data() + (size_t(4) * kWidth + column * 16 + 8) * 4;
                out[column] = PrColor16{p[0], p[1], p[2], p[3]};
            }
        };
        auto near = [](PrColor a, PrColor b) {
            return prF32Abs(a.r - b.r) < 0.01f && prF32Abs(a.g - b.g) < 0.01f && prF32Abs(a.b - b.b) < 0.01f &&
                prF32Abs(a.a - b.a) < 0.01f;
        };
        PrColor colors[3];
        render(colors);
        CHECK(near(colors[0], bright));
        CHECK(near(colors[1], PrColor{3, 3, 3, 1}));
        CHECK(near(colors[2], PrColor{2, 2, 2, 1}));
        // An image brush with a limit scales its texels down to it in linear light.
        prDrawListClear(list);
        brush.image.limit = 1.5f;
        prDrawListRect(list, PrRect{32, 0, 48, 8}, {.brush = &brush});
        render(colors);
        float limit = 1.055f * prF32Pow(1.5f, 1 / 2.4f) - 0.055f;
        CHECK(near(colors[2], PrColor{limit, limit, limit, 1}));
        prDrawFrameDestroy(frame);
        prDrawRendererDestroy(renderer);
        prTextureCacheDestroy(textures);
        prGpuTextureRelease(gpuDevice, texture);
        prTextureSourceRelease(image);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer renders into a half-float target without a layer of its own") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrDrawRenderer* renderer = createRenderer(gpuDevice);
        PrGpuTextureDesc textureDesc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_RgbaF16), PrUVec2{16, 16},
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(gpuDevice, &textureDesc, &texture) == PrStatus_Ok);
        PrDrawList* list = prDrawListCreate();
        prDrawListRect(list, PrRect{0, 0, 16, 16}, {.color = PrColor{2, 0.6f, 0.4f, 1}});
        PrDrawFrame* frame = prDrawFrameCreate(renderer);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(gpuDevice, nullptr, &commands));
        PrDrawTarget target{.extent = {16, 16}, .format = PrPixelFormat_RgbaF16, .commands = commands};
        REQUIRE(prDrawFramePrepare(frame, list, &target) == PrStatus_Ok);
        PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
        PrGpuPass* encoder = beginPass(commands, &pass);
        prDrawFrameRender(frame, encoder, PrIVec2{0, 0});
        endPass(encoder, &pass);
        gpuSubmitAndWait(commands);
        CHECK(prDrawFrameStats(frame).layers == 0);
        // A target of 10-bit channels is refused.
        PrGpuCommands* refused = nullptr;
        REQUIRE(prGpuCommandsBegin(gpuDevice, nullptr, &refused));
        PrDrawTarget packed{.extent = {16, 16}, .format = PrPixelFormat_Rgb10A2, .commands = refused};
        CHECK(prDrawFramePrepare(frame, list, &packed) == PrStatus_NotSupported);
        gpuSubmitAndWait(refused);
        prDrawFrameDestroy(frame);
        prDrawListRelease(list);
        prDrawRendererDestroy(renderer);
        prGpuTextureRelease(gpuDevice, texture);
    });
}

TEST_CASE("the fragment renderer renders colors past white into a half-float target as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        constexpr uint32_t kSize = 64;
        PrDrawList* list = prDrawListCreate();
        prDrawListEllipse(list, PrVec2{16, 16}, PrVec2{12, 9}, 0.3f, {.color = PrColor{3, 1, 0.2f, 1}});
        PrDrawColorStop stops[2] = {
            {.offset = 0, .color = PrColor{0, 0, 0, 1}},
            {.offset = 1, .color = PrColor{4, 2, 1, 1}},
        };
        PrDrawBrush ramp = prDrawBrushLinear(PrVec2{32, 0}, PrVec2{64, 0}, stops, 2);
        prDrawListRect(list, PrRect{32, 0, 64, 32}, {.brush = &ramp});
        // Light added in a group, and a group blurred, both past white.
        PrDrawGroup added = prDrawGroupDefault();
        added.opacity = 0.75f;
        prDrawListPushGroup(list, &added);
        prDrawListRect(list, PrRect{4, 36, 28, 60}, {.color = PrColor{2, 0.5f, 0.5f, 1}});
        prDrawListCornerRect(list, prCornerRectRound(PrRect{14, 40, 30, 56}, 4),
            {.color = PrColor{0.5f, 2, 2, 1}, .composite = PrDrawComposite_PlusLighter});
        prDrawListPopGroup(list);
        PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
        blur.inputs[0] = PrDrawFilterInput_Source;
        blur.blur.sigma = PrVec2{2, 2};
        PrDrawGroup blurred = prDrawGroupDefault();
        blurred.filter = filterOf(blur);
        prDrawListPushGroup(list, &blurred);
        prDrawListRect(list, PrRect{40, 40, 56, 56}, {.color = PrColor{3, 3, 3, 1}});
        prDrawListPopGroup(list);
        prDrawFilterRelease(blurred.filter);

        PrDrawRenderer* renderer = createRenderer(gpuDevice);
        PrGpuTextureDesc textureDesc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_RgbaF16),
            PrUVec2{kSize, kSize}, PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(gpuDevice, &textureDesc, &texture) == PrStatus_Ok);
        PrDrawFrame* frame = prDrawFrameCreate(renderer);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(gpuDevice, nullptr, &commands));
        PrDrawTarget target{.extent = {kSize, kSize}, .format = PrPixelFormat_RgbaF16, .commands = commands};
        REQUIRE(prDrawFramePrepare(frame, list, &target) == PrStatus_Ok);
        PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
        PrGpuPass* encoder = beginPass(commands, &pass);
        prDrawFrameRender(frame, encoder, PrIVec2{0, 0});
        endPass(encoder, &pass);
        gpuSubmitAndWait(commands);
        Array<PrFloat16> drawn(size_t(kSize) * kSize * 4);
        gpuTextureRead(gpuDevice, texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0},
            PrPixels{reinterpret_cast<uint8_t*>(drawn.data()), size_t(kSize) * 8, {kSize, kSize}});

        Array<PrFloat16> expected(drawn.count());
        PrDrawRenderer* cpu = prDrawCpuCreate(harnessMemoryDevice(), nullptr);
        PrPixels into{reinterpret_cast<uint8_t*>(expected.data()), size_t(kSize) * 8, {kSize, kSize}};
        REQUIRE(prDrawRendererRenderPixels(cpu, list, into, PrPixelFormat_RgbaF16) == PrStatus_Ok);
        prDrawRendererDestroy(cpu);
        // The backends differ at edges by their coverage, as in 8 bits, scaled by how far past white a color is. The
        // blur is compared by its sum, because the cpu backend's is three box blurs where this backend samples the
        // Gaussian.
        uint32_t differing = 0;
        float brightest = 0;
        double blurDrawn = 0;
        double blurExpected = 0;
        for (uint32_t i = 0; i < drawn.count(); i += 4) {
            bool inBlur = (i / 4) % kSize >= 34 && (i / 4) / kSize >= 34;
            blurDrawn += inBlur ? double(prFloat16ToFloat(drawn[i])) : 0;
            blurExpected += inBlur ? double(prFloat16ToFloat(expected[i])) : 0;
            for (uint32_t k = 0; k < 4 && !inBlur; ++k) {
                float a = prFloat16ToFloat(drawn[i + k]);
                float b = prFloat16ToFloat(expected[i + k]);
                brightest = max(brightest, a);
                if (prF32Abs(a - b) > 32.0f / 255 * max(1.0f, prF32Abs(b))) {
                    ++differing;
                    break;
                }
            }
        }
        CHECK(double(differing) / double(kSize * kSize) <= 0.01);
        CHECK(blurDrawn == doctest::Approx(blurExpected).epsilon(0.03));
        CHECK(blurExpected > 3.0 * 16 * 16 * 0.9);
        CHECK(brightest > 2.5f);
        prDrawFrameDestroy(frame);
        prDrawRendererDestroy(renderer);
        prGpuTextureRelease(gpuDevice, texture);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer adds with lighter by blending, clipped by an 8-bit target and kept by a half-float one, "
        "and plus-lighter by blending only into 8 bits") {
    // In 8 bits: two halves overlap over an opaque square and over transparency, and an ellipse adds with its edges.
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 32, 32}, {.color = PrColor{0.25f, 0.5f, 0.75f, 1}});
    PrColor half{1, 0.75f, 0.25f, 0.5f};
    prDrawListRect(list, PrRect{8, 4, 40, 28}, {.color = half, .composite = PrDrawComposite_Lighter});
    prDrawListRect(list, PrRect{24, 4, 56, 28}, {.color = half, .composite = PrDrawComposite_Lighter});
    prDrawListEllipse(list, PrVec2{50, 22}, PrVec2{9, 5}, 0.3f,
        {.color = PrColor{0, 0.25f, 0.5f, 0.5f}, .composite = PrDrawComposite_Lighter});
    // Two plus-lighter halves overlap along the bottom, in both lists.
    auto addPlusLighter = [](PrDrawList* into, PrColor color) {
        prDrawListRect(into, PrRect{0, 28, 16, 32}, {.color = color, .composite = PrDrawComposite_PlusLighter});
        prDrawListRect(into, PrRect{8, 28, 24, 32}, {.color = color, .composite = PrDrawComposite_PlusLighter});
    };
    addPlusLighter(list, half);
    // In half floats: two halves of a color past white overlap over transparency, and the ellipse adds to one half, so
    // that each sum's alpha stays within one, where the cpu backend, which caps alpha at one, is the reference.
    PrDrawList* wideList = prDrawListCreate();
    PrColor bright{2, 1, 0.5f, 0.5f};
    prDrawListRect(wideList, PrRect{8, 4, 40, 28}, {.color = bright, .composite = PrDrawComposite_Lighter});
    prDrawListRect(wideList, PrRect{24, 4, 56, 28}, {.color = bright, .composite = PrDrawComposite_Lighter});
    prDrawListEllipse(wideList, PrVec2{50, 22}, PrVec2{9, 5}, 0.3f,
        {.color = PrColor{0, 0.25f, 0.5f, 0.5f}, .composite = PrDrawComposite_Lighter});
    addPlusLighter(wideList, bright);
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // Each sum clips at one, and no instance reads the destination.
        Device device(gpuDevice, 64, 32);
        Array<uint8_t> drawn = device.render(list);
        // The backends differ at the ellipse's edges by their coverage.
        CHECK(maxChannelDifference(drawn, cpuRender(list, 64, 32)) <= 8);
        auto at = [&](uint32_t x, uint32_t y, uint32_t k) { return drawn[(y * 64 + x) * 4 + k]; };
        // Over the square in the overlap: 0.25 + 1, 0.5 + 0.75 and 0.75 + 0.25 clip at one.
        CHECK(at(28, 16, 0) == 255);
        CHECK(at(28, 16, 1) == 255);
        CHECK(at(28, 16, 2) == 255);
        // Over the square, one half: 0.25 + 0.5, 0.5 + 0.375, 0.75 + 0.125, each term rounded to 8 bits.
        CHECK(at(12, 16, 0) == doctest::Approx(191).epsilon(0.01));
        CHECK(at(12, 16, 1) == doctest::Approx(223).epsilon(0.01));
        CHECK(at(12, 16, 2) == doctest::Approx(223).epsilon(0.01));
        // Over transparency, the halves sum to the opaque color.
        CHECK(at(36, 8, 0) == 255);
        CHECK(at(36, 8, 1) == doctest::Approx(191).epsilon(0.01));
        CHECK(at(36, 8, 3) == 255);
        PrDrawStats stats = device.stats();
        CHECK(pipelineStats(stats, "add").primitives == 3 + 2);
        CHECK(pipelineStats(stats, "read").primitives == 0);
        CHECK(pipelineStats(stats, "snapshot").primitives == 0);
        CHECK(stats.layers == 0);

        constexpr uint32_t kWidth = 64;
        constexpr uint32_t kHeight = 32;
        PrDrawRenderer* renderer = createRenderer(gpuDevice);
        PrGpuTextureDesc textureDesc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_RgbaF16),
            PrUVec2{kWidth, kHeight}, PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(gpuDevice, &textureDesc, &texture) == PrStatus_Ok);
        PrDrawFrame* frame = prDrawFrameCreate(renderer);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(gpuDevice, nullptr, &commands));
        PrDrawTarget target{.extent = {kWidth, kHeight}, .format = PrPixelFormat_RgbaF16, .commands = commands};
        REQUIRE(prDrawFramePrepare(frame, wideList, &target) == PrStatus_Ok);
        PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
        PrGpuPass* encoder = beginPass(commands, &pass);
        prDrawFrameRender(frame, encoder, PrIVec2{0, 0});
        endPass(encoder, &pass);
        gpuSubmitAndWait(commands);
        Array<PrFloat16> wide(size_t(kWidth) * kHeight * 4);
        gpuTextureRead(gpuDevice, texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0},
            PrPixels{reinterpret_cast<uint8_t*>(wide.data()), size_t(kWidth) * 8, {kWidth, kHeight}});
        Array<PrFloat16> expected(wide.count());
        PrDrawRenderer* cpu = prDrawCpuCreate(harnessMemoryDevice(), nullptr);
        PrPixels into{reinterpret_cast<uint8_t*>(expected.data()), size_t(kWidth) * 8, {kWidth, kHeight}};
        REQUIRE(prDrawRendererRenderPixels(cpu, wideList, into, PrPixelFormat_RgbaF16) == PrStatus_Ok);
        prDrawRendererDestroy(cpu);
        auto value = [&](uint32_t x, uint32_t y, uint32_t k) {
            return prFloat16ToFloat(wide[(y * kWidth + x) * 4 + k]);
        };
        // Plus-lighter reads the destination in half floats, and clips its sums at one.
        CHECK(pipelineStats(prDrawFrameStats(frame), "add").primitives == 3);
        CHECK(pipelineStats(prDrawFrameStats(frame), "read").primitives +
            pipelineStats(prDrawFrameStats(frame), "snapshot").primitives == 2);
        CHECK(value(12, 30, 0) == doctest::Approx(1.0f));
        CHECK(value(12, 30, 1) == doctest::Approx(1.0f));
        CHECK(value(12, 30, 3) == doctest::Approx(1.0f));
        CHECK(value(4, 30, 0) == doctest::Approx(1.0f));
        // The halves sum to (2, 1, 0.5) at alpha one, past white.
        CHECK(value(36, 8, 0) == doctest::Approx(2.0f).epsilon(0.01));
        CHECK(value(36, 8, 1) == doctest::Approx(1.0f).epsilon(0.01));
        CHECK(value(36, 8, 2) == doctest::Approx(0.5f).epsilon(0.01));
        CHECK(value(36, 8, 3) == doctest::Approx(1.0f).epsilon(0.01));
        // The backends differ only at the ellipse's edges, by their coverage.
        uint32_t differing = 0;
        for (uint32_t i = 0; i < uint32_t(wide.count()); ++i) {
            float b = prFloat16ToFloat(expected[i]);
            differing += prF32Abs(prFloat16ToFloat(wide[i]) - b) > 32.0f / 255 * max(1.0f, prF32Abs(b)) ? 1 : 0;
        }
        CHECK(double(differing) / double(kWidth * kHeight) <= 0.01);
        prDrawFrameDestroy(frame);
        prDrawRendererDestroy(renderer);
        prGpuTextureRelease(gpuDevice, texture);
    });
    prDrawListRelease(wideList);
    prDrawListRelease(list);
}

TEST_CASE("the fragment renderer draws a group into the host's texture, which keeps each revision's contents once") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 8, 8);
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8), PrUVec2{4, 4},
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture held{};
        REQUIRE(prGpuTextureCreate(device.gpuDevice, &desc, &held) == PrStatus_Ok);
        uint64_t drawn = 0;
        PrDrawGroupLayer layer{.texture = held, .extent = {4, 4}, .drawn = &drawn, .sampling = PrDrawSampling_Nearest};
        // A list of revisions `first` to `last` of a group whose bounds cover the target. Revision 1 replaces the
        // texture's texels with red, and each later one draws half-opaque blue over the left half, which would darken
        // if it drew twice.
        auto list = [&](uint64_t first, uint64_t last) {
            PrDrawList* l = prDrawListCreate();
            layer.revision = last;
            PrDrawGroup group = prDrawGroupDefault();
            group.bounds = PrRect{0, 0, 8, 8};
            group.layer = &layer;
            prDrawListPushGroup(l, &group);
            for (uint64_t revision = first; revision <= last; ++revision) {
                PrDrawGroup segment = prDrawGroupDefault();
                segment.revision = revision;
                prDrawListPushGroup(l, &segment);
                if (revision == 1)
                    prDrawListRect(l, PrRect{0, 0, 8, 8},
                        {.color = PrColor{1, 0, 0, 1}, .composite = PrDrawComposite_Copy});
                else
                    prDrawListRect(l, PrRect{0, 0, 4, 8}, {.color = PrColor{0, 0, 1, 0.5f}});
                prDrawListPopGroup(l);
            }
            prDrawListPopGroup(l);
            return l;
        };
        auto pixel = [](const Array<uint8_t>& pixels, uint32_t x, uint32_t y) {
            const uint8_t* p = pixels.data() + (size_t(y) * 8 + x) * 4;
            return format("{},{},{},{}", p[0], p[1], p[2], p[3]);
        };
        PrDrawList* first = list(1, 1);
        Array<uint8_t> once = device.render(first);
        CHECK(drawn == 1);
        CHECK(pixel(once, 6, 6) == "255,0,0,255");
        // The same list again draws nothing new into the texture, which still shows what it holds.
        CHECK(pixel(device.render(first), 6, 6) == "255,0,0,255");
        // A list of revisions 1 and 2 draws only 2 over what the texture holds, and drawn again draws nothing new.
        PrDrawList* second = list(1, 2);
        Array<uint8_t> blended = device.render(second);
        CHECK(drawn == 2);
        CHECK(pixel(blended, 6, 6) == "255,0,0,255");
        CHECK(pixel(blended, 1, 1) != "255,0,0,255");
        CHECK(pixel(device.render(second), 1, 1) == pixel(blended, 1, 1));
        prDrawListRelease(first);
        prDrawListRelease(second);
        prGpuTextureRelease(device.gpuDevice, held);
    });
}

TEST_CASE("the fragment renderer reads the destination in the host's 8-bit texture under a half-float target") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8), PrUVec2{4, 4},
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture held{};
        REQUIRE(prGpuTextureCreate(gpuDevice, &desc, &held) == PrStatus_Ok);
        PrGpuTextureDesc targetDesc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(PrPixelFormat_RgbaF16),
            PrUVec2{8, 8}, PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture precise{};
        REQUIRE(prGpuTextureCreate(gpuDevice, &targetDesc, &precise) == PrStatus_Ok);
        // The group fills the host's texture with red and multiplies blue over it, which reads the destination: from a
        // snapshot of the texture on a device that cannot read its target.
        uint64_t drawn = 0;
        PrDrawGroupLayer layer{.texture = held, .extent = {4, 4}, .drawn = &drawn, .revision = 1};
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{0, 0, 8, 8};
        group.layer = &layer;
        PrDrawList* list = prDrawListCreate();
        prDrawListPushGroup(list, &group);
        prDrawListRect(list, PrRect{0, 0, 8, 8}, {.color = PrColor{1, 0, 0, 1}, .composite = PrDrawComposite_Copy});
        prDrawListRect(list, PrRect{0, 0, 8, 8}, {.color = PrColor{0, 0, 1, 1}, .blendMode = PrDrawBlendMode_Multiply});
        prDrawListPopGroup(list);
        PrDrawRenderer* renderer = createRenderer(gpuDevice);
        PrDrawFrame* frame = prDrawFrameCreate(renderer);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(gpuDevice, nullptr, &commands));
        PrDrawTarget target{.extent = {8, 8}, .format = PrPixelFormat_RgbaF16, .commands = commands};
        REQUIRE(prDrawFramePrepare(frame, list, &target) == PrStatus_Ok);
        PrGpuPassDesc passDesc = prGpuPassDescColor(precise, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
        PrGpuPass* encoder = beginPass(commands, &passDesc);
        prDrawFrameRender(frame, encoder, PrIVec2{0, 0});
        endPass(encoder, &passDesc);
        gpuSubmitAndWait(commands);
        CHECK(!prGpuDeviceIsLost(gpuDevice));
        uint8_t texels[4 * 4 * 4] = {};
        gpuTextureRead(gpuDevice, held, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, PrPixels{texels, 16, {4, 4}});
        CHECK(format("{},{},{},{}", texels[20], texels[21], texels[22], texels[23]) == "0,0,0,255");
        prDrawFrameDestroy(frame);
        prDrawRendererDestroy(renderer);
        prDrawListRelease(list);
        prGpuTextureRelease(gpuDevice, precise);
        prGpuTextureRelease(gpuDevice, held);
    });
}

TEST_CASE("the fragment renderer draws a rounded rectangle as one instance, and tessellates a large path") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 64);
        PrDrawList* list = prDrawListCreate();
        prDrawListCornerRect(list, prCornerRectRound(PrRect{8, 8, 40, 30}, 4), {.color = PrColor{1, 0, 0, 1}});
        device.render(list);
        CHECK(device.stats().primitives == 1);
        // A path too large for the atlas is tessellated, with one instance for each triangle.
        prDrawListClear(list);
        PrPath* path = prPathCreate();
        prPathMoveTo(path, PrVec2{4, 4});
        prPathLineTo(path, PrVec2{140, 10});
        prPathLineTo(path, PrVec2{10, 140});
        prPathClose(path);
        prDrawListPath(list, path, PrPathFillRule_NonZero, {.color = PrColor{0, 0, 1, 1}});
        device.render(list);
        CHECK(device.stats().primitives > 1);
        prPathDestroy(path);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer draws decorations and borders that are rectangles as rectangles, as cpu does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 96, 64);
        PrDrawList* list = prDrawListCreate();
        const PrColor ink{0.1f, 0.2f, 0.6f, 1};
        // A solid and a double decoration, between pixels.
        PrDrawDecoration solid{.origin = PrVec2{4, 6.3f}, .length = 80.5f, .thickness = 2.5f};
        PrDrawDecoration twice{
            .origin = PrVec2{4.5f, 16.6f},
            .length = 70,
            .thickness = 1.5f,
            .style = PrDrawDecorationStyle_Double,
        };
        prDrawListDecoration(list, &solid, {.color = ink});
        prDrawListDecoration(list, &twice, {.color = PrColor{0.8f, 0.2f, 0.1f, 0.7f}});
        // A rule under a box and a bar left of one, between pixels, and a box whose sides of one color meet on pixels.
        PrDrawBorder rule{.shape = {.rect = PrRect{4.5f, 22, 90.25f, 30.5f}}};
        rule.sides[PrRectSide_Bottom] = PrDrawBorderSide{.width = 1.5f, .style = PrDrawBorderStyle_Solid, .color = ink};
        PrDrawBorder bar{.shape = {.rect = PrRect{4.25f, 34, 40, 60}}};
        bar.sides[PrRectSide_Left] = PrDrawBorderSide{.width = 3, .style = PrDrawBorderStyle_Solid, .color = ink};
        PrDrawBorder box{.shape = {.rect = PrRect{50, 34, 92, 60}}};
        for (PrDrawBorderSide& side : box.sides)
            side = PrDrawBorderSide{.width = 2, .style = PrDrawBorderStyle_Solid, .color = ink};
        prDrawListBorder(list, &rule, {.color = PrColor{1, 1, 1, 1}});
        prDrawListBorder(list, &bar, {.color = PrColor{1, 1, 1, 1}});
        prDrawListBorder(list, &box, {.color = PrColor{1, 1, 1, 1}});
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 96, 64);
        PrDrawStats stats = device.stats();
        CHECK(stats.pathFills == 0);
        CHECK(pipelineStats(stats, "basic").primitives == 1 + 2 + 1 + 1 + 4);
        CHECK(stats.primitives == 1 + 2 + 1 + 1 + 4);
        CHECK(fractionDiffering(drawn, expected, 1) == 0);
        // A dotted decoration is a path. Sides of two colors that meet at a square corner divide along its diagonal,
        // which the general pipeline draws. Sides of one color that meet between pixels draw as one ring, without the
        // seam that two rectangles would leave.
        prDrawListClear(list);
        PrDrawDecoration dotted = solid;
        dotted.style = PrDrawDecorationStyle_Dotted;
        prDrawListDecoration(list, &dotted, {.color = ink});
        box.sides[PrRectSide_Top].color = PrColor{0.8f, 0.2f, 0.1f, 1};
        prDrawListBorder(list, &box, {.color = PrColor{1, 1, 1, 1}});
        PrDrawBorder between{.shape = {.rect = PrRect{4.5f, 34.5f, 40.5f, 60.5f}}};
        for (PrDrawBorderSide& side : between.sides)
            side = PrDrawBorderSide{.width = 2, .style = PrDrawBorderStyle_Solid, .color = ink};
        prDrawListBorder(list, &between, {.color = PrColor{1, 1, 1, 1}});
        drawn = device.render(list);
        expected = cpuRender(list, 96, 64);
        stats = device.stats();
        CHECK(stats.pathFills >= 1);
        CHECK(pipelineStats(stats, "general").primitives == 1);
        CHECK(pipelineStats(stats, "round").primitives == 1);
        CHECK(fractionDiffering(drawn, expected, 24) <= 0.01);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer draws each band of a border whose sides color their bands as one ring, as cpu does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 64);
        PrDrawList* list = prDrawListCreate();
        // A rounded groove in one color, a ridge whose sides differ in color and a double border whose sides differ,
        // between pixels. Each is two bands whose sides meet along their corners' lines.
        PrDrawBorder groove{.shape = prCornerRectRound(PrRect{4.5f, 4.25f, 40, 58}, 8)};
        for (PrDrawBorderSide& side : groove.sides)
            side = PrDrawBorderSide{.width = 6, .style = PrDrawBorderStyle_Groove, .color = PrColor{0.6f, 0.6f, 0.6f, 1}};
        PrDrawBorder ridge{.shape = {.rect = PrRect{44.25f, 4.5f, 82, 58.5f}}};
        PrDrawBorder twice{.shape = prCornerRectRound(PrRect{86.5f, 4, 124, 58}, 6)};
        for (uint32_t k = 0; k < 4; ++k) {
            PrColor color{0.2f + 0.2f * float(k), 0.5f, 0.8f - 0.2f * float(k), 1};
            ridge.sides[k] = PrDrawBorderSide{.width = 5, .style = PrDrawBorderStyle_Ridge, .color = color};
            twice.sides[k] = PrDrawBorderSide{.width = 7.5f, .style = PrDrawBorderStyle_Double, .color = color};
        }
        prDrawListBorder(list, &groove, {.color = PrColor{1, 1, 1, 1}});
        prDrawListBorder(list, &ridge, {.color = PrColor{1, 1, 1, 1}});
        prDrawListBorder(list, &twice, {.color = PrColor{1, 1, 1, 1}});
        Array<uint8_t> drawn = device.render(list);
        Array<uint8_t> expected = cpuRender(list, 128, 64);
        PrDrawStats stats = device.stats();
        CHECK(stats.pathFills == 0);
        CHECK(stats.primitives == 6);
        CHECK(fractionDiffering(drawn, expected, 24) <= 0.01);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer leaves out the middle of a large ring, and renders it as one quad does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 96);
        PrDrawList* list = prDrawListCreate();
        const PrColor ink{0.1f, 0.2f, 0.6f, 1};
        // A rounded border of one color is one ring, drawn as four corner boxes and four strips.
        PrDrawBorder round{.shape = prCornerRectRound(PrRect{4.5f, 4.25f, 120, 90}, 12)};
        for (PrDrawBorderSide& side : round.sides)
            side = PrDrawBorderSide{.width = 3, .style = PrDrawBorderStyle_Solid, .color = ink};
        prDrawListBorder(list, &round, {.color = PrColor{1, 1, 1, 1}});
        // Device::render checks that the pieces render what one quad renders.
        device.render(list);
        PrDrawStats stats = device.stats();
        CHECK(pipelineStats(stats, "round").primitives == 8);
        CHECK(pipelineStats(stats, "round").pixels < 118u * 90u / 2);
        // Rings of other kinds, at fractional scales, between pixels and with wide corners: a stroked rounded
        // rectangle, a groove whose two bands each color its sides, sides of colors that differ, and a ring that is too
        // small to divide or turned.
        prDrawListClear(list);
        prDrawListPushTransformAffine2(list, prAffine2Scale(PrVec2{1.3f, 0.9f}));
        PrDrawStroke stroke = prDrawStrokeDefault();
        stroke.shape.width = 2.5f;
        prDrawListCornerRect(list, prCornerRectRound(PrRect{3.3f, 4.1f, 60, 50}, 9),
            {.color = PrColor{0.8f, 0.2f, 0.1f, 0.8f}, .stroke = &stroke});
        PrDrawBorder groove{.shape = prCornerRectRound(PrRect{50.5f, 10, 95, 95}, 16)};
        for (PrDrawBorderSide& side : groove.sides)
            side = PrDrawBorderSide{.width = 6, .style = PrDrawBorderStyle_Groove, .color = PrColor{0.3f, 0.6f, 0.2f, 1}};
        prDrawListBorder(list, &groove, {.color = PrColor{1, 1, 1, 1}});
        prDrawListPopTransform(list);
        PrDrawBorder sided{.shape = prCornerRectRound(PrRect{6.5f, 50.5f, 70, 94}, 10)};
        sided.sides[PrRectSide_Bottom] = PrDrawBorderSide{.width = 4, .style = PrDrawBorderStyle_Solid, .color = ink};
        sided.sides[PrRectSide_Left] =
            PrDrawBorderSide{.width = 2, .style = PrDrawBorderStyle_Solid, .color = PrColor{0.9f, 0.6f, 0.1f, 1}};
        prDrawListBorder(list, &sided, {.color = PrColor{1, 1, 1, 1}});
        PrDrawBorder small{.shape = prCornerRectRound(PrRect{100, 4, 120, 20}, 5)};
        for (PrDrawBorderSide& side : small.sides)
            side = PrDrawBorderSide{.width = 2, .style = PrDrawBorderStyle_Solid, .color = ink};
        prDrawListBorder(list, &small, {.color = PrColor{1, 1, 1, 1}});
        prDrawListPushTransformAffine2(list, prAffine2Concat(prAffine2Rotate(0.2f), prAffine2Translate(PrVec2{70, 40})));
        prDrawListBorder(list, &round, {.color = PrColor{1, 1, 1, 1}});
        prDrawListPopTransform(list);
        device.render(list);
        stats = device.stats();
        // The stroke, the groove's two bands and the sided ring are divided. The small ring and the turned one are not.
        CHECK(stats.primitives > 1 + 2 + 1 + 2);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer leaves out what later opaque rectangles hide, and renders as it would without") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 256, 256);
        PrDrawList* list = prDrawListCreate();
        const PrColor gray{0.9f, 0.9f, 0.9f, 1};
        // A page's background, and a translucent rectangle over it, under a white body of the same size are left out.
        prDrawListRect(list, PrRect{0, 0, 256, 256}, {.color = PrColor{1, 0, 0, 1}});
        prDrawListRect(list, PrRect{10.5f, 10.5f, 246.5f, 30.25f}, {.color = PrColor{0, 0, 1, 0.5f}});
        prDrawListRect(list, PrRect{0, 0, 256, 256}, {.color = PrColor{1, 1, 1, 1}});
        // The body and a content column under a header that spans the page's top are cut to the part below the header.
        // The column's edges lie between pixels, so it keeps its antialiased edges below the header.
        prDrawListRect(list, PrRect{20.5f, 0, 230.25f, 250.5f}, {.color = gray});
        prDrawListRect(list, PrRect{0, 0, 256, 120}, {.color = PrColor{0.2f, 0.3f, 0.4f, 1}});
        device.render(list);
        PrDrawStats stats = device.stats();
        CHECK(stats.hiddenInstances == 2);
        CHECK(stats.cutInstances == 2);
        CHECK(stats.primitives == 3);
        // The body and the header are large rectangles that replace what they cover, which draw without blending
        // (FragmentClass_Opaque). The column's antialiased edges blend.
        CHECK(pipelineStats(stats, "opaque").primitives == 2);
        CHECK(pipelineStats(stats, "basic").primitives == 1);
        // A piece too small to be opaque blends: the body under a taller header leaves 256 by 56 pixels.
        prDrawListClear(list);
        prDrawListRect(list, PrRect{0, 0, 256, 256}, {.color = PrColor{1, 1, 1, 1}});
        prDrawListRect(list, PrRect{0, 0, 256, 200}, {.color = PrColor{0.2f, 0.3f, 0.4f, 1}});
        device.render(list);
        stats = device.stats();
        CHECK(stats.cutInstances == 1);
        CHECK(pipelineStats(stats, "opaque").primitives == 1);
        CHECK(pipelineStats(stats, "basic").primitives == 1);
        // Nothing before an instance that reads the destination is hidden by what follows it, nor is a rectangle hidden
        // by a translucent one, a clipped one with a shape, or one whose edges cover no pixel whole.
        prDrawListClear(list);
        prDrawListRect(list, PrRect{0, 0, 256, 256}, {.color = PrColor{1, 0, 0, 1}});
        prDrawListRect(list, PrRect{40, 40, 200, 200}, {
            .color = PrColor{0.2f, 0.8f, 0.2f, 1},
            .blendMode = PrDrawBlendMode_Multiply,
        });
        prDrawListRect(list, PrRect{0, 0, 256, 256}, {.color = PrColor{1, 1, 1, 0.99f}});
        prDrawListPushClipCornerRect(list, prCornerRectRound(PrRect{0, 0, 256, 256}, 30), PrDrawEdges_Antialiased);
        prDrawListRect(list, PrRect{0, 0, 256, 256}, {.color = gray});
        prDrawListPopClip(list);
        prDrawListRect(list, PrRect{0.5f, 0.5f, 1.5f, 255.5f}, {.color = gray});
        device.render(list);
        stats = device.stats();
        CHECK(stats.hiddenInstances == 0);
        CHECK(stats.cutInstances == 0);
        // Inside a knockout group, each rectangle composites against the group's initial state, so none hides another.
        // Inside a translucent group, two rectangles that together cover one beneath hide it.
        prDrawListClear(list);
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{0, 0, 256, 256};
        group.opacity = 0.5f;
        group.knockout = true;
        prDrawListPushGroup(list, &group);
        prDrawListRect(list, PrRect{0, 0, 256, 256}, {.color = PrColor{1, 0, 0, 1}});
        prDrawListRect(list, PrRect{0, 0, 256, 256}, {.color = gray});
        prDrawListPopGroup(list);
        group.knockout = false;
        prDrawListPushGroup(list, &group);
        prDrawListRect(list, PrRect{0, 0, 256, 256}, {.color = PrColor{1, 0, 0, 1}});
        prDrawListRect(list, PrRect{0, 0, 256, 128}, {.color = gray});
        prDrawListRect(list, PrRect{0, 128, 256, 256}, {.color = gray});
        prDrawListPopGroup(list);
        device.render(list);
        stats = device.stats();
        CHECK(stats.hiddenInstances == 1);
        CHECK(stats.cutInstances == 0);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer's statistics count each pipeline's instances and pixels, its layers and splits") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 64);
        PrDrawList* list = prDrawListCreate();
        // A rectangle is basic. An instance counts the box of its corners, widened by a pixel on each side, within the
        // surface.
        prDrawListRect(list, PrRect{0, 0, 16, 16}, {.color = PrColor{1, 0, 0, 1}});
        device.render(list);
        PrDrawStats stats = device.stats();
        CHECK(stats.pipelineCount >= 2);
        CHECK(pipelineStats(stats, "basic").primitives == 1);
        CHECK(pipelineStats(stats, "basic").pixels == 17 * 17);
        CHECK(pipelineStats(stats, "general").primitives == 0);
        // A rounded rectangle draws with the round pipeline, in a draw of its own. Its bounds include a pixel for its
        // antialiased edge.
        prDrawListCornerRect(list, prCornerRectRound(PrRect{20, 20, 40, 40}, 4), {.color = PrColor{0, 0, 1, 1}});
        device.render(list);
        stats = device.stats();
        CHECK(pipelineStats(stats, "basic").primitives == 1);
        CHECK(pipelineStats(stats, "basic").draws == 1);
        CHECK(pipelineStats(stats, "round").primitives == 1);
        CHECK(pipelineStats(stats, "round").pixels == 24 * 24);
        CHECK(pipelineStats(stats, "round").draws == 1);
        CHECK(pipelineStats(stats, "general").primitives == 0);
        CHECK(stats.draws == 2);
        CHECK(stats.passes == 1);
        CHECK(stats.layers == 0);
        CHECK(stats.listSplits == 0);
        // A translucent group of overlapping rectangles draws into a layer over its bounds, which is composited through
        // the layer pipeline.
        prDrawListClear(list);
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = PrRect{8, 8, 40, 40};
        group.opacity = 0.5f;
        prDrawListPushGroup(list, &group);
        prDrawListRect(list, PrRect{8, 8, 40, 40}, {.color = PrColor{0, 1, 0, 1}});
        prDrawListRect(list, PrRect{16, 16, 32, 32}, {.color = PrColor{0, 0, 1, 1}});
        prDrawListPopGroup(list);
        device.render(list);
        stats = device.stats();
        CHECK(stats.layers == 1);
        CHECK(stats.layerPixels == 32 * 32);
        CHECK(stats.layerPasses == 1);
        CHECK(stats.passes == 2);
        CHECK(stats.listSplits == 0);
        // A backdrop reads what the list drew beneath it, which splits the list there.
        prDrawListClear(list);
        prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = PrColor{1, 1, 1, 1}});
        PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
        blur.blur.sigma = PrVec2{2, 2};
        pushFiltered(list, PrRect{8, 8, 40, 40}, filterOf(blur), true);
        prDrawListRect(list, PrRect{8, 8, 40, 40}, {.color = PrColor{0, 0, 0, 0.5f}});
        prDrawListPopGroup(list);
        device.render(list);
        CHECK(device.stats().listSplits == 1);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer draws each instance with the smallest class that renders it, as the general one does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 128, 128);
        Array<uint8_t> texels(16 * 16 * 4);
        for (uint32_t t = 0; t < 16 * 16; ++t) {
            texels[t * 4] = uint8_t(t * 7);
            texels[t * 4 + 1] = uint8_t(255 - t);
            texels[t * 4 + 2] = uint8_t((t % 16) * 16);
            texels[t * 4 + 3] = t % 5 == 0 ? 128 : 255;
        }
        const PrTextureSource* image = prTextureSourceCreateCopy(PrPixelView{texels.data(), 64, {16, 16}},
            PrPixelFormat_Rgba8, PrTextureAlpha_Premultiplied);
        PrDrawSource source = imageIn(device.textures, image, PrRect{0, 0, 16, 16});
        PrDrawSource levels = imageIn(device.textures, image, PrRect{0, 0, 16, 16}, PrDrawSampling_Mipmap);
        for (uint32_t which = 0; which < countOf(kClassDrawings); ++which) {
            const ClassDrawing& c = kClassDrawings[which];
            CAPTURE(c.name);
            PrDrawList* list = prDrawListCreate();
            prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = PrColor{0.9f, 0.9f, 0.8f, 1}});
            recordClassDrawing(list, which, source, levels);
            // Device::render checks that the general pipeline renders the same pixels.
            device.render(list);
            PrDrawStats stats = device.stats();
            String drawn;
            for (uint32_t i = 0; i < stats.pipelineCount; ++i) {
                if (stats.pipelines[i].primitives != 0)
                    drawn = format("{} {} {}", drawn, stats.pipelines[i].name, stats.pipelines[i].primitives);
            }
            CAPTURE(drawn);
            bool slots = (prGpuDeviceInfo(gpuDevice).features & PrGpuFeatureFlag_Bindless) == 0;
            PrStringView pipeline = slots && c.slotsPipeline.size != 0 ? c.slotsPipeline : c.pipeline;
            CHECK(pipelineStats(stats, pipeline).primitives >= 1);
            if (pipeline != "general")
                CHECK(pipelineStats(stats, "general").primitives == 0);
            prDrawListRelease(list);
        }
        prTextureSourceRelease(image);
    });
}

TEST_CASE("the fragment renderer gathers instances of a class into runs past instances whose pixels they miss") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 96, 32);
        PrDrawList* list = prDrawListCreate();
        // Rectangles and rounded rectangles that alternate, each apart from the others, draw in a run of each class.
        for (uint32_t k = 0; k < 6; ++k) {
            float x = float(k) * 16;
            if (k % 2 == 0)
                prDrawListRect(list, PrRect{x + 1, 2, x + 13, 14}, {.color = PrColor{0.8f, 0.2f, 0.2f, 1}});
            else
                prDrawListCornerRect(list, prCornerRectRound(PrRect{x + 1, 2, x + 13, 14}, 4),
                    {.color = PrColor{0.2f, 0.2f, 0.8f, 1}});
        }
        device.render(list);
        PrDrawStats stats = device.stats();
        CHECK(pipelineStats(stats, "basic").primitives == 3);
        CHECK(pipelineStats(stats, "basic").draws == 1);
        CHECK(pipelineStats(stats, "round").draws == 1);
        CHECK(stats.draws == 2);
        // Where each overlaps the one before, they keep their order, and each draws on its own.
        prDrawListClear(list);
        for (uint32_t k = 0; k < 6; ++k) {
            float x = float(k) * 10;
            if (k % 2 == 0)
                prDrawListRect(list, PrRect{x + 1, 2, x + 13, 14}, {.color = PrColor{0.8f, 0.2f, 0.2f, 1}});
            else
                prDrawListCornerRect(list, prCornerRectRound(PrRect{x + 1, 2, x + 13, 14}, 4),
                    {.color = PrColor{0.2f, 0.2f, 0.8f, 1}});
        }
        device.render(list);
        CHECK(device.stats().draws == 6);
        // An instance that reads the destination keeps its place, and nothing moves past it.
        prDrawListClear(list);
        prDrawListRect(list, PrRect{1, 2, 13, 14}, {.color = PrColor{0.8f, 0.2f, 0.2f, 1}});
        prDrawListRect(list, PrRect{17, 2, 29, 14}, {
            .color = PrColor{0.2f, 0.8f, 0.2f, 1},
            .blendMode = PrDrawBlendMode_Multiply,
        });
        prDrawListRect(list, PrRect{33, 2, 45, 14}, {.color = PrColor{0.8f, 0.2f, 0.2f, 1}});
        device.render(list);
        CHECK(pipelineStats(device.stats(), "basic").draws == 2);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer's statistics count the layers that each cause made, and their pixels") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        bool targetReads = (prGpuDeviceInfo(gpuDevice).features & PrGpuFeatureFlag_TargetReads) != 0;
        Device device(gpuDevice, 64, 64);
        // Renders the list and checks that the causes add up to the layers. Returns the layers of each cause.
        auto layersOf = [&](const PrDrawList* list) {
            device.render(list);
            PrDrawStats stats = device.stats();
            uint32_t count = 0;
            uint64_t pixels = 0;
            for (const PrDrawLayerStats& cause : stats.layerCauses) {
                count += cause.count;
                pixels += cause.pixels;
            }
            CHECK(count == stats.layers);
            CHECK(pixels == stats.layerPixels);
            return stats;
        };
        // Returns the number of layers of causes other than `cause`.
        auto others = [](const PrDrawStats& stats, PrDrawLayerCause cause) {
            uint32_t count = 0;
            for (uint32_t i = 0; i < PrDrawLayerCause_Count; ++i)
                count += i != cause ? stats.layerCauses[i].count : 0;
            return count;
        };
        PrRect cell{8, 8, 40, 40};
        auto overlapping = [&](PrDrawList* list) {
            prDrawListRect(list, PrRect{8, 8, 32, 32}, {.color = PrColor{1, 0, 0, 1}});
            prDrawListRect(list, PrRect{16, 16, 40, 40}, {.color = PrColor{0, 0, 1, 1}});
        };
        PrDrawList* list = prDrawListCreate();
        {
            INFO("a translucent group of overlapping shapes");
            prDrawListClear(list);
            PrDrawGroup group = prDrawGroupDefault();
            group.bounds = cell;
            group.opacity = 0.5f;
            prDrawListPushGroup(list, &group);
            overlapping(list);
            prDrawListPopGroup(list);
            PrDrawStats stats = layersOf(list);
            CHECK(stats.layerCauses[PrDrawLayerCause_Opacity].count == 1);
            CHECK(stats.layerCauses[PrDrawLayerCause_Opacity].pixels == 32 * 32);
            CHECK(others(stats, PrDrawLayerCause_Opacity) == 0);
        }
        {
            INFO("an isolated group that holds a blend mode");
            prDrawListClear(list);
            PrDrawGroup group = prDrawGroupDefault();
            group.bounds = cell;
            group.isolated = true;
            prDrawListPushGroup(list, &group);
            prDrawListRect(list, cell, {.color = PrColor{1, 0, 0, 1}});
            prDrawListRect(list, cell, {.color = PrColor{0, 0, 1, 1}, .blendMode = PrDrawBlendMode_Multiply});
            prDrawListPopGroup(list);
            PrDrawStats stats = layersOf(list);
            CHECK(stats.layerCauses[PrDrawLayerCause_Isolation].count == 1);
            // A device that cannot read its target reads snapshots of the group's layer instead.
            CHECK(others(stats, PrDrawLayerCause_Isolation) == stats.layerCauses[PrDrawLayerCause_Snapshot].count);
            CHECK((stats.layerCauses[PrDrawLayerCause_Snapshot].count != 0) == !targetReads);
        }
        {
            INFO("a group blended by multiply");
            prDrawListClear(list);
            PrDrawGroup group = prDrawGroupDefault();
            group.bounds = cell;
            group.blendMode = PrDrawBlendMode_Multiply;
            prDrawListPushGroup(list, &group);
            overlapping(list);
            prDrawListPopGroup(list);
            PrDrawStats stats = layersOf(list);
            CHECK(stats.layerCauses[PrDrawLayerCause_Blending].count == 1);
            CHECK(stats.layerCauses[PrDrawLayerCause_Blending].pixels == 32 * 32);
            CHECK(others(stats, PrDrawLayerCause_Blending) == stats.layerCauses[PrDrawLayerCause_Snapshot].count);
        }
        {
            INFO("a filter: the group's contents, and a blur's two steps");
            prDrawListClear(list);
            PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
            blur.blur.sigma = PrVec2{2, 2};
            pushFiltered(list, cell, filterOf(blur), false);
            overlapping(list);
            prDrawListPopGroup(list);
            PrDrawStats stats = layersOf(list);
            CHECK(stats.layerCauses[PrDrawLayerCause_Filter].count == 3);
            CHECK(others(stats, PrDrawLayerCause_Filter) == 0);
        }
        {
            INFO("a backdrop: the list's own layer, the steps of its filter and the group");
            prDrawListClear(list);
            prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = PrColor{1, 1, 1, 1}});
            PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
            blur.blur.sigma = PrVec2{2, 2};
            pushFiltered(list, cell, filterOf(blur), true);
            prDrawListRect(list, cell, {.color = PrColor{0, 0, 0, 0.5f}});
            prDrawListPopGroup(list);
            PrDrawStats stats = layersOf(list);
            CHECK(stats.layerCauses[PrDrawLayerCause_Backdrop].count == 4);
            // The group's layer and the steps' layers cover the cell, and the group's holds what lies beneath as far
            // past it as the blur reads, four sigmas.
            CHECK(stats.layerCauses[PrDrawLayerCause_Backdrop].pixels >= 64 * 64 + 3 * 32 * 32);
            CHECK(stats.layerCauses[PrDrawLayerCause_Backdrop].pixels <= 64 * 64 + 3 * 48 * 48);
            CHECK(others(stats, PrDrawLayerCause_Backdrop) == 0);
        }
        {
            INFO("a mask: the mask's coverage and the masked contents");
            prDrawListClear(list);
            PrDrawColorStop stops[2] = {
                {.offset = 0, .color = PrColor{1, 1, 1, 1}},
                {.offset = 1, .color = PrColor{0, 0, 0, 1}},
            };
            PrDrawBrush brush = prDrawBrushLinear(PrVec2{8, 0}, PrVec2{40, 0}, stops, 2);
            PrDrawMask mask = prDrawMaskDefault(&brush);
            PrDrawGroup group = prDrawGroupDefault();
            group.bounds = cell;
            group.mask = &mask;
            prDrawListPushGroup(list, &group);
            overlapping(list);
            prDrawListPopGroup(list);
            PrDrawStats stats = layersOf(list);
            CHECK(stats.layerCauses[PrDrawLayerCause_Mask].count == 2);
            CHECK(others(stats, PrDrawLayerCause_Mask) == 0);
        }
        {
            INFO("a projected group");
            prDrawListClear(list);
            PrMatrix4 tilted = tiltedPlane(0.8f, 90, PrVec2{32, 32});
            PrDrawGroup group = prDrawGroupDefault();
            group.bounds = PrRect{-16, -16, 16, 16};
            group.projection = &tilted;
            prDrawListPushGroup(list, &group);
            planeContent(list, group.bounds);
            prDrawListPopGroup(list);
            PrDrawStats stats = layersOf(list);
            CHECK(stats.layerCauses[PrDrawLayerCause_Projection].count == 1);
            CHECK(others(stats, PrDrawLayerCause_Projection) == 0);
        }
        {
            INFO("a clip to a path");
            prDrawListClear(list);
            PrPath* triangle = prPathCreate();
            prPathMoveTo(triangle, PrVec2{8, 40});
            prPathLineTo(triangle, PrVec2{24, 8});
            prPathLineTo(triangle, PrVec2{40, 40});
            prPathClose(triangle);
            prDrawListPushClipPath(list, triangle, PrPathFillRule_NonZero, PrDrawEdges_Antialiased);
            prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = PrColor{0, 0, 0, 1}});
            prDrawListPopClip(list);
            prPathDestroy(triangle);
            PrDrawStats stats = layersOf(list);
            CHECK(stats.layerCauses[PrDrawLayerCause_ClipMask].count == 1);
            CHECK(others(stats, PrDrawLayerCause_ClipMask) == 0);
        }
        {
            INFO("a clip to a path that outlines a rounded rectangle, and to the rounded rectangle itself");
            prDrawListClear(list);
            PrPath* rounded = prPathCreate();
            prPathAddCornerRect(rounded, prCornerRectRound(cell, 6));
            prDrawListPushClipPath(list, rounded, PrPathFillRule_NonZero, PrDrawEdges_Antialiased);
            prDrawListPushClipCornerRect(list, prCornerRectRound(PrRect{12, 4, 44, 36}, 9), PrDrawEdges_Antialiased);
            prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = PrColor{0, 0, 0, 1}});
            prDrawListPopClip(list);
            prDrawListPopClip(list);
            prPathDestroy(rounded);
            PrDrawStats stats = layersOf(list);
            CHECK(stats.layerCauses[PrDrawLayerCause_ClipMask].count == 0);
            CHECK(stats.layers == 0);
        }
        {
            INFO("a list drawn as an image");
            prDrawListClear(list);
            PrDrawList* source = prDrawListCreate();
            overlapping(source);
            PrDrawBrush brush = prDrawBrushImage(prDrawSourceList(source, cell), cell, PrDrawSampling_Linear);
            prDrawListRect(list, cell, {.brush = &brush});
            PrDrawStats stats = layersOf(list);
            CHECK(stats.layerCauses[PrDrawLayerCause_ListSource].count == 1);
            CHECK(stats.layerCauses[PrDrawLayerCause_ListSource].pixels == 32 * 32);
            CHECK(others(stats, PrDrawLayerCause_ListSource) == 0);
            prDrawListRelease(source);
        }
        {
            INFO("a command that reads the destination");
            prDrawListClear(list);
            prDrawListRect(list, cell, {.color = PrColor{1, 0, 0, 1}});
            prDrawListRect(list, cell, {.color = PrColor{0, 0, 1, 1}, .blendMode = PrDrawBlendMode_Multiply});
            PrDrawStats stats = layersOf(list);
            // A device that reads its target needs no layer. Any other draws the list into a layer of its own, and the
            // command reads a snapshot of it.
            CHECK(stats.layerCauses[PrDrawLayerCause_Snapshot].count == (targetReads ? 0 : 2));
            CHECK(others(stats, PrDrawLayerCause_Snapshot) == 0);
        }
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer draws each layer in one pass, and splits it only where a backdrop reads it") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 64);
        PrDrawList* list = prDrawListCreate();
        // Nested translucent groups, each of which draws before and after the group nested in it.
        prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = PrColor{1, 1, 1, 1}});
        for (uint32_t depth = 0; depth < 3; ++depth) {
            float inset = float(depth) * 8;
            PrDrawGroup group = prDrawGroupDefault();
            group.bounds = PrRect{inset, inset, 64 - inset, 64 - inset};
            group.opacity = 0.8f;
            prDrawListPushGroup(list, &group);
            prDrawListRect(list, PrRect{inset, inset, inset + 12, 64 - inset}, {.color = PrColor{1, 0, 0, 1}});
        }
        for (uint32_t depth = 3; depth-- > 0;) {
            float inset = float(depth) * 8;
            prDrawListRect(list, PrRect{64 - inset - 12, inset, 64 - inset, 64 - inset}, {.color = PrColor{0, 0, 1, 1}});
            prDrawListPopGroup(list);
        }
        Array<uint8_t> drawn = device.render(list);
        PrDrawStats stats = device.stats();
        CHECK(stats.layers == 3);
        CHECK(stats.layerPasses == 3);
        CHECK(stats.listSplits == 0);
        CHECK(stats.passes == 4);
        CHECK(fractionDiffering(drawn, cpuRender(list, 64, 64), 2) <= 0.001);
        // A backdrop in the innermost group reads what its parent drew so far, which splits the parent's drawing there.
        prDrawListClear(list);
        prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = PrColor{1, 1, 1, 1}});
        PrDrawGroup outer = prDrawGroupDefault();
        outer.bounds = PrRect{0, 0, 64, 64};
        outer.opacity = 0.9f;
        prDrawListPushGroup(list, &outer);
        subject(list, PrRect{0, 0, 64, 64});
        PrDrawFilterNode blur = nodeOf(PrDrawFilterKind_Blur);
        blur.blur.sigma = PrVec2{3, 3};
        pushFiltered(list, PrRect{8, 8, 40, 40}, filterOf(blur), true);
        prDrawListRect(list, PrRect{8, 8, 40, 40}, {.color = PrColor{1, 1, 1, 0.3f}});
        prDrawListPopGroup(list);
        prDrawListRect(list, PrRect{44, 44, 60, 60}, {.color = PrColor{0, 0.5f, 0, 1}});
        prDrawListPopGroup(list);
        drawn = device.render(list);
        stats = device.stats();
        // Nothing reads the destination, so no layer is a snapshot, and each split adds one pass.
        CHECK(stats.listSplits >= 1);
        CHECK(stats.layerPasses == stats.layers + stats.listSplits);
        CHECK(fractionDiffering(drawn, cpuRender(list, 64, 64), 32) <= 0.01);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer draws groups that need no layer straight onto their parent, as the layer would") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 64);
        uint8_t texels[4 * 4 * 4];
        for (uint32_t t = 0; t < 16; ++t) {
            texels[t * 4] = uint8_t(t * 16);
            texels[t * 4 + 1] = uint8_t(255 - t * 16);
            texels[t * 4 + 2] = 128;
            texels[t * 4 + 3] = 255;
        }
        const PrTextureSource* image = prTextureSourceCreateCopy(PrPixelView{texels, 16, {4, 4}}, PrPixelFormat_Rgba8,
            PrTextureAlpha_Premultiplied);
        // The groups that need no layer alone: an isolated group of two overlapping translucent shapes, and translucent
        // groups of one rectangle, one rotated corner rectangle, one image and one rotated ellipse. `layered` adds a
        // command to each group that draws nothing but needs a layer. `surround` draws the group onto the target, into
        // a knockout group, or under an antialiased clip whose edges cut pixels.
        auto record = [&](uint32_t which, uint32_t surround, bool layered) {
            PrDrawList* list = prDrawListCreate();
            prDrawListRect(list, PrRect{0, 0, 64, 32}, {.color = PrColor{0.9f, 0.8f, 0.2f, 1}});
            prDrawListRect(list, PrRect{0, 32, 64, 64}, {.color = PrColor{0.1f, 0.3f, 0.7f, 1}});
            PrDrawGroup knockout = prDrawGroupDefault();
            knockout.bounds = PrRect{0, 0, 64, 64};
            knockout.knockout = true;
            if (surround == 1)
                prDrawListPushGroup(list, &knockout);
            if (surround == 2)
                prDrawListPushClipRect(list, PrRect{12.5f, 6.5f, 30.5f, 32.5f}, PrDrawEdges_Antialiased);
            // A clip whose edges cut pixels outside the group's box covers the box whole.
            if (surround == 3)
                prDrawListPushClipRect(list, PrRect{2.5f, 3.5f, 61.5f, 60.5f}, PrDrawEdges_Antialiased);
            PrDrawGroup group = prDrawGroupDefault();
            group.bounds = PrRect{4, 4, 60, 60};
            group.isolated = which == 0;
            group.opacity = which == 0 ? 1 : 0.6f;
            prDrawListPushGroup(list, &group);
            PrDrawBrush brush = prDrawBrushImage(imageIn(device.textures, image, PrRect{0, 0, 4, 4}),
                PrRect{10, 10, 50, 50}, PrDrawSampling_Linear);
            switch (which) {
                case 0:
                    prDrawListRect(list, PrRect{8, 8, 40, 40}, {.color = PrColor{1, 0, 0, 0.7f}});
                    prDrawListEllipse(list, PrVec2{36, 36}, PrVec2{16, 12}, 0, {.color = PrColor{0, 1, 0, 0.5f}});
                    break;
                case 1:
                    prDrawListRect(list, PrRect{8.5f, 8.25f, 40.5f, 50.75f}, {.color = PrColor{1, 0, 0, 0.9f}});
                    break;
                case 2:
                    prDrawListPushTransformAffine2(list,
                        prAffine2Concat(prAffine2Rotate(0.3f), prAffine2Translate(PrVec2{32, 32})));
                    prDrawListCornerRect(list, prCornerRectRound(PrRect{-20, -14, 20, 14}, 6),
                        {.color = PrColor{0.2f, 0.9f, 0.3f, 1}});
                    prDrawListPopTransform(list);
                    break;
                case 3:
                    prDrawListRect(list, PrRect{10, 10, 50, 50}, {.brush = &brush});
                    break;
                default:
                    prDrawListEllipse(list, PrVec2{30, 34}, PrVec2{22, 13}, 0.4f, {.color = PrColor{0.8f, 0.2f, 0.9f, 1}});
                    break;
            }
            // A rectangle off the target that multiplies needs a layer, and draws nothing there.
            PrDrawPaint multiply{.color = PrColor{1, 0, 0, 1}, .blendMode = PrDrawBlendMode_Multiply};
            if (layered)
                prDrawListRect(list, PrRect{-9, -9, -8, -8}, multiply);
            prDrawListPopGroup(list);
            if (surround >= 2)
                prDrawListPopClip(list);
            if (surround == 1)
                prDrawListPopGroup(list);
            return list;
        };
        for (uint32_t surround = 0; surround < 4; ++surround) {
            for (uint32_t which = 0; which < 5; ++which) {
                CAPTURE(surround);
                CAPTURE(which);
                PrDrawList* direct = record(which, surround, false);
                PrDrawList* layered = record(which, surround, true);
                // A device that cannot read its target draws the layered list, which multiplies, into a layer of its
                // own, whose cause is a snapshot. The groups' layers are the rest.
                auto groupLayers = [&]() {
                    PrDrawStats s = device.stats();
                    return s.layers - s.layerCauses[PrDrawLayerCause_Snapshot].count;
                };
                Array<uint8_t> drawn = device.render(direct);
                uint32_t layers = groupLayers();
                Array<uint8_t> expected = device.render(layered);
                // In a knockout group, and under the clip for the isolated group, the group draws into a layer anyway.
                bool forced = surround == 1 || (surround == 2 && which == 0);
                CHECK(layers + (forced ? 0 : 1) == groupLayers());
                // Each draw lies within a level of the exact result, and the layer holds 8 bits, which round once more
                // than a direct draw, so the two may round to either side of it.
                CHECK(maxChannelDifference(drawn, expected) <= 2);
                prDrawListRelease(direct);
                prDrawListRelease(layered);
            }
        }
        prTextureSourceRelease(image);
    });
}

TEST_CASE("the fragment renderer clips to rounded rectangles without a layer, as paths or not, and to other paths with one") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 64);
        PrDrawList* list = prDrawListCreate();
        prDrawListPushClipRect(list, PrRect{2, 2, 40.5f, 40}, PrDrawEdges_Antialiased);
        prDrawListPushClipCornerRect(list, prCornerRectRound(PrRect{4, 4, 30, 30}, 6), PrDrawEdges_Antialiased);
        prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = PrColor{0, 0, 0, 1}});
        prDrawListPopClip(list);
        prDrawListPopClip(list);
        device.render(list);
        CHECK(device.stats().layers == 0);
        prDrawListClear(list);
        PrPath* triangle = prPathCreate();
        prPathMoveTo(triangle, PrVec2{4, 4});
        prPathLineTo(triangle, PrVec2{30, 4});
        prPathLineTo(triangle, PrVec2{4, 30});
        prPathClose(triangle);
        prDrawListPushClipPath(list, triangle, PrPathFillRule_NonZero, PrDrawEdges_Antialiased);
        prDrawListRect(list, PrRect{0, 0, 64, 64}, {.color = PrColor{0, 0, 0, 1}});
        prDrawListPopClip(list);
        prPathDestroy(triangle);
        device.render(list);
        CHECK(device.stats().layers == 1);
        // A path that outlines a turned ellipse is drawn by its coverage, and one that outlines an ellipse, under a
        // turn, is clipped to without a layer, as the cpu backend clips to its path.
        prDrawListClear(list);
        PrPath* ellipse = prPathCreate();
        prPathAddEllipse(ellipse, PrVec2{0, 0}, PrVec2{20, 12}, 0.5f);
        prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{32, 32}));
        prDrawListPushClipPath(list, ellipse, PrPathFillRule_NonZero, PrDrawEdges_Antialiased);
        prDrawListRect(list, PrRect{-32, -32, 32, 32}, {.color = PrColor{0, 0, 0, 1}});
        prDrawListPopClip(list);
        prDrawListPopTransform(list);
        device.render(list);
        CHECK(device.stats().layerCauses[PrDrawLayerCause_ClipMask].count == 1);
        prDrawListClear(list);
        prPathClear(ellipse);
        prPathAddEllipse(ellipse, PrVec2{0, 0}, PrVec2{20, 12}, 0);
        prDrawListPushTransformAffine2(list, prAffine2Concat(prAffine2Rotate(0.5f), prAffine2Translate(PrVec2{32, 32})));
        prDrawListPushClipPath(list, ellipse, PrPathFillRule_NonZero, PrDrawEdges_Antialiased);
        prDrawListRect(list, PrRect{-32, -32, 32, 32}, {.color = PrColor{0, 0, 0, 1}});
        prDrawListPopClip(list);
        prDrawListPopTransform(list);
        Array<uint8_t> drawn = device.render(list);
        CHECK(device.stats().layers == 0);
        Array<uint8_t> expected = cpuRender(list, 64, 64);
        CHECK(inked(drawn) == doctest::Approx(inked(expected)).epsilon(0.005));
        CHECK(fractionDiffering(drawn, expected, 24) <= 0.01);
        prPathDestroy(ellipse);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer paints a gradient's hard stops as the cpu backend does") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 96, 32);
        PrDrawList* list = prDrawListCreate();
        PrDrawColorStop hard[4] = {
            {.offset = 0, .color = PrColor{0, 1, 0, 1}},
            {.offset = 0.25f, .color = PrColor{0, 1, 0, 1}},
            {.offset = 0.25f, .color = PrColor{1, 1, 0, 1}},
            {.offset = 1, .color = PrColor{1, 0, 1, 1}},
        };
        PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{96, 0}, hard, 4);
        prDrawListRect(list, PrRect{0, 0, 96, 32}, {.brush = &brush});
        Array<uint8_t> drawn = device.render(list);
        CHECK(fractionDiffering(drawn, cpuRender(list, 96, 32), 6) <= 0.01);
        prDrawListRelease(list);
    });
}

TEST_CASE("the fragment renderer uploads the coverage of glyphs and small paths once, and draws the host's textures") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        Device device(gpuDevice, 64, 64);
        const PrFont* font = load("NotoSans[wdth,wght].ttf");
        uint8_t texels[4] = {255, 0, 0, 255};
        const PrTextureSource* image = prTextureSourceCreateCopy(PrPixelView{texels, 4, {1, 1}}, PrPixelFormat_Rgba8,
            PrTextureAlpha_Premultiplied);
        PrPath* path = prPathCreate();
        prPathMoveTo(path, PrVec2{4, 4});
        prPathLineTo(path, PrVec2{20, 12});
        prPathLineTo(path, PrVec2{4, 20});
        PrDrawList* list = prDrawListCreate();
        PrDrawBrush brush = prDrawBrushImage(imageIn(device.textures, image, PrRect{0, 0, 1, 1}), PrRect{0, 0, 16, 16},
            PrDrawSampling_Nearest);
        prDrawListRect(list, PrRect{0, 0, 16, 16}, {.brush = &brush});
        PrFontGlyph glyphs[2] = {{prFontCodePointGlyph(font, 'H'), {20, 30}}, {prFontCodePointGlyph(font, 'i'), {40, 30}}};
        PrFontGlyphRun run{};
        run.font = font;
        run.size = 24;
        run.glyphs = glyphs;
        run.glyphCount = 2;
        prDrawListGlyphs(list, &run, PrVec2{}, {.color = PrColor{0, 0, 0, 1}});
        prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{30, 36}));
        prDrawListPath(list, path, PrPathFillRule_NonZero, {.color = PrColor{1, 0, 0, 1}});
        prDrawListPopTransform(list);
        device.render(list);
        PrDrawStats first = device.stats();
        CHECK(first.pathFills == 1);
        // The next frame finds the texels and the coverage that the first uploaded.
        device.render(list);
        PrDrawStats second = device.stats();
        CHECK(second.pathFills == 0);
        CHECK(second.uploadBytes < first.uploadBytes);
        CHECK(second.primitives == first.primitives);
        prPathDestroy(path);
        prDrawListRelease(list);
        prTextureSourceRelease(image);
        prFontRelease(font);
    });
}

TEST_CASE("an image in a block format that the device samples is drawn from its blocks, in the format's plain form") {
    PrGpuDevice* gpuDevice = testGpuDevice();
    REQUIRE(gpuDevice != nullptr);
    PrTextureSourceDesc desc{
        .texture = prTextureDesc2d(PrGpuFormat_Bc1Srgb, PrUVec2{8, 8}, PrTextureAlpha_Straight),
        .read = [](void* PR_NULLABLE, PrTextureRead* read) {
            const PrTextureDesc* texture = prTextureSourceDesc(prTextureReadSource(read));
            prMemZero(prTextureReadStorage(read), prTextureReadSize(texture, prTextureReadInfo(read)));
            prTextureReadComplete(read, PrStatus_Ok);
        },
    };
    const PrTextureSource* image = prTextureSourceCreate(&desc);
    PrTextureCache* textures = harnessTextureCacheCreate(gpuDevice);
    const PrTexture* texture = nullptr;
    PrTextureCacheState state = prTextureCacheRealize(textures, image, prTextureCacheAskEncoded(0), &texture);
    if (prGpuDeviceSupportsFormat(gpuDevice, PrGpuFormat_Bc1, PrGpuTextureUsageFlag_Sampled)) {
        REQUIRE(state == PrTextureCacheState_Ready);
        PrTextureView view{};
        prTextureView(texture, &view);
        CHECK(prGpuTextureDesc(gpuDevice, view.texture).format == PrGpuFormat_Bc1);
        CHECK(view.alpha == PrTextureAlpha_Straight);
        Device device(gpuDevice, 16, 16);
        PrDrawList* list = prDrawListCreate();
        PrDrawBrush brush = prDrawBrushImage(prDrawSourceTexture(texture, PrRect{0, 0, 8, 8}, 0), PrRect{0, 0, 16, 16},
            PrDrawSampling_Linear);
        prDrawListRect(list, PrRect{0, 0, 16, 16}, {.brush = &brush});
        // Zeroed BC1 blocks decode to opaque black.
        Array<uint8_t> drawn = device.render(list);
        CHECK(drawn[(8 * 16 + 8) * 4 + 3] == 255);
        CHECK(drawn[(8 * 16 + 8) * 4] == 0);
        prDrawListRelease(list);
    } else {
        // If the device does not sample the blocks and nothing decodes them, the image does not realize.
        CHECK(state == PrTextureCacheState_Failed);
    }
    prTextureRelease(texture);
    prTextureCacheDestroy(textures);
    prTextureSourceRelease(image);
}

TEST_CASE("a frame draws more distinct images than one draw can bind, from the page that the cache packs them into") {
    onEachTier([&](PrGpuDevice* gpuDevice) {
        // More distinct images than the slots that a draw binds. Each image is a color of its own, drawn over one cell.
        const uint32_t slots = prGpuDeviceInfo(gpuDevice).maxTextureSlots;
        const uint32_t count = (slots != 0 ? slots : 16) * 2 + 3;
        Array<const PrTextureSource*> images;
        for (uint32_t i = 0; i < count; ++i) {
            uint8_t texels[6 * 5 * 4];
            for (uint32_t t = 0; t < 30; ++t) {
                texels[t * 4] = uint8_t(i * 7);
                texels[t * 4 + 1] = uint8_t(255 - i * 5);
                texels[t * 4 + 2] = uint8_t(t * 8);
                texels[t * 4 + 3] = 255;
            }
            images.push(prTextureSourceCreateCopy(PrPixelView{texels, 24, {6, 5}}, PrPixelFormat_Rgba8,
                PrTextureAlpha_Premultiplied));
        }
        const PrTextureCachePack packs[] =
            {PrTextureCachePack_Auto, PrTextureCachePack_Always, PrTextureCachePack_Never};
        for (PrTextureCachePack pack : packs) {
            CAPTURE(int(pack));
            Device device(gpuDevice, 128, 128);
            PrTextureCacheDesc desc = prTextureCacheDescDefault(gpuDevice);
            desc.pack = pack;
            PrTextureCache* textures = prTextureCacheCreate(&desc);
            auto record = [&](PrTextureCache* in) {
                PrDrawList* list = prDrawListCreate();
                for (uint32_t i = 0; i < count; ++i) {
                    PrRect cell{float(i % 12) * 10, float(i / 12) * 10, float(i % 12) * 10 + 10, float(i / 12) * 10 + 10};
                    PrDrawBrush brush = prDrawBrushImage(imageIn(in, images[i], PrRect{0, 0, 6, 5}), cell,
                        PrDrawSampling_Linear);
                    prDrawListRect(list, cell, {.brush = &brush});
                }
                return list;
            };
            PrDrawList* list = record(textures);
            PrDrawList* cpuList = record(harnessMemoryTextures());
            Array<uint8_t> drawn = device.render(list);
            Array<uint8_t> expected = cpuRender(cpuList, 128, 128);
            CHECK(fractionDiffering(drawn, expected, 2) <= 0.002);
            // A device of slots packs small images by default, so that a page's draws bind one texture for them all. A
            // device with bindless reaches each texture by handle, and packs only when asked to.
            bool bindless = (prGpuDeviceInfo(gpuDevice).features & PrGpuFeatureFlag_Bindless) != 0;
            bool packed = pack == PrTextureCachePack_Always || (pack == PrTextureCachePack_Auto && !bindless);
            PrTextureCacheInfo info = prTextureCacheInfo(textures);
            CHECK(info.slots == (packed ? count : 0));
            CHECK(info.textures == (packed ? 0 : count));
            CHECK(info.pages == (packed ? 1u : 0u));
            if (packed)
                CHECK(device.stats().draws < count);
            prDrawListRelease(cpuList);
            prDrawListRelease(list);
            prDrawFrameDestroy(device.frame);
            device.frame = nullptr;
            prTextureCacheDestroy(textures);
        }
        for (const PrTextureSource* image : images)
            prTextureSourceRelease(image);
    });
}

TEST_SUITE_END();
