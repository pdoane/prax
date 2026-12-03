// Models in a renderer: what a frame draws while a model loads and once it has, as its placements move, and after its
// device is lost.

#include "pr/alloc.h"
#include "pr/blob.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/memory.h"
#include "pr/model.h"
#include "pr/model_gltf.h"
#include "pr/model_source_backend.h"
#include "pr/render.h"
#include "pr/render_forward.h"
#include "pr/render_gbuffer.h"
#include "pr/render_scene.h"
#include "pr/render_visbuffer.h"
#include "pr/task.h"
#include "pr/thread.h"

#include "tools/harness/blob_fixture.h"
#include "tools/harness/harness_gpu.h"
#include "tools/harness/model_fixture.h"
#include "tools/suite/render/tests/render_check.h"

#include "tools/harness/test.h"

using namespace harness;
using namespace pr;

namespace {

constexpr PrVec3 kRed{1, 0, 0};
constexpr PrVec3 kWhite{1, 1, 1};
constexpr PrVec3 kSky{0.5f, 0.5f, 0.5f};

// The members of an asset whose quad shows the image "color.png" unlit, through a sampler that does not filter.
String texturedQuad() {
    return modelQuad(
        R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0}},"extensions":{"KHR_materials_unlit":{}}})",
        R"("nodes":[{"mesh":0}],"images":[{"uri":"color.png"}],"samplers":[{"magFilter":9728,"minFilter":9728}],)"
        R"("textures":[{"source":0,"sampler":0}],)");
}

// The members of an asset whose red quad has a skin of one joint, which moves every vertex. The joint's inverse bind
// matrix moves the quad one aside along x, so that at rest it covers the right half of the front view, and an animation
// moves the joint from the origin to (4, 0, 0). The quad's own node is moved out of the view, which a skinned mesh
// ignores.
String skinnedQuad() {
    String members = R"("extensionsUsed":["KHR_materials_unlit"],"scene":0,"scenes":[{"nodes":[0,1]}],)";
    members.append(R"("nodes":[{"mesh":0,"skin":0,"translation":[0,7,0]},{}],"meshes":[{"primitives":[{)");
    members.append(R"("attributes":{"POSITION":0,"NORMAL":5,"JOINTS_0":13,"WEIGHTS_0":11},"indices":1,"material":0}]}],)");
    members.append(R"("skins":[{"joints":[1],"inverseBindMatrices":16}],)");
    members.append(R"("animations":[{"samplers":[{"input":3,"output":4}],)");
    members.append(R"("channels":[{"sampler":0,"target":{"node":1,"path":"translation"}}]}],"materials":[)");
    return members.append(kModelUnlitRed).append("]");
}

// The members of an asset whose red quad, at half its size, has a morph target that adds each vertex's own position to
// it. An animation takes the target's weight from 0 to 1, which doubles the quad until it fills the front view.
String morphedQuad() {
    String members = R"("extensionsUsed":["KHR_materials_unlit"],"scene":0,"scenes":[{"nodes":[0]}],)";
    members.append(R"("nodes":[{"mesh":0,"scale":[0.5,0.5,1]}],"meshes":[{"primitives":[{)");
    members.append(R"("attributes":{"POSITION":0,"NORMAL":5},"indices":1,"material":0,"targets":[{"POSITION":10}]}]}],)");
    members.append(R"("animations":[{"samplers":[{"input":3,"output":3}],)");
    members.append(R"("channels":[{"sampler":0,"target":{"node":0,"path":"weights"}}]}],"materials":[)");
    return members.append(kModelUnlitRed).append("]");
}

// The members of an asset whose quad shows the texture of the image `uri` unlit, as `texturedQuad` does, with the
// texture's source in KHR_texture_basisu where the image is KTX 2.0.
String texturedQuadOf(PrStringView uri, bool basisu) {
    String more = R"("nodes":[{"mesh":0}],"samplers":[{"magFilter":9728,"minFilter":9728}],"images":[{"uri":")";
    more.append(uri).append(R"("}],)");
    more.append(basisu ? R"("textures":[{"sampler":0,"extensions":{"KHR_texture_basisu":{"source":0}}}],)" :
        R"("textures":[{"source":0,"sampler":0}],)");
    return modelQuad(
        R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0}},"extensions":{"KHR_materials_unlit":{}}})", more);
}

