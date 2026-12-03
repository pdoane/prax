// Models in a renderer: what a frame draws while a model loads and once it has, as its placements move, and after its
// device is lost, as the renderer's records say. The pixels that its materials draw are the prax-render suite's.

#include "pr/alloc.h"
#include "pr/blob.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/gpu_memory.h"
#include "pr/memory.h"
#include "pr/model.h"
#include "pr/model_gltf.h"
#include "pr/model_source_backend.h"
#include "pr/render.h"
#include "pr/render_forward.h"
#include "pr/render_frame.h"
#include "pr/render_gbuffer.h"
#include "pr/render_scene.h"
#include "pr/render_visbuffer.h"
#include "pr/task.h"
#include "pr/thread.h"

#include "tools/harness/blob_fixture.h"
#include "tools/harness/model_fixture.h"
#include "tools/harness/render_test.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// The members of an asset whose quad shows the image "color.png" unlit, through a sampler that does not filter.
String texturedQuad() {
    return modelQuad(
        R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0}},"extensions":{"KHR_materials_unlit":{}}})",
        R"("nodes":[{"mesh":0}],"images":[{"uri":"color.png"}],"samplers":[{"magFilter":9728,"minFilter":9728}],)"
        R"("textures":[{"source":0,"sampler":0}],)");
}