// The members of an asset whose quad has the normal texture of the image `uri`, lit by a directional light that shines
// at its face, so that a normal tilted away from the light darkens it.
String normalQuadOf(PrStringView uri) {
    String members = R"("extensionsUsed":["KHR_lights_punctual"],"scene":0,"scenes":[{"nodes":[0,1]}],)";
    members.append(R"("extensions":{"KHR_lights_punctual":{"lights":[{"type":"directional","intensity":3}]}},)");
    members.append(R"("nodes":[{"mesh":0},{"extensions":{"KHR_lights_punctual":{"light":0}},"translation":[0,0,2]}],)");
    members.append(R"("samplers":[{"magFilter":9728,"minFilter":9728}],"images":[{"uri":")").append(uri);
    members.append(R"("}],"textures":[{"source":0,"sampler":0}],)");
    members.append(R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":5,"TEXCOORD_0":2,"TANGENT":6},)");
    members.append(R"("indices":1,"material":0}]}],"materials":[{"normalTexture":{"index":0}}])");
    return members;
}

// Draws the asset of `members`, whose files are `files`, until its images have loaded, and returns the front view.
Image drawAsset(Fixture& f, const ModelCodecs& codecs, const Array<ModelFile>& files, PrStringView members,
        PrModelResourceInfo* PR_NULLABLE imageInfo = nullptr) {
    ModelAsset asset;
    for (const ModelFile& file : files)
        asset.files.push(ModelFile{file.uri, Array<uint8_t>(file.bytes)});
    PrModelOptions options = prModelOptionsDefault();
    options.textures = codecs.textures;
    PrModel* model = modelOf(asset.read(members), &options);
    prModelPopulate(model, f.render);
    PrRenderScene scene = prRenderSceneCreate(f.render);
    setEnvironment(f, scene, createEvenEnvironment(f, PrVec3{0.5f, 0.5f, 0.5f}));
    PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
    PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
    for (uint32_t i = 0; i < 8 && !prModelIsLoaded(model); ++i)
        prModelUpdate(model);
    CHECK(prModelImageInfo(model, 0).load == PrModelLoad_Ready);
    if (imageInfo != nullptr)
        *imageInfo = prModelImageInfo(model, 0);
    Image image = f.view(frontView(scene));
    prModelPlacementDestroy(placement);
    prModelDestroy(model);
    prRenderSceneDestroy(f.render, scene);
    return image;
}

// Returns true if the colors of two texels are within `tolerance` of each other in each channel.
bool nearTexel(const float* texel, const float* other, float tolerance) {
    return near(texel, PrVec3{other[0], other[1], other[2]}, tolerance);
}

// Creates a scene with an even gray environment in a fixture's renderer.
PrRenderScene createScene(Fixture& f) {
    PrRenderScene scene = prRenderSceneCreate(f.render);
    setEnvironment(f, scene, createEvenEnvironment(f, kSky));
    return scene;
}

// Returns the color at the center of the front view of a scene.
const float* center(Fixture& f, PrRenderScene scene, Image* image) {
    *image = f.view(frontView(scene));
    return image->at(kCenter, kCenter);
}

// A byte provider of bytes in memory that completes its reads later, when the test polls it, as a provider over a
// network or a page's event loop does, and that counts its reads.
struct LateBytes {
    Array<uint8_t> bytes;
    Array<PrBlobRead*> pending;
    uint32_t reads = 0;
    PrBlobSource* source = nullptr;

    explicit LateBytes(PrByteView given) {
        bytes.append(given);
        PrBlobSourceDesc desc{.start = start, .context = this, .size = given.size};
        source = prBlobSourceCreate(&desc);
    }
    LateBytes(const LateBytes&) = delete;
    LateBytes& operator=(const LateBytes&) = delete;
    ~LateBytes() { prBlobSourceRelease(source); }

    static void start(void* PR_NULLABLE context, PrBlobRead* read) {
        LateBytes* late = static_cast<LateBytes*>(context);
        ++late->reads;
        late->pending.push(read);
    }

    // Completes the reads that were started before the call, with the ranges of the bytes that they ask for. Returns
    // the number that it completed.
    uint32_t poll() {
        Array<PrBlobRead*> started = move(pending);
        for (PrBlobRead* read : started) {
            PrBlob* whole = prBlobCopy(PrByteView{bytes.begin(), bytes.count()});
            PrBlobRange range = prBlobReadRange(read);
            PrBlob* part = prBlobSlice(whole, range.offset, range.size);
            prBlobRelease(whole);
            prBlobReadComplete(read, PrStatus_Ok, part, 0);
        }
        return started.count();
    }
};