// The members of an asset whose red quad an animation moves from the origin to (4, 0, 0), out of the front view.
String animatedQuad() {
    return modelQuad(kModelUnlitRed,
        R"("nodes":[{"mesh":0}],"animations":[{"samplers":[{"input":3,"output":4}],)"
        R"("channels":[{"sampler":0,"target":{"node":0,"path":"translation"}}]}],)");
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

// Creates a scene with an even gray environment in a fixture's renderer.
PrRenderScene createScene(Fixture& f) {
    PrRenderScene scene = prRenderSceneCreate(f.render);
    setEnvironment(f, scene, createEvenEnvironment(f, PrVec3{0.5f, 0.5f, 0.5f}));
    return scene;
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

// The text of an asset of the tests with `members`, as ModelAsset::read reads it.
String assetText(PrStringView members) {
    String text = R"({"asset":{"version":"2.0"},)";
    text.append(kModelAccessors);
    return text.append(",").append(members).append("}");
}

// The parts that a scene draws in a frame that begins now, each instance's in the order of the instances' ids.
Array<PrRenderInstancePart> drawn(Fixture& f, PrRenderScene scene) {
    f.frame();
    Array<PrRenderInstance> instances(prRenderSceneInstances(f.render, scene, nullptr, 0));
    prRenderSceneInstances(f.render, scene, instances.begin(), instances.count());
    Array<PrRenderInstancePart> parts;
    for (PrRenderInstance instance : instances) {
        PrRenderInstancePart part{};
        for (uint32_t i = 0; prRenderSceneInstancePart(f.render, scene, instance, i, &part); ++i)
            parts.push(part);
    }
    return parts;
}

// Returns true if a part's sphere holds `point`.
bool covers(const PrRenderInstancePart& part, PrVec3 point) {
    PrVec3 d = point - part.bounds.center;
    return d.x * d.x + d.y * d.y + d.z * d.z <= part.bounds.radius * part.bounds.radius;
}

// What a scene draws over a point, the origin by default, which is the center of the front view: how many parts cover
// it, and the material of the last of them.
struct Shown {
    uint32_t parts;
    PrRenderMaterial material;
};

Shown shownAt(Fixture& f, PrRenderScene scene, PrVec3 point = {0, 0, 0}) {
    Shown shown{};
    for (const PrRenderInstancePart& part : drawn(f, scene)) {
        if (covers(part, point)) {
            ++shown.parts;
            shown.material = part.material;
        }
    }
    return shown;
}

// The one part that a scene draws, which the test requires.
PrRenderInstancePart onlyPart(Fixture& f, PrRenderScene scene) {
    Array<PrRenderInstancePart> parts = drawn(f, scene);
    REQUIRE(parts.count() == 1);
    return parts[0];
}

// The illuminance that a scene's lights give the origin, in the frame that begins now.
float illuminance(Fixture& f, PrRenderScene scene) {
    f.frame();
    return prRenderSceneIlluminance(f.render, scene, PrVec3{0, 0, 0});
}

// The parameters that a material draws with, as of the frame that began last.
PrByteView parametersOf(const Fixture& f, PrRenderMaterial material) {
    REQUIRE(material.id < prRenderMaterialRecordCount(f.render));
    const PrRenderMaterialRecord& record = prRenderMaterialRecords(f.render)[material.id];
    PrByteView bytes = prRenderMaterialBytes(f.render);
    REQUIRE(record.parameters + record.parameterBytes <= bytes.size);
    return PrByteView{bytes.data + record.parameters, record.parameterBytes};
}

// Returns true if two materials draw with the same parameters.
bool sameParameters(const Fixture& f, PrRenderMaterial a, PrRenderMaterial b) {
    PrByteView x = parametersOf(f, a);
    PrByteView y = parametersOf(f, b);
    return x.size == y.size && prMemEquals(x.data, y.data, x.size);
}

// Loads the asset of `members`, whose files are `files`, until its images have loaded, and returns its first image's
// state.
PrModelResourceInfo loadAsset(Fixture& f, const ModelCodecs& codecs, const Array<ModelFile>& files, PrStringView members) {
    ModelAsset asset;
    for (const ModelFile& file : files)
        asset.files.push(ModelFile{file.uri, Array<uint8_t>(file.bytes)});
    PrModelOptions options = prModelOptionsDefault();
    options.textures = codecs.textures;
    PrModel* model = modelOf(asset.read(members), &options);
    prModelPopulate(model, f.render);
    prModelWait(model);
    PrModelResourceInfo info = prModelImageInfo(model, 0);
    prModelDestroy(model);
    return info;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("model");

TEST_CASE("a model is placed at once, and draws each part when its data arrives") {
    ModelCodecs codecs;
    onEachTier([&codecs](Fixture& f) {
        ModelAsset asset;
        const uint8_t red[4] = {255, 0, 0, 255};
        asset.files.push(ModelFile{"color.png", codecs.png({1, 1}, red)});
        PrModelOptions options = prModelOptionsDefault();
        options.textures = codecs.textures;
        PrModel* model = modelOf(asset.read(texturedQuad()), &options);
        prModelPopulate(model, f.render);
        CHECK(prModelRender(model) == f.render);
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);

        // Nothing has loaded. The instance exists, and the frame draws without it.
        CHECK(shownAt(f, scene).parts == 0);
        CHECK(prRenderSceneInstanceCount(f.render, scene) == 1);
        PrModelProgress progress = prModelProgress(model);
        CHECK(progress.meshCount == 1);
        CHECK(progress.meshesReady == 0);
        CHECK(progress.imageCount == 1);
        CHECK(progress.imagesReady == 0);
        CHECK_FALSE(prModelIsLoaded(model));
        CHECK(prModelMeshInfo(model, 0).load == PrModelLoad_Pending);

        // Without a pool, each update runs one job, and the mesh is first: the quad draws with its material while its
        // image is pending.
        prModelUpdate(model);
        CHECK(prModelMeshInfo(model, 0).load == PrModelLoad_Ready);
        CHECK(prModelImageInfo(model, 0).load == PrModelLoad_Pending);
        CHECK(prModelMaterial(model, 0).id != 0);
        Shown shown = shownAt(f, scene);
        CHECK(shown.parts == 1);
        CHECK(shown.material.id == prModelMaterial(model, 0).id);
        CHECK(prRenderMeshIsReady(f.render, prModelMesh(model, 0)));

        prModelUpdate(model);
        CHECK(prModelImageInfo(model, 0).load == PrModelLoad_Ready);
        CHECK(prModelIsLoaded(model));
        CHECK(shownAt(f, scene).parts == 1);

        // The model's resources go with it.
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
        CHECK(shownAt(f, scene).parts == 0);
        CHECK(prRenderSceneInstanceCount(f.render, scene) == 0);
    });
}

TEST_CASE("an image that fails to load fails alone, and the model draws without it") {
    ModelCodecs codecs;
    onEachTier([&codecs](Fixture& f) {
        // The quad's material reads an image that is no image. Two more materials read an image whose file is missing,
        // and a good one.
        ModelAsset asset;
        const uint8_t green[4] = {0, 255, 0, 255};
        Array<uint8_t> garbage(64);
        for (uint32_t i = 0; i < garbage.count(); ++i)
            garbage[i] = uint8_t(i * 7 + 1);
        asset.files.push(ModelFile{"bad.png", garbage});
        asset.files.push(ModelFile{"good.png", codecs.png({1, 1}, green)});
        String members = modelQuad(
            R"({"pbrMetallicRoughness":{"baseColorFactor":[1,0,0,1],"baseColorTexture":{"index":0}},)"
            R"("extensions":{"KHR_materials_unlit":{}}},)"
            R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":1}}},)"
            R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":2}}})",
            R"("nodes":[{"mesh":0}],"images":[{"uri":"bad.png"},{"uri":"missing.png"},{"uri":"good.png"},)"
            R"({"uri":"good.png"}],"textures":[{"source":0},{"source":1},{"source":2}],)");
        PrModelOptions options = prModelOptionsDefault();
        options.textures = codecs.textures;
        PrModel* model = modelOf(asset.read(members), &options);
        prModelPopulate(model, f.render);
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        prModelPlacementCreate(model, &desc);
        prModelWait(model);

        CHECK(prModelIsLoaded(model));
        PrModelProgress progress = prModelProgress(model);
        CHECK(progress.imageCount == 3);
        CHECK(progress.imagesReady == 1);
        CHECK(progress.imagesFailed == 2);
        CHECK(progress.meshesReady == 1);
        CHECK(prModelImageInfo(model, 0).load == PrModelLoad_Failed);
        CHECK(prModelImageInfo(model, 0).status == PrStatus_NotSupported);
        CHECK(prModelImageInfo(model, 1).load == PrModelLoad_Failed);
        CHECK(prModelImageInfo(model, 1).status == PrStatus_Io);
        CHECK(prModelImageInfo(model, 2).load == PrModelLoad_Ready);
        // No material reads the last image, so the model does not load it.
        CHECK(prModelImageInfo(model, 3).load == PrModelLoad_None);
        Shown shown = shownAt(f, scene);
        CHECK(shown.parts == 1);
        CHECK(shown.material.id == prModelMaterial(model, 0).id);

        // Without a codec, every image fails, and the mesh still loads.
        PrModel* undecoded = modelOf(asset.gltf, nullptr);
        prModelPopulate(undecoded, f.render);
        prModelWait(undecoded);
        CHECK(prModelImageInfo(undecoded, 2).load == PrModelLoad_Failed);
        CHECK(prModelImageInfo(undecoded, 2).status == PrStatus_NotSupported);
        CHECK(prModelMeshInfo(undecoded, 0).load == PrModelLoad_Ready);
        prModelDestroy(undecoded);
        prModelDestroy(model);
    });
}

TEST_CASE("a mesh whose buffer has no bytes fails as Io, and the frame draws without it") {
    onEachTier([](Fixture& f) {
        ModelAsset asset;
        asset.hasBin = false;
        PrModel* model = modelOf(asset.read(modelQuad(kModelUnlitRed, R"("nodes":[{"mesh":0}],)")), nullptr);
        prModelPopulate(model, f.render);
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        prModelPlacementCreate(model, &desc);
        prModelWait(model);
        CHECK(prModelIsLoaded(model));
        CHECK(prModelMeshInfo(model, 0).load == PrModelLoad_Failed);
        CHECK(prModelMeshInfo(model, 0).status == PrStatus_Io);
        CHECK(prModelProgress(model).meshesFailed == 1);
        CHECK(drawn(f, scene).count() == 0);
        prModelDestroy(model);
    });
}

TEST_CASE("a pool loads a model on its threads while frames begin") {
    if (!prThreadSupported())
        return;
    ModelCodecs codecs;
    PrTaskPool* pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 2);
    REQUIRE(pool != nullptr);
    onEachTier([&codecs, pool](Fixture& f) {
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
        // Frames begin while the jobs run, and each draws the quad or nothing.
        while (!prModelIsLoaded(model)) {
            prModelUpdate(model);
            CHECK(drawn(f, scene).count() <= 1);
        }
        prModelWait(model);
        CHECK(shownAt(f, scene).parts == 1);

        // Populating again while jobs may be running waits for them, and loads the model again.
        prModelPopulate(model, f.render);
        prModelPopulate(model, f.render);
        prModelPlacementSetScene(placement, scene);
        prModelWait(model);
        CHECK(prModelIsLoaded(model));
        CHECK(shownAt(f, scene).parts == 1);
        prModelDestroy(model);
    });
    prTaskPoolDestroy(pool);
}

TEST_CASE("an update writes a placement's pose to its instances, and each placement has its own") {
    onEachTier([](Fixture& f) {
        ModelAsset asset;
        PrModel* model = modelOf(asset.read(animatedQuad()), nullptr);
        prModelPopulate(model, f.render);
        prModelWait(model);
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        const PrVec3 away{4, 0, 0};
        CHECK(shownAt(f, scene).parts == 1);

        // The animation moves the quad to (4, 0, 0), once an update writes the pose.
        prModelPlacementSetAnimation(placement, 0, PrModelLoop_Once);
        prModelPlacementSetTime(placement, 1);
        CHECK(shownAt(f, scene).parts == 1);
        prModelUpdate(model);
        CHECK(shownAt(f, scene).parts == 0);
        CHECK(shownAt(f, scene, away).parts == 1);

        // The root moves it back.
        PrMatrix4 root = prMatrix4Translate({-4, 0, 0});
        prModelPlacementSetRoot(placement, &root);
        prModelUpdate(model);
        CHECK(shownAt(f, scene).parts == 1);

        // A second placement is at rest, whatever the first one plays.
        prModelPlacementSetRoot(placement, &desc.root);
        prModelUpdate(model);
        CHECK(shownAt(f, scene).parts == 0);
        PrModelPlacement* second = prModelPlacementCreate(model, &desc);
        CHECK(shownAt(f, scene).parts == 1);
        CHECK(shownAt(f, scene, away).parts == 1);
        CHECK(prRenderSceneInstanceCount(f.render, scene) == 2);

        // A placement leaves its scene with its instances, and enters another in the pose that it has.
        PrRenderScene other = createScene(f);
        prModelPlacementSetScene(second, other);
        CHECK(shownAt(f, scene).parts == 0);
        CHECK(prRenderSceneInstanceCount(f.render, scene) == 1);
        CHECK(shownAt(f, other).parts == 1);
        prModelPlacementDestroy(second);
        CHECK(drawn(f, other).count() == 0);
        CHECK(prRenderSceneInstanceCount(f.render, other) == 0);
        prModelDestroy(model);
    });
}

TEST_CASE("a skinned model is bounded where its joints put it, as an animation moves them") {
    onEachTier([](Fixture& f) {
        ModelAsset asset;
        PrModel* model = modelOf(asset.read(skinnedQuad()), nullptr);
        prModelPopulate(model, f.render);
        prModelWait(model);
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);

        // The instance's sphere holds the quad wherever its joints put it, and may hold more. At rest the joint is at
        // the origin, and its inverse bind matrix puts the quad over x from 0 to 2.
        PrRenderInstancePart part = onlyPart(f, scene);
        CHECK(part.deforms);
        CHECK(covers(part, {0.1f, 0.9f, 0}));
        CHECK(covers(part, {1.9f, -0.9f, 0}));

        // The animation moves the joint, and the quad with it: half a unit to the right, and then to x from 4 to 6.
        prModelPlacementSetAnimation(placement, 0, PrModelLoop_Once);
        prModelPlacementSetTime(placement, 0.125f);
        prModelUpdate(model);
        CHECK(covers(onlyPart(f, scene), {2.4f, 0.9f, 0}));
        prModelPlacementSetTime(placement, 1);
        prModelUpdate(model);
        part = onlyPart(f, scene);
        CHECK(covers(part, {4.1f, 0.9f, 0}));
        CHECK(covers(part, {5.9f, -0.9f, 0}));

        // The placement's root moves a skinned mesh as it moves any other.
        PrMatrix4 root = prMatrix4Translate({-5, 0, 0});
        prModelPlacementSetRoot(placement, &root);
        prModelUpdate(model);
        part = onlyPart(f, scene);
        CHECK(covers(part, {-0.9f, 0.9f, 0}));
        CHECK(covers(part, {0.9f, -0.9f, 0}));

        // A second placement has a pose of its own.
        PrModelPlacement* second = prModelPlacementCreate(model, &desc);
        Array<PrRenderInstancePart> parts = drawn(f, scene);
        REQUIRE(parts.count() == 2);
        CHECK(covers(parts[1], {1.9f, 0, 0}));
        prModelPlacementDestroy(second);
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
    });
}

TEST_CASE("a model's morph targets are bounded at the weights that an animation gives them") {
    onEachTier([](Fixture& f) {
        ModelAsset asset;
        PrModel* model = modelOf(asset.read(morphedQuad()), nullptr);
        prModelPopulate(model, f.render);
        prModelWait(model);
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);

        // Without a weight the quad reaches one half from the center; at a weight of one half it reaches three
        // quarters, and at a weight of one, one.
        PrRenderInstancePart rest = onlyPart(f, scene);
        CHECK(rest.deforms);
        CHECK(covers(rest, {0.5f, 0.5f, 0}));
        prModelPlacementSetAnimation(placement, 0, PrModelLoop_Once);
        prModelPlacementSetTime(placement, 0.5f);
        prModelUpdate(model);
        PrRenderInstancePart half = onlyPart(f, scene);
        CHECK(covers(half, {0.75f, 0.75f, 0}));
        CHECK(half.bounds.radius > rest.bounds.radius);
        prModelPlacementSetTime(placement, 1);
        prModelUpdate(model);
        PrRenderInstancePart whole = onlyPart(f, scene);
        CHECK(covers(whole, {1, 1, 0}));
        CHECK(whole.bounds.radius > half.bounds.radius);

        // Back at rest, the quad is as it was.
        prModelPlacementSetAnimation(placement, kPrModelAnimationNone, PrModelLoop_Once);
        prModelUpdate(model);
        CHECK(onlyPart(f, scene).bounds.radius == rest.bounds.radius);
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
    });
}