// A model source that is a glTF document's, but whose images' bytes arrive late: each opens as a provider of
// `LateBytes`, so a texture's format is known only once its bytes arrive.
struct LateImageSource : PrModelSource {
    PrModelSource* inner;
    LateBytes* image;

    static void destroy(PrModelSource* source) {
        LateImageSource* late = static_cast<LateImageSource*>(source);
        prModelSourceDestroy(late->inner);
        prMemoryFree(late);
    }
    static const PrModelSourceInfo* info(const PrModelSource* source) {
        return prModelSourceInfo(static_cast<const LateImageSource*>(source)->inner);
    }
    static PrStatus meshRead(const PrModelSource* source, PrModelMeshIndex mesh, const PrModelMeshRequest* request,
            PrModelMeshData* out) {
        return prModelSourceMeshRead(static_cast<const LateImageSource*>(source)->inner, mesh, request, out);
    }
    static PrStatus imageOpen(const PrModelSource* source, PrModelImageIndex, uint32_t, PrModelImageData* out) {
        const LateImageSource* late = static_cast<const LateImageSource*>(source);
        prBlobSourceRetain(late->image->source);
        out->bytes = late->image->source;
        return PrStatus_Ok;
    }

    static PrModelSource* create(const PrGltf* gltf, LateBytes* image) {
        LateImageSource* late = allocZeroed<LateImageSource>();
        late->destroyFn = destroy;
        late->infoFn = info;
        late->meshReadFn = meshRead;
        late->imageOpenFn = imageOpen;
        late->inner = prModelGltfSourceCreate(gltf, nullptr);
        late->image = image;
        return late;
    }
};

} // namespace

TEST_SUITE_BEGIN("model" * doctest::skip(!gpuTests()));