TEST_CASE("a placement adds the document's lights to its scene, and moves them with their nodes") {
    onEachTier([](Fixture& f) {
        // A quad whose node has a directional light of 2 lux, which shines along the node's -z.
        ModelAsset asset;
        String members = modelQuad(R"({"pbrMetallicRoughness":{"metallicFactor":0}})",
            R"("nodes":[{"mesh":0,"extensions":{"KHR_lights_punctual":{"light":0}}}],)"
            R"("extensions":{"KHR_lights_punctual":{"lights":[{"type":"directional","intensity":2}]}},)");
        PrModel* model = modelOf(asset.read(members), nullptr);
        prModelPopulate(model, f.render);
        prModelWait(model);
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        CHECK(illuminance(f, scene) == doctest::Approx(2).epsilon(1e-4));
        CHECK(prRenderSceneLightCount(f.render, scene) == 1);
        CHECK(prModelPlacementLight(placement, 0).direction.z == doctest::Approx(-1).epsilon(1e-5));
        // The light turns with its node's root.
        PrMatrix4 root = prMatrix4Rotate(PrVec3{0, 1, 0}, kPrF32Pi * 0.5f);
        prModelPlacementSetRoot(placement, &root);
        prModelUpdate(model);
        PrVec3 turned = prModelPlacementLight(placement, 0).direction;
        CHECK(prF32Abs(turned.x) == doctest::Approx(1).epsilon(1e-5));
        CHECK(prF32Abs(turned.z) < 1e-5f);

        // A placement that does not add the lights leaves its scene dark.
        desc.addsLights = false;
        PrRenderScene dark = prRenderSceneCreate(f.render);
        prModelPlacementSetScene(placement, PrRenderScene{});
        desc.scene = dark;
        PrModelPlacement* unlit = prModelPlacementCreate(model, &desc);
        CHECK(illuminance(f, dark) == 0);
        CHECK(prRenderSceneLightCount(f.render, dark) == 0);
        prModelPlacementDestroy(unlit);
        prModelDestroy(model);
    });
}