TEST_CASE("a wall with color, metallic-roughness and normal images never draws as metal while they arrive") {
    ModelCodecs codecs;
    onEachDevice([&codecs](Fixture& f) {
        // A light wall that is a rough dielectric, as its images say: its material's factors alone, which are glTF's
        // defaults, say a rough metal. Under one light, away from its mirror direction, the metal is much the darker.
        const uint8_t color[4] = {230, 230, 230, 255};
        const uint8_t gloss[4] = {0, 255, 0, 255};
        const uint8_t flat[4] = {128, 128, 255, 255};
        const PrStringView names[3] = {"color.png", "gloss.png", "flat.png"};
        const uint8_t* texels[3] = {color, gloss, flat};
        // The model loads its images in their order in the document, so each order of the three is a document.
        const uint32_t orders[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
        for (const uint32_t* order : orders) {
            CAPTURE(order[0]);
            CAPTURE(order[1]);
            CAPTURE(order[2]);
            ModelAsset asset;
            String images = R"("images":[)";
            const PrStringView kDigits[3] = {"0", "1", "2"};
            // Where each of the three images is among the document's.
            uint32_t at[3] = {};
            for (uint32_t i = 0; i < 3; ++i) {
                asset.files.push(ModelFile{names[order[i]], codecs.png({1, 1}, texels[order[i]])});
                images.append(i == 0 ? "" : ",").append(R"({"uri":")").append(names[order[i]]).append(R"("})");
                at[order[i]] = i;
            }
            images.append(R"(],"textures":[{"source":0},{"source":1},{"source":2}],"nodes":[{"mesh":0}],)");
            String material = R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":)";
            material.append(kDigits[at[0]]).append(R"(},"metallicRoughnessTexture":{"index":)");
            material.append(kDigits[at[1]]).append(R"(}},"normalTexture":{"index":)");
            material.append(kDigits[at[2]]).append("}}");
            PrModelOptions options = prModelOptionsDefault();
            options.textures = codecs.textures;
            PrModel* model = modelOf(asset.read(modelQuad(material, images)), &options);
            prModelPopulate(model, f.render);
            PrRenderScene scene = prRenderSceneCreate(f.render);
            PrRenderLightDesc sun = prRenderLightDescDefault();
            sun.direction = {-0.6f, -0.3f, -0.74f};
            sun.intensity = 3;
            PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
            prRenderLightAdd(update, &sun);
            prRenderUpdateCommit(update);
            PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
            prModelPlacementCreate(model, &desc);

            // The wall's brightness after the mesh has arrived, and after each image.
            Array<float> steps;
            Image image;
            prModelUpdate(model);
            REQUIRE(prModelMeshInfo(model, 0).load == PrModelLoad_Ready);
            steps.push(center(f, scene, &image)[1]);
            while (!prModelIsLoaded(model)) {
                prModelUpdate(model);
                steps.push(center(f, scene, &image)[1]);
            }
            REQUIRE(steps.count() == 4);
            CHECK(prModelProgress(model).imagesReady == 3);
            // The whole wall is the dielectric, which is bright. No step before it is darker, as a metal would be: an
            // image that has not arrived leaves a rough dielectric with a flat normal, and a white base color. The flat
            // normal of an image of 8 bits leans by a 255th, which the stand-in's does not.
            float whole = steps[3];
            CHECK(whole > 0.4f);
            for (uint32_t step = 0; step < 3; ++step) {
                CAPTURE(step);
                CHECK(steps[step] >= whole - 0.005f);
            }
            // The metal that the factors alone describe, which the wall never was, is less than half as bright.
            PrRenderKhronosPbrMaterial metal = prRenderKhronosPbrMaterialDefault();
            prRenderMaterialSetKhronosPbr(f.render, prModelMaterial(model, 0), &metal);
            CHECK(center(f, scene, &image)[1] < whole * 0.5f);
            prModelDestroy(model);
        }
    });
}

TEST_CASE("a pool loads a model on its threads while frames render") {
    if (!prThreadSupported())
        return;
    ModelCodecs codecs;
    PrTaskPool* pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 2);
    REQUIRE(pool != nullptr);
    onEachDevice([&codecs, pool](Fixture& f) {
        ModelAsset asset;
        const uint8_t red[4] = {255, 0, 0, 255};
        asset.files.push(ModelFile{"color.png", codecs.png({1, 1}, red)});
        PrModelOptions options = prModelOptionsDefault();
        options.textures = codecs.textures;
        options.pool = pool;
        PrModel* model = modelOf(asset.read(texturedQuad()), &options);
        prModelPopulate(model, f.render);
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        // Frames render while the jobs run, and each shows the sky, the bare quad or the textured quad.
        Image image;
        while (!prModelIsLoaded(model)) {
            prModelUpdate(model);
            const float* shown = center(f, scene, &image);
            CHECK((near(shown, kSky, 0) || near(shown, kWhite, 1e-3f) || near(shown, kRed, 1e-3f)));
        }
        prModelWait(model);
        CHECK(near(center(f, scene, &image), kRed, 1e-3f));

        // Populating again while jobs may be running waits for them, and loads the model again.
        prModelPopulate(model, f.render);
        prModelPopulate(model, f.render);
        prModelPlacementSetScene(placement, scene);
        prModelWait(model);
        CHECK(prModelIsLoaded(model));
        CHECK(near(center(f, scene, &image), kRed, 1e-3f));
        prModelDestroy(model);
    });
    prTaskPoolDestroy(pool);
}

TEST_CASE("a skinned model is drawn where its joints put it, as an animation moves them") {
    onEachDevice([](Fixture& f) {
        ModelAsset asset;
        PrModel* model = modelOf(asset.read(skinnedQuad()), nullptr);
        prModelPopulate(model, f.render);
        prModelWait(model);
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        constexpr uint32_t kLeft = 4;
        constexpr uint32_t kRight = kExtent.x - 5;

        // At rest the joint is at the origin, and its inverse bind matrix puts the quad over the right half of the
        // view.
        Image image = f.view(frontView(scene));
        CHECK(near(image.at(kLeft, kCenter), kSky, 0));
        CHECK(near(image.at(kRight, kCenter), kRed, 0));
        CHECK(near(image.at(kCenter + 2, 2), kRed, 0));

        // The animation moves the joint, and the quad with it: half a unit to the right, and then out of the view.
        prModelPlacementSetAnimation(placement, 0, PrModelLoop_Once);
        prModelPlacementSetTime(placement, 0.125f);
        prModelUpdate(model);
        image = f.view(frontView(scene));
        CHECK(near(image.at(kCenter + 2, kCenter), kSky, 0));
        CHECK(near(image.at(kRight, kCenter), kRed, 0));
        prModelPlacementSetTime(placement, 1);
        prModelUpdate(model);
        image = f.view(frontView(scene));
        CHECK(near(image.at(kRight, kCenter), kSky, 0));

        // The placement's root moves a skinned mesh as it moves any other.
        PrMatrix4 root = prMatrix4Translate({-5, 0, 0});
        prModelPlacementSetRoot(placement, &root);
        prModelUpdate(model);
        image = f.view(frontView(scene));
        CHECK(near(image.at(kLeft, kCenter), kRed, 0));
        CHECK(near(image.at(kRight, kCenter), kRed, 0));

        // A second placement has a pose of its own.
        PrModelPlacement* second = prModelPlacementCreate(model, &desc);
        prModelPlacementSetRoot(placement, &desc.root);
        prModelUpdate(model);
        image = f.view(frontView(scene));
        CHECK(near(image.at(kLeft, kCenter), kSky, 0));
        CHECK(near(image.at(kRight, kCenter), kRed, 0));
        prModelPlacementDestroy(second);
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
    });
}