TEST_CASE("a model's emission is in the unit that its options give, which it changes") {
    ModelAsset asset;
    String members = modelQuad(
        R"({"pbrMetallicRoughness":{"baseColorFactor":[0,0,0,1],"metallicFactor":0},"emissiveFactor":[0.5,0.25,0.125]})",
        R"("nodes":[{"mesh":0}],)");
    PrModel* model = modelOf(asset.read(members), nullptr);
    CHECK(prModelEmission(model) == PrRenderEmission_Luminance);
    prModelSetEmission(model, PrRenderEmission_Display);
    CHECK(prModelEmission(model) == PrRenderEmission_Display);
    prModelDestroy(model);
    PrModelOptions options = prModelOptionsDefault();
    options.emission = PrRenderEmission_Display;
    model = modelOf(asset.read(members), &options);
    CHECK(prModelEmission(model) == PrRenderEmission_Display);
    prModelDestroy(model);
}

TEST_CASE("a placement scales each of the document's lights by its own factor") {
    onEachTier([](Fixture& f) {
        ModelAsset asset;
        String members = modelQuad(R"({"pbrMetallicRoughness":{"metallicFactor":0}})",
            R"("nodes":[{"mesh":0,"extensions":{"KHR_lights_punctual":{"light":0}}}],)"
            R"("extensions":{"KHR_lights_punctual":{"lights":[{"type":"directional","intensity":2}]}},)");
        PrModel* model = modelOf(asset.read(members), nullptr);
        prModelPopulate(model, f.render);
        prModelWait(model);
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        CHECK(prModelPlacementLightScale(placement, 0) == 1);
        float lit = illuminance(f, scene);
        REQUIRE(lit > 0);
        prModelPlacementSetLightScale(placement, 0, 8);
        CHECK(prModelPlacementLightScale(placement, 0) == 8);
        CHECK(prModelPlacementLight(placement, 0).intensity == 16);
        prModelUpdate(model);
        CHECK(illuminance(f, scene) == doctest::Approx(lit * 8).epsilon(1e-5));
        prModelPlacementSetLightScale(placement, 0, 0);
        prModelUpdate(model);
        CHECK(illuminance(f, scene) == 0);
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a model populates a renderer on a new device after a loss, and its placements keep their poses") {
    PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
    PrGpuDevice* lost = prGpuMemoryCreate(&options);
    REQUIRE(lost != nullptr);
    ModelAsset asset;
    PrModel* model = modelOf(asset.read(animatedQuad()), nullptr);
    {
        Fixture f(lost);
        prModelPopulate(model, f.render);
        prModelWait(model);
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        // The placement plays the animation to its end, and its root brings the quad back to the origin.
        PrMatrix4 root = prMatrix4Translate({-4, 0, 0});
        prModelPlacementSetRoot(placement, &root);
        prModelPlacementSetAnimation(placement, 0, PrModelLoop_Once);
        prModelPlacementSetTime(placement, 1);
        prModelUpdate(model);
        CHECK(shownAt(f, scene).parts == 1);

        // On the lost device, populating again is safe, and what loads fails as Lost.
        prGpuDeviceSimulateLoss(lost);
        prModelPopulate(model, f.render);
        prModelWait(model);
        CHECK(prModelMeshInfo(model, 0).load == PrModelLoad_Failed);
        CHECK(prModelMeshInfo(model, 0).status == PrStatus_Lost);

        // One call moves the model to the renderer of a new device, while the old renderer still exists.
        RenderTest recovered;
        prModelPopulate(model, recovered.render);
        CHECK(prModelRender(model) == recovered.render);
        CHECK(prModelMeshInfo(model, 0).load == PrModelLoad_Pending);
        PrRenderScene again = createScene(recovered);
        prModelPlacementSetScene(placement, again);
        prModelWait(model);
        CHECK(prModelIsLoaded(model));
        CHECK(prModelMeshInfo(model, 0).load == PrModelLoad_Ready);
        CHECK(prModelPlacementAnimation(placement) == 0);
        CHECK(prModelPlacementTime(placement) == 1);
        CHECK(shownAt(recovered, again).parts == 1);
        prModelDestroy(model);
    }
    prGpuDeviceDestroy(lost);
}

TEST_CASE("a placement draws the materials of its variant, and hides what an animation hides") {
    onEachTier([](Fixture& f) {
        // The red quad, which the variant "green" draws with the document's second material.
        ModelAsset asset;
        String members = R"("extensionsUsed":["KHR_materials_unlit","KHR_materials_variants"],"scene":0,)";
        members.append(R"("scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)");
        members.append(R"("extensions":{"KHR_materials_variants":{"variants":[{"name":"green"}]}},)");
        members.append(R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":5},"indices":1,"material":0,)");
        members.append(R"("extensions":{"KHR_materials_variants":{"mappings":[{"material":1,"variants":[0]}]}}}]}],)");
        members.append(R"("materials":[)").append(kModelUnlitRed);
        members.append(R"(,{"pbrMetallicRoughness":{"baseColorFactor":[0,1,0,1]},)");
        members.append(R"("extensions":{"KHR_materials_unlit":{}}}])");
        PrModel* model = modelOf(asset.read(members), nullptr);
        prModelPopulate(model, f.render);
        prModelWait(model);
        const uint32_t red = prModelMaterial(model, 0).id;
        const uint32_t green = prModelMaterial(model, 1).id;
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        CHECK(shownAt(f, scene).material.id == red);
        // The variant takes effect with the next update.
        prModelPlacementSetVariant(placement, 0);
        CHECK(shownAt(f, scene).material.id == red);
        prModelUpdate(model);
        CHECK(shownAt(f, scene).material.id == green);
        // A second placement draws its own materials.
        PrModelPlacement* second = prModelPlacementCreate(model, &desc);
        prModelPlacementSetVariant(placement, kPrModelVariantNone);
        prModelUpdate(model);
        Array<PrRenderInstancePart> parts = drawn(f, scene);
        REQUIRE(parts.count() == 2);
        CHECK(parts[0].material.id == red);
        CHECK(parts[1].material.id == red);
        prModelPlacementSetVariant(second, 0);
        prModelUpdate(model);
        parts = drawn(f, scene);
        CHECK(parts[0].material.id == red);
        CHECK(parts[1].material.id == green);
        prModelPlacementDestroy(second);
        prModelDestroy(model);

        // A hidden node draws nothing.
        ModelAsset hidden;
        PrModel* hiddenModel = modelOf(hidden.read(modelQuad(kModelUnlitRed,
            R"("nodes":[{"mesh":0,"extensions":{"KHR_node_visibility":{"visible":false}}}],)")), nullptr);
        prModelPopulate(hiddenModel, f.render);
        prModelWait(hiddenModel);
        PrModelPlacement* unseen = prModelPlacementCreate(hiddenModel, &desc);
        for (const PrRenderInstancePart& part : drawn(f, scene))
            CHECK(part.visibility == 0);
        prModelPlacementDestroy(unseen);
        prModelDestroy(hiddenModel);
    });
}

TEST_CASE("a placement draws the meshes of its highlighted node, and of the nodes under it, with the highlight") {
    onEachTier([](Fixture& f) {
        // The red quad, on a node under the root node 0.
        ModelAsset asset;
        PrModel* model = modelOf(asset.read(modelQuad(kModelUnlitRed,
            R"("scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"children":[1]},{"mesh":0}],)")), nullptr);
        prModelPopulate(model, f.render);
        prModelWait(model);
        const uint32_t red = prModelMaterial(model, 0).id;
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        PrRenderMaterial blue = createUnlit(f, {0, 0, 1, 1});
        CHECK(shownAt(f, scene).material.id == red);
        // The root's highlight reaches the mesh of the node under it.
        prModelPlacementSetHighlight(placement, 0, blue);
        prModelUpdate(model);
        CHECK(shownAt(f, scene).material.id == blue.id);
        // A placement that enters its scene again, as after the model populates a renderer, keeps its highlight.
        prModelPlacementSetScene(placement, PrRenderScene{});
        prModelPlacementSetScene(placement, scene);
        prModelUpdate(model);
        CHECK(shownAt(f, scene).material.id == blue.id);
        prModelPlacementSetHighlight(placement, kPrModelNodeNone, PrRenderMaterial{});
        prModelUpdate(model);
        CHECK(shownAt(f, scene).material.id == red);
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
        prRenderMaterialDestroy(f.render, blue);
    });
}

TEST_CASE("an animation of a material's factor changes it for the placement that plays it alone") {
    onEachTier([](Fixture& f) {
        // The red quad, whose base color an animation takes through a pointer from black, at its start, to a blue at
        // its end.
        ModelAsset asset;
        PrModel* model = modelOf(asset.read(modelQuad(kModelUnlitRed,
            R"("nodes":[{"mesh":0}],"animations":[{"samplers":[{"input":3,"output":12}],)"
            R"("channels":[{"sampler":0,"target":{"path":"pointer","extensions":{"KHR_animation_pointer":)"
            R"({"pointer":"/materials/0/pbrMetallicRoughness/baseColorFactor"}}}}]}],)")), nullptr);
        CHECK(prModelDiagnosticCount(model) == 0);
        prModelPopulate(model, f.render);
        prModelWait(model);
        const uint32_t document = prModelMaterial(model, 0).id;
        PrRenderScene played = createScene(f);
        PrRenderScene resting = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(played);
        PrModelPlacement* player = prModelPlacementCreate(model, &desc);
        desc.scene = resting;
        PrModelPlacement* rester = prModelPlacementCreate(model, &desc);
        prModelPlacementSetAnimation(player, 0, PrModelLoop_Once);
        prModelPlacementSetTime(player, 1);
        prModelUpdate(model);
        PrRenderMaterial own = shownAt(f, played).material;
        CHECK(own.id != 0);
        CHECK(own.id != document);
        CHECK_FALSE(sameParameters(f, own, PrRenderMaterial{document}));
        CHECK(shownAt(f, resting).material.id == document);
        // Halfway, the factor is halfway: the placement's material changes, and the model's does not.
        PrByteView end = parametersOf(f, own);
        Array<uint8_t> atEnd;
        atEnd.append(end.data, uint32_t(end.size));
        prModelPlacementSetTime(player, 0.5f);
        prModelUpdate(model);
        CHECK(shownAt(f, played).material.id == own.id);
        CHECK_FALSE(prMemEquals(parametersOf(f, own).data, atEnd.begin(), atEnd.count()));
        CHECK(prModelMaterial(model, 0).id == document);
        // At rest again, the placement draws the document's values.
        prModelPlacementSetAnimation(player, kPrModelAnimationNone, PrModelLoop_Once);
        prModelUpdate(model);
        CHECK(sameParameters(f, shownAt(f, played).material, PrRenderMaterial{document}));
        // A placement that leaves its scene frees its material, and makes another when it plays again in a scene.
        prModelPlacementSetScene(player, resting);
        prModelPlacementSetAnimation(player, 0, PrModelLoop_Once);
        prModelPlacementSetTime(player, 1);
        prModelPlacementDestroy(rester);
        prModelUpdate(model);
        Shown shown = shownAt(f, resting);
        CHECK(shown.parts == 1);
        CHECK(shown.material.id != 0);
        CHECK_FALSE(sameParameters(f, shown.material, PrRenderMaterial{document}));
        prModelPlacementDestroy(player);
        prModelDestroy(model);
        prRenderSceneDestroy(f.render, played);
        prRenderSceneDestroy(f.render, resting);
    });
}

TEST_CASE("a texture of UASTC loads as sRGB, whatever transfer its file states") {
    ModelCodecs codecs;
    // Texels of 8 to a side in four blocks of one color each, and a second level of gray.
    const uint8_t kColors[4][4] = {{220, 30, 30, 255}, {30, 200, 40, 255}, {40, 50, 210, 255}, {240, 240, 240, 255}};
    uint8_t blocks[5 * 16];
    for (uint32_t i = 0; i < 4; ++i)
        modelUastcSolid(kColors[i], blocks + i * 16);
    const uint8_t kGray[4] = {128, 128, 128, 255};
    modelUastcSolid(kGray, blocks + 4 * 16);
    const uint32_t sizes[2] = {64, 16};
    Array<ModelFile> ktx;
    ktx.push(ModelFile{"color.ktx2", modelKtx(0, PrUVec2{8, 8}, 2, blocks, sizes, true)});
    Array<ModelFile> linear;
    linear.push(ModelFile{"color.ktx2", modelKtx(0, PrUVec2{8, 8}, 2, blocks, sizes, false)});
    onEachTier([&](Fixture& f) {
        // The file states sRGB values, its source is of the Srgb form, and the material samples it as sRGB.
        PrModelResourceInfo info = loadAsset(f, codecs, ktx, texturedQuadOf("color.ktx2", true));
        CHECK(info.load == PrModelLoad_Ready);
        CHECK_FALSE(info.colorMismatch);
        // A file that states linear values is of the plain form, which a material samples as sRGB through the Srgb
        // form.
        info = loadAsset(f, codecs, linear, texturedQuadOf("color.ktx2", true));
        CHECK(info.load == PrModelLoad_Ready);
        CHECK_FALSE(info.colorMismatch);
    });
}

TEST_CASE("a model opened from bytes that arrive late is empty, then fills in, and draws once it has") {
    onEachTier([](Fixture& f) {
        ModelAsset asset;
        String text = assetText(modelQuad(kModelUnlitRed, R"("nodes":[{"mesh":0}],)"));
        PrStringView json = text;
        LateBytes bytes(PrByteView{reinterpret_cast<const uint8_t*>(json.data), json.size});
        // The buffer that the asset names is read beside it, through the resolver.
        PrModelResolver resolver{
            .resolve = [](void* PR_NULLABLE context, PrStringView location) -> const PrBlobSource* PR_NULLABLE {
                return harnessBlobSource(ModelAsset::load(context, PrGltfExternal_Buffer, location));
            },
            .context = &asset,
        };
        PrModelFormat* gltf = prModelGltfCreate();
        PrModelFormatSet* formats = prModelFormatSetCreate(&gltf, 1);
        PrModel* model = prModelOpen(bytes.source, "quad.gltf", &resolver, formats, nullptr);
        prModelPopulate(model, f.render);
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        uint64_t revision = prModelRevision(model);
        // Until the source is known, the model is empty and pending, and its placement draws nothing.
        prModelUpdate(model);
        CHECK(prModelProgress(model).source == PrModelLoad_Pending);
        CHECK(prModelNodeCount(model) == 0);
        CHECK(prModelSource(model) == nullptr);
        CHECK(!prModelIsLoaded(model));
        PrBox3 box{};
        CHECK(!prModelPlacementBounds(placement, &box));
        CHECK(drawn(f, scene).count() == 0);
        // The classification reads the first bytes, and the format reads them whole: each read completes late.
        CHECK(bytes.poll() == 1);
        CHECK(bytes.poll() == 1);
        prModelUpdate(model);
        CHECK(prModelProgress(model).source == PrModelLoad_Ready);
        CHECK(prModelRevision(model) != revision);
        CHECK(prModelNodeCount(model) == 1);
        prModelWait(model);
        CHECK(prModelIsLoaded(model));
        CHECK(shownAt(f, scene).material.id == prModelMaterial(model, 0).id);
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
        prModelFormatSetDestroy(formats);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a model whose bytes no format reads fails as NotSupported, and stays empty") {
    PrStringView text = "a note, which is no model";
    PrBlob* blob = prBlobCopy(PrByteView{reinterpret_cast<const uint8_t*>(text.data), text.size});
    PrBlobSource* bytes = prBlobSourceCreateBlob(blob);
    prBlobRelease(blob);
    PrModelFormat* gltf = prModelGltfCreate();
    PrModelFormatSet* formats = prModelFormatSetCreate(&gltf, 1);
    CHECK(prModelFormatSetSupportsType(formats, "model/gltf-binary"));
    CHECK(!prModelFormatSetSupportsType(formats, "text/plain"));
    PrModel* model = prModelOpen(bytes, "note.txt", prModelFileResolver(), formats, nullptr);
    prBlobSourceRelease(bytes);
    prModelWait(model);
    PrModelProgress progress = prModelProgress(model);
    CHECK(progress.source == PrModelLoad_Failed);
    CHECK(progress.sourceStatus == PrStatus_NotSupported);
    CHECK(prModelNodeCount(model) == 0);
    CHECK(prModelIsLoaded(model));
    prModelDestroy(model);
    prModelFormatSetDestroy(formats);
}

TEST_CASE("a texture whose bytes arrive late opens by the format that they show, and loads again after a loss") {
    ModelCodecs codecs;
    onEachTier([&codecs](Fixture& f) {
        ModelAsset asset;
        const uint8_t green[4] = {0, 255, 0, 255};
        Array<uint8_t> png = codecs.png({1, 1}, green);
        LateBytes image(PrByteView{png.begin(), png.count()});
        PrModelOptions options = prModelOptionsDefault();
        options.textures = codecs.textures;
        PrModel* model = prModelCreate(LateImageSource::create(asset.read(texturedQuad()), &image), &options);
        prModelPopulate(model, f.render);
        PrRenderScene scene = createScene(f);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(model, &desc);
        // The mesh loads, and the image waits for its bytes, while the frame draws the quad.
        prModelUpdate(model);
        prModelUpdate(model);
        CHECK(prModelMeshInfo(model, 0).load == PrModelLoad_Ready);
        CHECK(prModelImageInfo(model, 0).load == PrModelLoad_Pending);
        CHECK(shownAt(f, scene).parts == 1);
        // The opener reads the bytes and recognizes them, and the texture's reader reads them again.
        CHECK(image.poll() == 1);
        CHECK(prModelImageInfo(model, 0).load == PrModelLoad_Pending);
        CHECK(image.poll() == 1);
        // The update after the texture arrives reports the image ready.
        prModelUpdate(model);
        CHECK(prModelImageInfo(model, 0).load == PrModelLoad_Ready);
        uint32_t reads = image.reads;
        // A renderer that the model populates again, as after a lost device, reads the image again.
        prModelPopulate(model, f.render);
        prModelPlacementSetScene(placement, scene);
        prModelUpdate(model);
        prModelUpdate(model);
        CHECK(prModelImageInfo(model, 0).load == PrModelLoad_Pending);
        image.poll();
        image.poll();
        CHECK(image.reads == reads + 2);
        prModelUpdate(model);
        CHECK(prModelImageInfo(model, 0).load == PrModelLoad_Ready);
        CHECK(shownAt(f, scene).parts == 1);
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("the renderer's cache realizes each use of an image, and realizes them again for a new population") {
    ModelCodecs codecs;
    onEachTier([&codecs](Fixture& f) {
        // One image that the material reads as its base color and as its occlusion, in red alone.
        uint8_t texels[4 * 4 * 4];
        for (uint32_t i = 0; i < sizeof(texels); ++i)
            texels[i] = uint8_t(i * 5);
        ModelAsset asset;
        asset.files.push(ModelFile{"color.png", codecs.png({4, 4}, texels)});
        String members = modelQuad(
            R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0}},"occlusionTexture":{"index":0}})",
            R"("nodes":[{"mesh":0}],"images":[{"uri":"color.png"}],"textures":[{"source":0}],)");
        PrModelOptions options = prModelOptionsDefault();
        options.textures = codecs.textures;
        PrModel* model = modelOf(asset.read(members), &options);
        for (uint32_t round = 0; round < 2; ++round) {
            // A model that populates its renderer again, as after a lost device, sets its sources again.
            prModelPopulate(model, f.render);
            prModelWait(model);
            prModelUpdate(model);
            CHECK(prModelImageInfo(model, 0).load == PrModelLoad_Ready);
            // The color in Rgba8Srgb, and the occlusion, which reads red alone, in R8: each with its levels down to one
            // texel.
            CHECK(prModelProgress(model).textureBytes == (16 + 4 + 1) * 4 + (16 + 4 + 1));
        }
        prModelDestroy(model);
    });
}

TEST_CASE("a material's emissive strength alone needs no layer") {
    ModelAsset asset;
    String members = modelQuad(
        R"({"pbrMetallicRoughness":{"baseColorFactor":[0,0,0,1],"metallicFactor":0},)"
        R"("emissiveFactor":[0.25,0.125,0.5],"extensions":{"KHR_materials_emissive_strength":{"emissiveStrength":2}}})",
        R"("nodes":[{"mesh":0}],)");
    PrModel* model = modelOf(asset.read(members), nullptr);
    CHECK(prModelDiagnosticCount(model) == 0);
    CHECK(!prModelHasDiagnostic(model, "layers"));
    prModelDestroy(model);
}

TEST_SUITE_END();