TEST_CASE("a model's morph targets are drawn at the weights that an animation gives them") {
    onEachDevice([](Fixture& f) {
        ModelAsset asset;
        PrModel* model = modelOf(asset.read(morphedQuad()), nullptr);
        prModelPopulate(model, f.render);
        prModelWait(model);
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        // The pixels whose centers are 0.85 and 0.73 to the left of the view's center.
        constexpr uint32_t kOuter = 2;
        constexpr uint32_t kInner = 4;

        // Without a weight the quad reaches one half from the center.
        Image image = f.view(frontView(scene));
        CHECK(near(image.at(kCenter, kCenter), kRed, 0));
        CHECK(near(image.at(kInner, kCenter), kSky, 0));

        // At a weight of one half it reaches three quarters, and at a weight of one it fills the view.
        prModelPlacementSetAnimation(placement, 0, PrModelLoop_Once);
        prModelPlacementSetTime(placement, 0.5f);
        prModelUpdate(model);
        image = f.view(frontView(scene));
        CHECK(near(image.at(kInner, kCenter), kRed, 0));
        CHECK(near(image.at(kOuter, kCenter), kSky, 0));
        prModelPlacementSetTime(placement, 1);
        prModelUpdate(model);
        image = f.view(frontView(scene));
        CHECK(near(image.at(kOuter, kCenter), kRed, 0));
        CHECK(near(image.at(0, 0), kRed, 0));

        // Back at rest, the quad is as it was.
        prModelPlacementSetAnimation(placement, kPrModelAnimationNone, PrModelLoop_Once);
        prModelUpdate(model);
        image = f.view(frontView(scene));
        CHECK(near(image.at(kInner, kCenter), kSky, 0));
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
    });
}

TEST_CASE("a model's emission is in the unit that its options give, which it changes in its renderer") {
    onEachDevice([](Fixture& f) {
        // A black quad that emits 0.5, 0.25 and 0.125, in a view exposed by a hundredth.
        ModelAsset asset;
        String members = modelQuad(
            R"({"pbrMetallicRoughness":{"baseColorFactor":[0,0,0,1],"metallicFactor":0},"emissiveFactor":[0.5,0.25,0.125]})",
            R"("nodes":[{"mesh":0}],)");
        PrModel* model = modelOf(asset.read(members), nullptr);
        CHECK(prModelEmission(model) == PrRenderEmission_Luminance);
        prModelPopulate(model, f.render);
        prModelWait(model);
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        ViewDesc view = frontView(scene);
        view.exposure = 0.01f;
        CHECK(near(f.view(view).at(kCenter, kCenter), {0.005f, 0.0025f, 0.00125f}, 1e-4f));
        prModelSetEmission(model, PrRenderEmission_Display);
        CHECK(prModelEmission(model) == PrRenderEmission_Display);
        CHECK(near(f.view(view).at(kCenter, kCenter), {0.5f, 0.25f, 0.125f}, 2e-3f));
        // A model created in the view's unit draws so from the first.
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
        PrModelOptions options = prModelOptionsDefault();
        options.emission = PrRenderEmission_Display;
        model = modelOf(asset.read(members), &options);
        prModelPopulate(model, f.render);
        prModelWait(model);
        placement = prModelPlacementCreate(model, &desc);
        CHECK(near(f.view(view).at(kCenter, kCenter), {0.5f, 0.25f, 0.125f}, 2e-3f));
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a model draws the same pixels on a device with the slots alone as on one with handles") {
    ModelCodecs codecs;
    Array<Image> images;
    Array<TestDevice> devices;
    for (const TestDevice& device : testDevices()) {
        GpuFixture f(device);
        // A lit quad with a checker of four texels, under a light that shines at it from one side.
        ModelAsset asset;
        const uint8_t checker[16] = {255, 255, 255, 255, 40, 40, 200, 255, 200, 40, 40, 255, 255, 255, 255, 255};
        asset.files.push(ModelFile{"color.png", codecs.png({2, 2}, checker)});
        String members = modelQuad(
            R"({"pbrMetallicRoughness":{"metallicFactor":0,"roughnessFactor":0.5,"baseColorTexture":{"index":0}}})",
            R"("nodes":[{"mesh":0}],"images":[{"uri":"color.png"}],"textures":[{"source":0}],)");
        PrModelOptions options = prModelOptionsDefault();
        options.textures = codecs.textures;
        PrModel* model = modelOf(asset.read(members), &options);
        prModelPopulate(model, f.render);
        prModelWait(model);
        PrRenderScene scene = createScene(f);
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        PrRenderLightDesc light = prRenderLightDescDefault();
        light.direction = {-0.5f, -0.3f, -1};
        light.intensity = 3;
        prRenderLightAdd(update, &light);
        prRenderUpdateCommit(update);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        prModelPlacementCreate(model, &desc);
        images.push(f.view(frontView(scene)));
        devices.push(device);
        // The quad is lit, and its texels show.
        const float* lit = images.last().at(kCenter / 2, kCenter / 2);
        CHECK(lit[0] > 0.1f);
        const float* blue = images.last().at(kCenter + kCenter / 2, kCenter / 2);
        CHECK(blue[2] > blue[0] * 2);
        prModelDestroy(model);
    }
    for (uint32_t i = 1; i < images.count(); ++i) {
        if (devices[i].backend != devices[i - 1].backend)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), devices[i].backend);
        CAPTURE(backend);
        Difference difference = compare(images[i - 1], images[i], 0);
        CHECK(difference.over == 0);
    }
}

// The last case of the binary's last file, in the order in which the cases run.

TEST_CASE("a texture of UASTC is transcoded to blocks that draw as its pixels do, whatever transfer its file states") {
    ModelCodecs codecs;
    // Texels of 8 to a side in four blocks of one color each, red, green, blue and white, and a second level of gray.
    const uint8_t kColors[4][4] = {{220, 30, 30, 255}, {30, 200, 40, 255}, {40, 50, 210, 255}, {240, 240, 240, 255}};
    uint8_t blocks[5 * 16];
    for (uint32_t i = 0; i < 4; ++i)
        modelUastcSolid(kColors[i], blocks + i * 16);
    const uint8_t kGray[4] = {128, 128, 128, 255};
    modelUastcSolid(kGray, blocks + 4 * 16);
    uint8_t pixels[8 * 8 * 4];
    for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t x = 0; x < 8; ++x)
            prMemCopy(pixels + (y * 8 + x) * 4, kColors[y / 4 * 2 + x / 4], 4);
    }
    const uint32_t sizes[2] = {64, 16};
    Array<ModelFile> ktx;
    ktx.push(ModelFile{"color.ktx2", modelKtx(0, PrUVec2{8, 8}, 2, blocks, sizes, true)});
    Array<ModelFile> png;
    png.push(ModelFile{"color.png", codecs.png({8, 8}, pixels)});
    Array<ModelFile> linear;
    linear.push(ModelFile{"color.ktx2", modelKtx(0, PrUVec2{8, 8}, 2, blocks, sizes, false)});
    onEachDevice([&](Fixture& f) {
        PrModelResourceInfo info{};
        Image transcoded = drawAsset(f, codecs, ktx, texturedQuadOf("color.ktx2", true), &info);
        Image decoded = drawAsset(f, codecs, png, texturedQuadOf("color.png", false));
        // The file states sRGB values, its source is of the Srgb form, and the material samples it as sRGB.
        CHECK_FALSE(info.colorMismatch);
        const uint32_t kQuarters[2] = {kCenter / 2, kCenter + kCenter / 2};
        for (uint32_t y : kQuarters) {
            for (uint32_t x : kQuarters)
                CHECK(nearTexel(transcoded.at(x, y), decoded.at(x, y), 2e-3f));
        }
        // A file that states linear values is of the plain form, which a material samples as sRGB through the Srgb
        // form.
        Image relabeled = drawAsset(f, codecs, linear, texturedQuadOf("color.ktx2", true), &info);
        CHECK_FALSE(info.colorMismatch);
        CHECK(nearTexel(relabeled.at(kQuarters[0], kQuarters[0]), transcoded.at(kQuarters[0], kQuarters[0]), 2e-3f));
    });
}

TEST_CASE("a texture of one value in BC4 or EAC R11 draws as the gray of its pixels, on a device of either kind") {
    ModelCodecs codecs;
    // Texels of 8 to a side of one value, a normal tilted from the light where it reads as gray and further where it
    // reads in red alone, and a second level of the same.
    const uint8_t kValue = 200;
    const uint8_t bc4[8] = {kValue, kValue, 0, 0, 0, 0, 0, 0};
    const uint8_t eac[8] = {kValue, 0, 0, 0, 0, 0, 0, 0};
    uint8_t pixels[8 * 8 * 4];
    uint8_t red[8 * 8 * 4];
    for (uint32_t i = 0; i < 64; ++i) {
        const uint8_t gray[4] = {kValue, kValue, kValue, 255};
        const uint8_t alone[4] = {kValue, 0, 0, 255};
        prMemCopy(pixels + i * 4, gray, 4);
        prMemCopy(red + i * 4, alone, 4);
    }
    Array<ModelFile> png;
    png.push(ModelFile{"normal.png", codecs.png({8, 8}, pixels)});
    Array<ModelFile> redPng;
    redPng.push(ModelFile{"normal.png", codecs.png({8, 8}, red)});
    struct Case {
        uint32_t vkFormat;
        const uint8_t* block;
    };
    const Case kCases[] = {{139, bc4}, {153, eac}};
    onEachDevice([&](Fixture& f) {
        Image gray = drawAsset(f, codecs, png, normalQuadOf("normal.png"));
        Image alone = drawAsset(f, codecs, redPng, normalQuadOf("normal.png"));
        // The two normals light the quad differently.
        CHECK_FALSE(nearTexel(gray.at(kCenter, kCenter), alone.at(kCenter, kCenter), 1e-2f));
        for (const Case& c : kCases) {
            CAPTURE(c.vkFormat);
            uint8_t blocks[5 * 8];
            for (uint32_t i = 0; i < 5; ++i)
                prMemCopy(blocks + i * 8, c.block, 8);
            const uint32_t sizes[2] = {32, 8};
            Array<ModelFile> ktx;
            ktx.push(ModelFile{"normal.ktx2", modelKtx(c.vkFormat, PrUVec2{8, 8}, 2, blocks, sizes)});
            Image drawn = drawAsset(f, codecs, ktx, normalQuadOf("normal.ktx2"));
            CHECK(nearTexel(drawn.at(kCenter, kCenter), gray.at(kCenter, kCenter), 1e-2f));
        }
    });
}

TEST_CASE("a material's values set the parameters of its type by their names, an extension's among them") {
    onEachDevice([](Fixture& f) {
        // A black dielectric that emits its factor times KHR_materials_emissive_strength's strength, in the view's
        // unit, which the type's parameters emissive and emissiveStrength hold.
        ModelAsset asset;
        String members = modelQuad(
            R"({"pbrMetallicRoughness":{"baseColorFactor":[0,0,0,1],"metallicFactor":0},)"
            R"("emissiveFactor":[0.25,0.125,0.5],"extensions":{"KHR_materials_emissive_strength":{"emissiveStrength":2}}})",
            R"("nodes":[{"mesh":0}],)");
        PrModelOptions options = prModelOptionsDefault();
        options.emission = PrRenderEmission_Display;
        PrModel* model = modelOf(asset.read(members), &options);
        prModelPopulate(model, f.render);
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        prModelWait(model);
        prModelUpdate(model);
        // The strength alone needs no layer, so the material draws as glTF's core type.
        CHECK(!prModelHasDiagnostic(model, "layers"));
        Image shown;
        CHECK(near(center(f, scene, &shown), PrVec3{0.5f, 0.25f, 1}, 2e-2f));
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_SUITE_END();
