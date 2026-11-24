// Models of USD stages: what a model reads of a stage's schemas, and what it draws of them.

#include "pr/geom.h"
#include "pr/model.h"
#include "pr/model_usd.h"
#include "pr/render.h"
#include "pr/render_scene.h"
#include "pr/string_ops.h"
#include "pr/usd_stage.h"

#include "model/src/model.h"
#include "model/tests/model_fixture.h"
#include "render_forward_shaders/TestOpenPbrForwardShaders.h"
#include "render_shaders/TestOpenPbrShaders.h"
#include "render_visbuffer_shaders/TestOpenPbrVisbufferShaders.h"
#include "tools/harness/harness_gpu.h"
#include "tools/harness/render_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// Returns the frame renderers' passes compiled with the set.
FrameShaders testOpenPbrFrameShaders() {
    return FrameShaders{testOpenPbrForwardShaders(), testOpenPbrVisbufferShaders()};
}

// A stage of one text layer at `/assets/scene.usda`, written as the test's text after the header, whose resources a
// test adds by location, and a model of it.
struct UsdModel {
    String text;
    Array<ModelFile> files;
    PrUsdStage* PR_NULLABLE stage = nullptr;
    PrModel* PR_NULLABLE model = nullptr;

    static const PrBlobSource* PR_NULLABLE open(void* PR_NULLABLE context, PrStringView location) {
        UsdModel* u = static_cast<UsdModel*>(context);
        PrBlob* blob = nullptr;
        if (location == "/assets/scene.usda")
            blob = prBlobCopy(PrByteView{reinterpret_cast<const uint8_t*>(u->text.data()), u->text.count()});
        for (const ModelFile& file : u->files) {
            if (blob == nullptr && file.uri == location)
                blob = prBlobCopy(PrByteView{file.bytes.begin(), file.bytes.count()});
        }
        if (blob == nullptr)
            return nullptr;
        const PrBlobSource* source = prBlobSourceCreateBlob(blob);
        prBlobRelease(blob);
        return source;
    }

    // Composes the stage with the context's variant selections, and makes the model of its source in the context.
    void open(PrStringView body, const PrTextureFormatSet* PR_NULLABLE textures = nullptr,
            const PrModelUsdContext& context = {}) {
        text = String("#usda 1.0\n");
        text.append(body);
        PrUsdStageOptions options = prUsdStageOptionsDefault();
        options.open = open;
        options.openContext = this;
        options.variantSelectionCount = context.variantSelectionCount;
        options.variantSelections = context.variantSelections;
        REQUIRE(prUsdStageCreate("/assets/scene.usda", &options, &stage) == PrStatus_Ok);
        PrModelOptions modelOptions = prModelOptionsDefault();
        modelOptions.textures = textures;
        model = prModelCreate(source(context), &modelOptions);
    }

    // Returns a new source of the stage in `context`.
    PrModelSource* source(const PrModelUsdContext& context) {
        PrModelUsdOptions options = prModelUsdOptionsDefault();
        options.context = context;
        options.open = open;
        options.openContext = this;
        return prModelUsdSourceCreate(stage, &options);
    }

    // Returns the canonical text of a new source's description in `context`, with the data of each of its meshes.
    String described(const PrModelUsdContext& context) {
        PrModelSource* made = source(context);
        const PrModelSourceInfo* info = prModelSourceInfo(made);
        PrTextBuffer buffer = {};
        prModelSourceInfoWrite(info, &buffer);
        for (uint32_t i = 0; i < info->meshCount; ++i) {
            PrModelMeshData data{};
            PrModelMeshRequest request{};
            REQUIRE(prModelSourceMeshRead(made, i, &request, &data) == PrStatus_Ok);
            for (uint32_t k = 0; k < data.vertexCount * 3; ++k) {
                uint32_t bits = 0;
                prMemCopy(&bits, &data.positions[k], sizeof(bits));
                prTextBufferAppendChar(&buffer, ' ');
                prTextBufferAppendU64(&buffer, bits, 16);
            }
            for (uint32_t k = 0; k < data.triangleCount * 3; ++k) {
                prTextBufferAppendChar(&buffer, ' ');
                prTextBufferAppendU64(&buffer, data.triangles[k], 10);
            }
            prModelMeshDataReset(&data);
        }
        String result(prTextBufferView(&buffer));
        prTextBufferReset(&buffer);
        prModelSourceDestroy(made);
        return result;
    }

    ~UsdModel() {
        prModelDestroy(model);
        prUsdStageDestroy(stage);
    }

    uint32_t node(PrStringView path) const {
        uint32_t found = prModelNodeFromAddress(model, path);
        REQUIRE(found != kPrModelNodeNone);
        return found;
    }

    String path(uint32_t node) const {
        PrTextBuffer buffer = {};
        prModelNodeAddress(model, node, &buffer);
        String result(prTextBufferView(&buffer));
        prTextBufferReset(&buffer);
        return result;
    }
};

// A quad of side 2 about the origin in the plane z = 0, facing +z, with texture coordinates that show an image upright.
constexpr PrStringView kQuad = " point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]\n"
    " int[] faceVertexCounts = [4]\n int[] faceVertexIndices = [0, 1, 2, 3]\n"
    " uniform token subdivisionScheme = \"none\"\n"
    " texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (\n"
    " interpolation = \"vertex\"\n )\n";

// Returns true if a layout of the vertices that a model's meshes carry has the preview type's emissive color. A model
// is its state, which the handle derives from.
bool carriesEmissiveColor(const PrModel* model) {
    const Model* m = reinterpret_cast<const Model*>(model);
    for (uint32_t i = 0; i < m->layouts.count; ++i) {
        if (prRenderVertexAttributeFromName(m->layouts.data[i], "emissiveColor") != kPrRenderVertexAttributeMissing)
            return true;
    }
    return false;
}

void checkBox(const PrBox3& box, PrVec3 min, PrVec3 max) {
    CHECK(box.min.x == doctest::Approx(min.x));
    CHECK(box.min.y == doctest::Approx(min.y));
    CHECK(box.min.z == doctest::Approx(min.z));
    CHECK(box.max.x == doctest::Approx(max.x));
    CHECK(box.max.y == doctest::Approx(max.y));
    CHECK(box.max.z == doctest::Approx(max.z));
}

// Returns the background that a view of `scene` from the origin toward `direction` shows at its center.
PrVec3 backgroundToward(Fixture& f, PrRenderScene scene, PrVec3 direction) {
    ViewDesc view = frontView(scene);
    view.camera = prCameraLookAt({0, 0, 0}, direction, prCameraPerspective(0.2f, 1, 0.1f));
    Image image = f.view(view);
    const float* texel = image.at(kCenter, kCenter);
    return PrVec3{texel[0], texel[1], texel[2]};
}

void checkColor(PrVec3 color, PrVec3 expected) {
    CHECK(color.x == doctest::Approx(expected.x).epsilon(0.02));
    CHECK(color.y == doctest::Approx(expected.y).epsilon(0.02));
    CHECK(color.z == doctest::Approx(expected.z).epsilon(0.02));
}

// Returns the color at the center of a front view of a model's quad, in an even environment of radiance 1.
PrVec3 quadCenter(Fixture& f, UsdModel& u) {
    prModelPopulate(u.model, f.render);
    PrRenderScene scene = prRenderSceneCreate(f.render);
    PrRenderEnvironment environment = createEvenEnvironment(f, {1, 1, 1});
    setEnvironment(f, scene, environment);
    PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    prModelWait(u.model);
    prModelUpdate(u.model);
    Image image = f.view(frontView(scene));
    const float* texel = image.at(kCenter, kCenter);
    PrVec3 color{texel[0], texel[1], texel[2]};
    prModelPlacementDestroy(placement);
    prModelPopulate(u.model, nullptr);
    prRenderSceneDestroy(f.render, scene);
    prRenderEnvironmentDestroy(f.render, environment);
    return color;
}

// A stage of a second at 24 time codes a second.
constexpr PrStringView kSecond = "(\n metersPerUnit = 1\n startTimeCode = 0\n endTimeCode = 24\n"
    " timeCodesPerSecond = 24\n)\n";

// Returns the tracks of a model's description that set `target`.
uint32_t tracksOf(const PrModel* model, PrModelTrackTarget target) {
    const PrModelSourceInfo* info = prModelSourceInfo(prModelSource(model));
    uint32_t count = 0;
    for (uint32_t i = 0; i < info->trackCount; ++i)
        count += info->tracks[i].target == target ? 1 : 0;
    return count;
}

// Returns a stage of a material whose emissive color is the texture at `file`, which may name UDIM tiles, on a quad of
// kQuad's points that holds the texture coordinates `st`, one for each corner.
String udimStage(PrStringView file, PrStringView st) {
    String body("(\n metersPerUnit = 1\n)\ndef Material \"Lit\" {\n"
        " token outputs:surface.connect = </Lit/S.outputs:surface>\n def Shader \"S\" {\n"
        " uniform token info:id = \"UsdPreviewSurface\"\n color3f inputs:emissiveColor.connect = </Lit/T.outputs:rgb>\n"
        " color3f inputs:diffuseColor = (0, 0, 0)\n token outputs:surface\n }\n def Shader \"T\" {\n"
        " uniform token info:id = \"UsdUVTexture\"\n token inputs:sourceColorSpace = \"raw\"\n asset inputs:file = @");
    body.append(file).append("@\n float2 inputs:st.connect = </Lit/R.outputs:result>\n float3 outputs:rgb\n }\n"
        " def Shader \"R\" {\n uniform token info:id = \"UsdPrimvarReader_float2\"\n string inputs:varname = \"st\"\n"
        " float2 outputs:result\n }\n}\ndef Mesh \"Quad\" {\n rel material:binding = </Lit>\n"
        " point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]\n"
        " int[] faceVertexCounts = [4]\n int[] faceVertexIndices = [0, 1, 2, 3]\n"
        " uniform token subdivisionScheme = \"none\"\n texCoord2f[] primvars:st = [");
    body.append(st).append("] (\n interpolation = \"vertex\"\n )\n}\n");
    return body;
}

// Returns the last texture input of a model's description.
const PrModelSourceInput* textureInputOf(const UsdModel& u) {
    const PrModelSourceInfo* info = prModelSourceInfo(prModelSource(u.model));
    const PrModelSourceInput* input = nullptr;
    for (uint32_t i = 0; i < info->inputCount; ++i)
        input = info->inputs[i].kind == PrModelInputKind_Texture ? &info->inputs[i] : input;
    REQUIRE(input != nullptr);
    return input;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a stage's prims are a model's nodes, found by their paths, in meters with +y up") {
    UsdModel u;
    String body("(\n upAxis = \"Z\"\n metersPerUnit = 0.01\n)\ndef Xform \"World\" {\n"
        " double3 xformOp:translate = (0, 0, 100)\n uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
        " def Mesh \"Quad\" {\n");
    body.append(kQuad).append(" }\n def Xform \"Guides\" {\n uniform token purpose = \"guide\"\n"
        " def Mesh \"Hidden\" {\n");
    body.append(kQuad).append(" }\n }\n def Points \"Dots\" {\n }\n}\n");
    u.open(body);
    // The guide and what is under it are no nodes.
    CHECK(prModelNodeCount(u.model) == 3);
    uint32_t quad = u.node("/World/Quad");
    CHECK(prModelNodeName(u.model, quad) == "Quad");
    CHECK(prModelNodeParent(u.model, quad) == u.node("/World"));
    CHECK(u.path(quad) == "/World/Quad");
    CHECK(prModelNodeFromAddress(u.model, "/World/Guides") == kPrModelNodeNone);
    CHECK(prModelNodeFromAddress(u.model, "/World/Missing") == kPrModelNodeNone);
    CHECK(prModelHasDiagnostic(u.model, "primitives"));

    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    // A quad of 2 cm, 1 m up along the stage's z, is 2 cm wide at y = 1 in the scene, facing +y, which was +z.
    PrBox3 box{};
    REQUIRE(prModelPlacementBounds(placement, &box));
    checkBox(box, {-0.01f, 1, -0.01f}, {0.01f, 1, 0.01f});
    // A ray down onto it meets the quad, and the pick names its node.
    PrModelPick pick{};
    PrMeshRay ray{.origin = {0, 2, 0}, .tMin = 0, .direction = {0, -1, 0}, .tMax = 10};
    REQUIRE(prModelPlacementPick(placement, ray, &pick));
    CHECK(pick.node == quad);
    CHECK(pick.t == doctest::Approx(1));
    prModelPlacementDestroy(placement);
}

TEST_CASE("a mesh's subsets are its parts, each with the material that it binds") {
    UsdModel u;
    String body("(\n metersPerUnit = 1\n)\ndef Scope \"Looks\" {\n def Material \"Red\" {\n"
        " token outputs:surface.connect = </Looks/Red/S.outputs:surface>\n def Shader \"S\" {\n"
        " uniform token info:id = \"UsdPreviewSurface\"\n color3f inputs:diffuseColor = (1, 0, 0)\n"
        " token outputs:surface\n }\n }\n def Material \"Glass\" {\n"
        " token outputs:surface.connect = </Looks/Glass/S.outputs:surface>\n def Shader \"S\" {\n"
        " uniform token info:id = \"UsdPreviewSurface\"\n float inputs:opacity = 0.3\n"
        " token outputs:surface\n }\n }\n}\n"
        "def Mesh \"M\" {\n rel material:binding = </Looks/Red>\n"
        " point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (2, 0, 0), (2, 1, 0)]\n"
        " int[] faceVertexCounts = [4, 4, 3]\n int[] faceVertexIndices = [0, 1, 2, 3, 1, 4, 5, 2, 0, 2, 3]\n"
        " int[] holeIndices = [2]\n"
        " def GeomSubset \"Pane\" {\n uniform token elementType = \"face\"\n"
        " uniform token familyName = \"materialBind\"\n int[] indices = [1]\n"
        " rel material:binding = </Looks/Glass>\n }\n}\n"
        "def Mesh \"Plain\" {\n");
    body.append(kQuad).append("}\n");
    u.open(body);
    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    // The subset is the first part, and the faces that it does not hold the second; the hole is in neither.
    PrModelPick pick{};
    REQUIRE(prModelPlacementPick(placement, PrMeshRay{{1.5f, 0.5f, 1}, 0, {0, 0, -1}, 10}, &pick));
    CHECK(pick.node == u.node("/M"));
    uint32_t pane = pick.part;
    REQUIRE(prModelPlacementPick(placement, PrMeshRay{{0.75f, 0.25f, 1}, 0, {0, 0, -1}, 10}, &pick));
    CHECK(pick.part == pane + 1);
    // The hole is the triangle over the first quad's upper left half, so a ray there meets the quad itself.
    REQUIRE(prModelPlacementPick(placement, PrMeshRay{{0.25f, 0.75f, 1}, 0, {0, 0, -1}, 10}, &pick));
    CHECK(pick.part == pane + 1);
    REQUIRE(prModelPlacementPick(placement, PrMeshRay{{-0.5f, -0.5f, 1}, 0, {0, 0, -1}, 10}, &pick));
    CHECK(pick.node == u.node("/Plain"));
    prModelPlacementDestroy(placement);
}

TEST_CASE("every instance of a prototype has nodes of its own, and shares its meshes") {
    UsdModel u;
    String body("(\n metersPerUnit = 1\n)\nclass Xform \"Chair\" {\n def Mesh \"Seat\" {\n");
    body.append(kQuad).append(" }\n}\n");
    const PrStringView names[] = {"A", "B"};
    for (PrStringView name : names) {
        body.append("def Xform \"").append(name).append("\" (\n instanceable = true\n inherits = </Chair>\n) {\n");
        body.append(name == "A" ? " double3 xformOp:translate = (-5, 0, 0)\n" : " double3 xformOp:translate = (5, 0, 0)\n");
        body.append(" uniform token[] xformOpOrder = [\"xformOp:translate\"]\n}\n");
    }
    u.open(body);
    uint32_t a = u.node("/A/Seat");
    uint32_t b = u.node("/B/Seat");
    CHECK(a != b);
    CHECK(prModelNodeName(u.model, a) == prModelNodeName(u.model, b));
    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    PrBox3 box{};
    REQUIRE(prModelPlacementBounds(placement, &box));
    checkBox(box, {-6, -1, 0}, {6, 1, 0});
    PrModelPick pick{};
    REQUIRE(prModelPlacementPick(placement, PrMeshRay{{5, 0, 1}, 0, {0, 0, -1}, 10}, &pick));
    CHECK(pick.node == b);
    REQUIRE(prModelPlacementPick(placement, PrMeshRay{{-5, 0, 1}, 0, {0, 0, -1}, 10}, &pick));
    CHECK(pick.node == a);
    CHECK(pick.mesh == 0);
    prModelPlacementDestroy(placement);
}

TEST_CASE("an implicit surface is a mesh of its shape, along its axis") {
    UsdModel u;
    u.open("(\n metersPerUnit = 1\n)\ndef Sphere \"Ball\" {\n double radius = 0.5\n}\n"
        "def Cylinder \"Post\" {\n double3 xformOp:translate = (5, 0, 0)\n uniform token[] xformOpOrder = "
        "[\"xformOp:translate\"]\n token axis = \"X\"\n double height = 4\n}\n");
    CHECK(prModelDiagnosticCount(u.model) == 0);
    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    // The cylinder of radius 1 lies along x from 3 to 7.
    PrBox3 box{};
    REQUIRE(prModelPlacementBounds(placement, &box));
    checkBox(box, {-0.5f, -1, -1}, {7, 1, 1});
    PrModelPick pick{};
    REQUIRE(prModelPlacementPick(placement, PrMeshRay{{0, 0, 2}, 0, {0, 0, -1}, 10}, &pick));
    CHECK(pick.node == u.node("/Ball"));
    CHECK(pick.t == doctest::Approx(1.5));
    REQUIRE(prModelPlacementPick(placement, PrMeshRay{{6.5f, 0, 2}, 0, {0, 0, -1}, 10}, &pick));
    CHECK(pick.node == u.node("/Post"));
    CHECK(pick.t == doctest::Approx(1));
    // The cylinder's cap faces along x, past its end.
    REQUIRE(prModelPlacementPick(placement, PrMeshRay{{9, 0, 0}, 0, {-1, 0, 0}, 10}, &pick));
    CHECK(pick.t == doctest::Approx(2));
    prModelPlacementDestroy(placement);
}

TEST_CASE("a point instancer draws its prototype at each of its visible instances") {
    UsdModel u;
    String body("(\n metersPerUnit = 1\n)\ndef PointInstancer \"Forest\" {\n rel prototypes = [</Forest/Protos/Tree>]\n"
        " int[] protoIndices = [0, 0, 0]\n point3f[] positions = [(0, 0, 0), (10, 0, 0), (20, 0, 0)]\n"
        " int64[] invisibleIds = [2]\n def Scope \"Protos\" {\n def Mesh \"Tree\" {\n");
    body.append(kQuad).append(" }\n }\n}\n");
    u.open(body);
    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    PrBox3 box{};
    REQUIRE(prModelPlacementBounds(placement, &box));
    checkBox(box, {-1, -1, 0}, {11, 1, 0});
    PrModelPick pick{};
    REQUIRE(prModelPlacementPick(placement, PrMeshRay{{10, 0, 1}, 0, {0, 0, -1}, 10}, &pick));
    CHECK(pick.node == u.node("/Forest"));
    CHECK(pick.instance == 1);
    CHECK(!prModelPlacementPick(placement, PrMeshRay{{20, 0, 1}, 0, {0, 0, -1}, 10}, &pick));
    prModelPlacementDestroy(placement);
}

TEST_CASE("a stage's time codes are the model's animation, which moves its transforms") {
    UsdModel u;
    String body("(\n metersPerUnit = 1\n startTimeCode = 0\n endTimeCode = 48\n timeCodesPerSecond = 24\n)\n"
        "def Xform \"Mover\" {\n double3 xformOp:translate.timeSamples = {\n 0: (0, 0, 0),\n 48: (8, 0, 0),\n }\n"
        " uniform token[] xformOpOrder = [\"xformOp:translate\"]\n def Mesh \"Quad\" {\n");
    body.append(kQuad).append(" }\n}\n");
    u.open(body);
    REQUIRE(prModelAnimationCount(u.model) == 1);
    CHECK(prModelAnimationDuration(u.model, 0) == doctest::Approx(2));
    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    uint32_t mover = u.node("/Mover");
    CHECK(prModelPlacementNodeWorld(placement, mover).m[0][3] == doctest::Approx(0));
    prModelPlacementSetAnimation(placement, 0, PrModelLoop_Once);
    prModelPlacementSetTime(placement, 1);
    CHECK(prModelPlacementNodeWorld(placement, mover).m[0][3] == doctest::Approx(4));
    prModelPlacementSetTime(placement, 2);
    CHECK(prModelPlacementNodeWorld(placement, mover).m[0][3] == doctest::Approx(8));
    prModelPlacementDestroy(placement);
}

TEST_CASE("a texture of UDIM tiles is an image of a grid of its tiles, which its coordinates map to") {
    const uint8_t texel[4] = {255, 0, 0, 255};
    ModelCodecs codecs;
    {
        // Tile 1013 alone holds the coordinates from (2, 1) to (3, 2) (MaterialX, "Filename Substitutions"), which map
        // to the unit square. USD's t runs up the image and the renderer's v down it, so the renderer's coordinate of
        // st = (2.25, 1.25) is (2.25, 1 - 1.25), and the grid's is (0.25, 1 - 0.25).
        UsdModel u;
        u.files.push(ModelFile{String("/assets/textures/t.1013.png"), codecs.png({1, 1}, texel)});
        u.open(udimStage("textures/t.<UDIM>.png", "(0, 0), (1, 0), (1, 1), (0, 1)"));
        const PrModelSourceInfo* info = prModelSourceInfo(prModelSource(u.model));
        REQUIRE(info->imageCount == 1);
        CHECK(info->images[0].location == "/assets/textures/t.<UDIM>.png");
        REQUIRE(info->images[0].tileCount == 1);
        CHECK(info->images[0].grid.x == 1);
        CHECK(info->images[0].grid.y == 1);
        CHECK(info->tiles[0].location == "/assets/textures/t.1013.png");
        const PrModelSourceInput* input = textureInputOf(u);
        PrVec2 mapped = prAffine2MapPoint(input->transform, {2.25f, 1 - 1.25f});
        CHECK(mapped.x == doctest::Approx(0.25f));
        CHECK(mapped.y == doctest::Approx(1 - 0.25f));
    }
    {
        // Tiles 1001, 1002 and 1011 make a grid of two columns and two rows. The row of v from 1 to 2 is on top, so
        // tile 1011 is in the top left cell, and the top right cell, of tile 1012, is empty.
        UsdModel u;
        u.files.push(ModelFile{String("/assets/textures/t.1011.png"), codecs.png({1, 1}, texel)});
        u.files.push(ModelFile{String("/assets/textures/t.1002.png"), codecs.png({1, 1}, texel)});
        u.files.push(ModelFile{String("/assets/textures/t.1001.png"), codecs.png({1, 1}, texel)});
        u.open(udimStage("textures/t.<UDIM>.png", "(0, 0), (1, 0), (1, 1), (0, 1)"));
        const PrModelSourceInfo* info = prModelSourceInfo(prModelSource(u.model));
        REQUIRE(info->imageCount == 1);
        const PrModelSourceImage& image = info->images[0];
        REQUIRE(image.tileCount == 3);
        CHECK(image.grid.x == 2);
        CHECK(image.grid.y == 2);
        struct Expected {
            PrStringView location;
            PrUVec2 cell;
        };
        const Expected expected[3] = {
            {"/assets/textures/t.1001.png", {0, 1}},
            {"/assets/textures/t.1002.png", {1, 1}},
            {"/assets/textures/t.1011.png", {0, 0}},
        };
        for (uint32_t i = 0; i < 3; ++i) {
            const PrModelSourceTile& tile = info->tiles[image.firstTile + i];
            CHECK(tile.location == expected[i].location);
            CHECK(tile.cell.x == expected[i].cell.x);
            CHECK(tile.cell.y == expected[i].cell.y);
        }
        // The middle of each tile maps to the middle of its cell.
        const PrModelSourceInput* input = textureInputOf(u);
        PrVec2 right = prAffine2MapPoint(input->transform, {1.5f, 1 - 0.5f});
        CHECK(right.x == doctest::Approx(0.75f));
        CHECK(right.y == doctest::Approx(0.75f));
        PrVec2 top = prAffine2MapPoint(input->transform, {0.5f, 1 - 1.5f});
        CHECK(top.x == doctest::Approx(0.25f));
        CHECK(top.y == doctest::Approx(0.25f));
        // The grid clamps at its edges: no tile repeats.
        const PrModelSourceTexture& texture = info->textures[input->texture];
        CHECK(texture.sampler.wrap[0] == PrModelWrap_Clamp);
        CHECK(texture.sampler.wrap[1] == PrModelWrap_Clamp);
    }
}

TEST_CASE("a quad whose coordinates span two UDIM tiles of different extents shows each tile's color") {
    onEachDevice([](Fixture& f) {
        // Tile 1001 is 4 by 4 texels of red, and tile 1002 is 1 by 1 of green. The quad's s runs from 0 to 2 across it,
        // so its left half reads tile 1001 and its right half tile 1002.
        ModelCodecs codecs;
        UsdModel u;
        uint8_t red[64];
        for (uint32_t i = 0; i < 16; ++i) {
            const uint8_t texel[4] = {255, 0, 0, 255};
            prMemCopy(red + i * 4, texel, 4);
        }
        const uint8_t green[4] = {0, 255, 0, 255};
        u.files.push(ModelFile{String("/assets/textures/t.1001.png"), codecs.png({4, 4}, red)});
        u.files.push(ModelFile{String("/assets/textures/t.1002.png"), codecs.png({1, 1}, green)});
        u.open(udimStage("textures/t.<UDIM>.png", "(0, 0), (2, 0), (2, 1), (0, 1)"), codecs.textures);
        prModelPopulate(u.model, f.render);
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
        prModelWait(u.model);
        prModelUpdate(u.model);
        CHECK(prModelImageInfo(u.model, 0).load == PrModelLoad_Ready);
        Image image = f.view(frontView(scene));
        // The emission alone, which no light changes.
        CHECK(near(image.at(kCenter / 2, kCenter), {1, 0, 0}, 0.02f));
        CHECK(near(image.at(kCenter + kCenter / 2, kCenter), {0, 1, 0}, 0.02f));
        prModelPlacementDestroy(placement);
        prModelPopulate(u.model, nullptr);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a mesh of the Catmull-Clark scheme is refined at its limit, as its options and creases say") {
    // The cube of side 2 about the origin, of the schema's default scheme, whose top loop of edges is infinitely sharp
    // in the second mesh. Its texture coordinates are face-varying, a square on each face.
    auto stage = [](bool creased) {
        String body("(\n metersPerUnit = 1\n)\ndef Mesh \"Cube\" {\n"
            " point3f[] points = [(-1, -1, -1), (1, -1, -1), (-1, 1, -1), (1, 1, -1), (-1, -1, 1), (1, -1, 1),"
            " (-1, 1, 1), (1, 1, 1)]\n int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]\n"
            " int[] faceVertexIndices = [0, 2, 3, 1, 4, 5, 7, 6, 0, 1, 5, 4, 2, 6, 7, 3, 0, 4, 6, 2, 1, 3, 7, 5]\n"
            " texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (\n interpolation = \"faceVarying\"\n )\n"
            " int[] primvars:st:indices = [0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3]\n");
        if (creased)
            body.append(" int[] creaseIndices = [2, 6, 7, 3, 2]\n int[] creaseLengths = [5]\n"
                " float[] creaseSharpnesses = [10]\n");
        body.append("}\n");
        return body;
    };
    const PrStringView names[1] = {"st"};
    PrModelMeshRequest request{.streams = names, .streamCount = 1};
    {
        // Two levels by default: 6 faces of 4 corners make 24 quads at the first level and 96 at the second. The cube's
        // corner (1, 1, 1) has its limit at (1/2, 1/2, 1/2) (Halstead, Kass and DeRose).
        UsdModel u;
        u.open(stage(false));
        PrModelSource* source = u.source({});
        PrModelMeshData data{};
        REQUIRE(prModelSourceMeshRead(source, 0, &request, &data) == PrStatus_Ok);
        CHECK(data.triangleCount == 192);
        CHECK(data.vertexCount == 384);
        uint32_t corners = 0;
        float extent = 0;
        for (uint32_t v = 0; v < data.vertexCount; ++v) {
            const float* p = data.positions + v * 3;
            corners += prF32Abs(p[0] - 0.5f) < 1e-5f && prF32Abs(p[1] - 0.5f) < 1e-5f && prF32Abs(p[2] - 0.5f) < 1e-5f;
            extent = prF32Max(extent, prF32Max(prF32Abs(p[0]), prF32Max(prF32Abs(p[1]), prF32Abs(p[2]))));
        }
        CHECK(corners == 3);
        CHECK(extent < 1);
        // Each face's square of coordinates keeps its corners (CornersPlus1), so a vertex at a corner of the square has
        // v of 0 or 1 down the image.
        REQUIRE(data.streams[0] != nullptr);
        CHECK(data.streamWidths[0] == 2);
        for (uint32_t v = 0; v < data.vertexCount; ++v) {
            CHECK(data.streams[0][v * 2] >= -1e-5f);
            CHECK(data.streams[0][v * 2] <= 1 + 1e-5f);
        }
        CHECK_FALSE(prModelHasDiagnostic(u.model, "subdivision"));
        prModelMeshDataReset(&data);
        prModelSourceDestroy(source);
    }
    {
        // A limit of 60 triangles allows the first level, of 48, and not the second.
        UsdModel u;
        u.open(stage(false));
        PrModelUsdOptions options = prModelUsdOptionsDefault();
        options.open = UsdModel::open;
        options.openContext = &u;
        options.subdivision.maxTriangles = 60;
        PrModelSource* source = prModelUsdSourceCreate(u.stage, &options);
        PrModelMeshData data{};
        REQUIRE(prModelSourceMeshRead(source, 0, &request, &data) == PrStatus_Ok);
        CHECK(data.triangleCount == 48);
        const PrModelSourceInfo* info = prModelSourceInfo(source);
        bool limited = false;
        for (uint32_t i = 0; i < info->diagnosticCount; ++i)
            limited = limited || info->diagnostics[i].feature == "subdivision-limit";
        CHECK(limited);
        prModelMeshDataReset(&data);
        prModelSourceDestroy(source);
    }
    {
        // The infinitely sharp loop keeps the top face in the plane y = 1.
        UsdModel u;
        u.open(stage(true));
        PrModelSource* source = u.source({});
        PrModelMeshData data{};
        REQUIRE(prModelSourceMeshRead(source, 0, &request, &data) == PrStatus_Ok);
        uint32_t top = 0;
        for (uint32_t v = 0; v < data.vertexCount; ++v)
            top += prF32Abs(data.positions[v * 3 + 1] - 1) < 1e-5f ? 1 : 0;
        // The top face's 16 quads at the second level, four corners each, and the 16 quads of the sides along the loop,
        // two corners each.
        CHECK(top == 64 + 32);
        prModelMeshDataReset(&data);
        prModelSourceDestroy(source);
    }
}

TEST_CASE("a camera and a light of the stage are the model's") {
    UsdModel u;
    u.open("(\n metersPerUnit = 0.01\n)\ndef Camera \"Shot\" {\n float focalLength = 25\n float verticalAperture = 50\n"
        " float horizontalAperture = 100\n float2 clippingRange = (10, 10000)\n}\n"
        "def SphereLight \"Bulb\" {\n float inputs:intensity = 4\n bool inputs:normalize = 1\n"
        " color3f inputs:color = (1, 0.5, 0)\n}\ndef DistantLight \"Sun\" {\n float inputs:intensity = 2\n}\n");
    REQUIRE(prModelCameraCount(u.model) == 1);
    CHECK(prModelCameraNode(u.model, 0) == u.node("/Shot"));
    REQUIRE(prModelLightCount(u.model) == 2);
    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    // A focal length of half the vertical aperture sees 90 degrees from the bottom to the top.
    PrCamera camera = prModelPlacementCamera(placement, 0, 2);
    PrMatrix4 expected = prMatrix4PerspectiveProjection(3.14159265f / 2, 2, 0.1f);
    CHECK(camera.projection.m[0][0] == doctest::Approx(expected.m[0][0]));
    CHECK(camera.projection.m[1][1] == doctest::Approx(expected.m[1][1]));
    PrRenderLightDesc bulb = prModelPlacementLight(placement, 0);
    CHECK(bulb.kind == PrRenderLightKind_Sphere);
    CHECK(bulb.color.y == 0.5f);
    // The default radius of 0.5 cm, in meters.
    CHECK(bulb.radius == doctest::Approx(0.005));
    // A light that normalizes its size divides its luminance by its area in square centimeters, the stage's unit: 4
    // nits over 4 pi 0.5^2 cm^2.
    CHECK(bulb.intensity == doctest::Approx(4 / kPrF64Pi));
    PrRenderLightDesc sun = prModelPlacementLight(placement, 1);
    CHECK(sun.kind == PrRenderLightKind_Directional);
    CHECK(sun.intensity == 2);
    prModelPlacementDestroy(placement);
}

TEST_CASE("a stage reports its dome, its lights and a preview surface that emits") {
    UsdModel u;
    u.open("(\n metersPerUnit = 1\n)\ndef DomeLight \"Dome\" {\n}\ndef DistantLight \"Sun\" {\n}\n"
        "def Material \"Glow\" {\n token outputs:surface.connect = </Glow/S.outputs:surface>\n def Shader \"S\" {\n"
        " uniform token info:id = \"UsdPreviewSurface\"\n color3f inputs:emissiveColor = (0, 2, 0)\n"
        " token outputs:surface\n }\n}\n"
        "def Mesh \"M\" {\n rel material:binding = </Glow>\n point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0)]\n"
        " int[] faceVertexCounts = [3]\n int[] faceVertexIndices = [0, 1, 2]\n}\n");
    CHECK(prModelLighting(u.model) ==
        (PrModelLightingFlag_Lights | PrModelLightingFlag_Environment | PrModelLightingFlag_Emission));
    // A mesh without a material emits nothing.
    UsdModel plain;
    plain.open("(\n metersPerUnit = 1\n)\ndef Mesh \"M\" {\n point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0)]\n"
        " int[] faceVertexCounts = [3]\n int[] faceVertexIndices = [0, 1, 2]\n}\n");
    CHECK(prModelLighting(plain.model) == 0);
}

TEST_CASE("a skeleton and a light of a kind that the source lacks are named by diagnostics") {
    UsdModel u;
    String body("(\n metersPerUnit = 1\n)\ndef SkelRoot \"Rig\" {\n def Skeleton \"Skel\" {\n }\n"
        " def Mesh \"Skin\" {\n");
    body.append(kQuad).append(" }\n}\ndef PortalLight \"Window\" {\n}\n");
    u.open(body);
    CHECK(prModelHasDiagnostic(u.model, "skeletons"));
    CHECK(prModelHasDiagnostic(u.model, "lights"));
    CHECK(prModelLightCount(u.model) == 0);
    // The skinned mesh draws as it is authored.
    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    PrModelPick pick{};
    REQUIRE(prModelPlacementPick(placement, PrMeshRay{{0, 0, 1}, 0, {0, 0, -1}, 10}, &pick));
    CHECK(pick.node == u.node("/Rig/Skin"));
    prModelPlacementDestroy(placement);
}

TEST_CASE("a light's intensity keeps its photometric unit: a distant light's fallback is 50,000 lux") {
    UsdModel u;
    u.open("(\n metersPerUnit = 1\n)\ndef DistantLight \"Sun\" {\n}\ndef SphereLight \"Bulb\" (\n prepend apiSchemas = [\"ShapingAPI\"]\n)\n{\n"
        " float inputs:intensity = 1000\n float inputs:radius = 0.1\n float inputs:shaping:cone:angle = 45\n}\n");
    REQUIRE(prModelLightCount(u.model) == 2);
    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    PrRenderLightDesc sun = prModelPlacementLight(placement, 0);
    CHECK(sun.kind == PrRenderLightKind_Directional);
    CHECK(sun.intensity == 50000);
    // A sphere of 1000 nits and a radius of 0.1 m keeps its luminance. Its shaping cone is not drawn, which a
    // diagnostic names.
    PrRenderLightDesc bulb = prModelPlacementLight(placement, 1);
    CHECK(bulb.kind == PrRenderLightKind_Sphere);
    CHECK(bulb.intensity == 1000);
    CHECK(bulb.radius == doctest::Approx(0.1));
    CHECK(prModelHasDiagnostic(u.model, "light-shaping"));
    CHECK(!prModelHasDiagnostic(u.model, "light-textures"));
    prModelPlacementDestroy(placement);
}

TEST_CASE("a sphere treated as a point is a point light, of the intensity of a normalized sphere") {
    UsdModel u;
    u.open("(\n metersPerUnit = 0.01\n)\ndef SphereLight \"Bulb\" (\n prepend apiSchemas = [\"ShapingAPI\"]\n)\n{\n"
        " float inputs:intensity = 400\n bool inputs:treatAsPoint = 1\n float inputs:shaping:cone:angle = 30\n}\n"
        "def RectLight \"Screen\" {\n asset inputs:texture:file = @screen.png@\n}\n");
    REQUIRE(prModelLightCount(u.model) == 2);
    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    // A normalized sphere of 400 nits shows a quarter of its area along any axis, in square centimeters: 400 * 1e-4 / 4
    // cd, within its cone. A point light has a cone, so the cone is drawn.
    PrRenderLightDesc bulb = prModelPlacementLight(placement, 0);
    CHECK(bulb.kind == PrRenderLightKind_Spot);
    CHECK(bulb.intensity == doctest::Approx(0.01));
    CHECK(bulb.radius == 0);
    CHECK(bulb.outerConeAngle == doctest::Approx(kPrF64Pi / 6));
    CHECK(!prModelHasDiagnostic(u.model, "light-shaping"));
    // A rectangle's texture is not drawn, which a diagnostic names.
    CHECK(prModelPlacementLight(placement, 1).kind == PrRenderLightKind_Rect);
    CHECK(prModelHasDiagnostic(u.model, "light-textures"));
    prModelPlacementDestroy(placement);
}

TEST_CASE("a light of an area keeps its shape and its luminance, as UsdLux defines them") {
    // A stage in centimeters. Each light's luminance is its intensity times 2 to its exposure (UsdLuxLightAPI). With
    // normalize, it is divided by the light's surface area in the stage's units, its transform's scale included.
    UsdModel u;
    u.open("(\n metersPerUnit = 0.01\n)\n"
        "def RectLight \"Panel\" {\n float inputs:width = 2\n float inputs:height = 2\n float inputs:intensity = 900\n"
        " float inputs:exposure = 5\n float3 xformOp:scale = (60, 75, 1)\n"
        " uniform token[] xformOpOrder = [\"xformOp:scale\"]\n}\n"
        "def RectLight \"Normalized\" {\n float inputs:width = 2\n float inputs:height = 2\n float inputs:intensity = 900\n"
        " float inputs:exposure = 5\n bool inputs:normalize = 1\n float3 xformOp:scale = (60, 75, 1)\n"
        " uniform token[] xformOpOrder = [\"xformOp:scale\"]\n}\n"
        "def SphereLight \"Bulb\" {\n float inputs:radius = 3\n float inputs:intensity = 400\n float inputs:exposure = 2\n"
        " bool inputs:normalize = 1\n}\n"
        "def DiskLight \"Disk\" {\n float inputs:radius = 10\n float inputs:intensity = 100\n}\n"
        "def CylinderLight \"Tube\" {\n float inputs:radius = 5\n float inputs:length = 20\n float inputs:intensity = 10\n"
        " bool inputs:normalize = 1\n}\n");
    REQUIRE(prModelLightCount(u.model) == 5);
    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    // 900 * 2^5 = 28800 nits, from 1.2 m by 1.5 m, which emits along -z.
    PrRenderLightDesc panel = prModelPlacementLight(placement, 0);
    CHECK(panel.kind == PrRenderLightKind_Rect);
    CHECK(panel.intensity == doctest::Approx(28800).epsilon(1e-5));
    CHECK(panel.axes[0].x == doctest::Approx(0.6));
    CHECK(panel.axes[1].y == doctest::Approx(0.75));
    CHECK(panel.direction.z == doctest::Approx(-1));
    // Normalized by 120 cm by 150 cm: 28800 / 18000 = 1.6 nits.
    CHECK(prModelPlacementLight(placement, 1).intensity == doctest::Approx(1.6).epsilon(1e-5));
    // 400 * 2^2 = 1600 nits over 4 pi 3^2 cm^2, of a radius of 0.03 m.
    PrRenderLightDesc bulb = prModelPlacementLight(placement, 2);
    CHECK(bulb.kind == PrRenderLightKind_Sphere);
    CHECK(bulb.intensity == doctest::Approx(1600 / (36 * kPrF64Pi)).epsilon(1e-5));
    CHECK(bulb.radius == doctest::Approx(0.03));
    // 100 nits, not normalized, of a radius of 0.1 m.
    PrRenderLightDesc disk = prModelPlacementLight(placement, 3);
    CHECK(disk.kind == PrRenderLightKind_Disk);
    CHECK(disk.intensity == doctest::Approx(100));
    CHECK(disk.axes[0].x == doctest::Approx(0.1));
    CHECK(disk.axes[1].y == doctest::Approx(0.1));
    // 10 nits over the side's 2 pi 5 20 cm^2: the ends do not emit. Its axis is along x, half of 0.2 m.
    PrRenderLightDesc tube = prModelPlacementLight(placement, 4);
    CHECK(tube.kind == PrRenderLightKind_Cylinder);
    CHECK(tube.intensity == doctest::Approx(10 / (200 * kPrF64Pi)).epsilon(1e-5));
    CHECK(tube.axes[0].x == doctest::Approx(0.1));
    CHECK(tube.radius == doctest::Approx(0.05));
    prModelPlacementDestroy(placement);
}

TEST_CASE("a stage's visibility, lights, cameras and material values that vary are tracks of its animation") {
    UsdModel u;
    String body(kSecond);
    body.append("def Xform \"Flicker\" {\n token visibility.timeSamples = {\n 0: \"inherited\",\n 12: \"invisible\",\n"
        " }\n def Mesh \"Quad\" {\n");
    body.append(kQuad).append(" }\n}\n"
        "def SphereLight \"Bulb\" {\n float inputs:intensity.timeSamples = {\n 0: 1,\n 24: 3,\n }\n}\n"
        "def Camera \"Shot\" {\n float focalLength.timeSamples = {\n 0: 25,\n 24: 50,\n }\n"
        " float verticalAperture = 50\n float horizontalAperture = 100\n}\n"
        "def Material \"Glow\" {\n token outputs:surface.connect = </Glow/S.outputs:surface>\n def Shader \"S\" {\n"
        " uniform token info:id = \"UsdPreviewSurface\"\n color3f inputs:emissiveColor.timeSamples = {\n"
        " 0: (0, 0, 0),\n 24: (0, 2, 0),\n }\n token outputs:surface\n }\n}\n"
        "def Mesh \"Lit\" {\n rel material:binding = </Glow>\n point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0)]\n"
        " int[] faceVertexCounts = [3]\n int[] faceVertexIndices = [0, 1, 2]\n"
        " uniform token subdivisionScheme = \"none\"\n}\n");
    u.open(body);
    CHECK(prModelDiagnosticCount(u.model) == 0);
    REQUIRE(prModelAnimationCount(u.model) == 1);
    CHECK(tracksOf(u.model, PrModelTrackTarget_Visible) == 1);
    CHECK(tracksOf(u.model, PrModelTrackTarget_LightIntensity) == 1);
    CHECK(tracksOf(u.model, PrModelTrackTarget_CameraYfov) == 1);
    CHECK(tracksOf(u.model, PrModelTrackTarget_Input) == 1);
    // Nothing that holds still has a track.
    CHECK(tracksOf(u.model, PrModelTrackTarget_Matrix) == 0);
    CHECK(tracksOf(u.model, PrModelTrackTarget_LightColor) == 0);
    CHECK(tracksOf(u.model, PrModelTrackTarget_CameraZfar) == 0);

    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    prModelPlacementSetAnimation(placement, 0, PrModelLoop_Once);
    PrModelPick pick{};
    PrMeshRay ray{{0, 0, 1}, 0, {0, 0, -1}, 10};
    REQUIRE(prModelPlacementPick(placement, ray, &pick));
    CHECK(pick.node == u.node("/Flicker/Quad"));
    float atStart = prModelPlacementLight(placement, 0).intensity;
    // A focal length of half the vertical aperture sees 90 degrees, and one of the aperture about 53.
    CHECK(prModelPlacementCamera(placement, 0, 2).projection.m[1][1] == doctest::Approx(1));
    prModelPlacementSetTime(placement, 1);
    CHECK(prModelPlacementCamera(placement, 0, 2).projection.m[1][1] == doctest::Approx(2));
    CHECK(prModelPlacementLight(placement, 0).intensity == doctest::Approx(atStart * 3));
    // The quad is invisible from the half second, so the ray meets the triangle behind it, or nothing.
    CHECK((!prModelPlacementPick(placement, ray, &pick) || pick.node != u.node("/Flicker/Quad")));
    prModelPlacementDestroy(placement);
}

TEST_CASE("a value that varies and that no track holds is reified at the start, and a diagnostic names it") {
    UsdModel u;
    String body(kSecond);
    body.append("def Mesh \"Wave\" {\n point3f[] points.timeSamples = {\n 0: [(0, 0, 0), (1, 0, 0), (1, 1, 0)],\n"
        " 24: [(0, 0, 0), (2, 0, 0), (2, 2, 0)],\n }\n int[] faceVertexCounts = [3]\n int[] faceVertexIndices = [0, 1, 2]\n"
        " uniform token subdivisionScheme = \"none\"\n}\n");
    u.open(body);
    CHECK(prModelHasDiagnostic(u.model, "mesh-animation"));
    CHECK(prModelAnimationCount(u.model) == 0);
    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    PrBox3 box{};
    REQUIRE(prModelPlacementBounds(placement, &box));
    checkBox(box, {0, 0, 0}, {1, 1, 0});
    prModelPlacementDestroy(placement);

    // A stage that states no time codes is reified at its start, which a context of no time range keeps.
    UsdModel still;
    still.open("(\n metersPerUnit = 1\n)\ndef Xform \"Mover\" {\n double3 xformOp:translate.timeSamples = {\n"
        " 0: (0, 0, 0),\n 48: (8, 0, 0),\n }\n uniform token[] xformOpOrder = [\"xformOp:translate\"]\n}\n");
    CHECK(prModelHasDiagnostic(still.model, "time-range"));
    CHECK(prModelAnimationCount(still.model) == 0);
}

TEST_CASE("a source's context chooses the time codes, the purposes and the variants that it reifies") {
    String body("(\n metersPerUnit = 1\n startTimeCode = 0\n endTimeCode = 48\n timeCodesPerSecond = 24\n)\n"
        "def Xform \"Mover\" (\n variants = { string size = \"small\" }\n prepend variantSets = \"size\"\n) {\n"
        " double3 xformOp:translate.timeSamples = {\n 0: (0, 0, 0),\n 48: (8, 0, 0),\n }\n"
        " uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
        " variantSet \"size\" = {\n \"small\" { def Xform \"Small\" {} }\n \"big\" { def Xform \"Big\" {} }\n }\n"
        " def Xform \"Full\" {\n uniform token purpose = \"render\"\n }\n"
        " def Xform \"Preview\" {\n uniform token purpose = \"proxy\"\n }\n"
        " def Xform \"Guide\" {\n uniform token purpose = \"guide\"\n }\n}\n");
    {
        UsdModel u;
        u.open(body);
        CHECK(prModelAnimationDuration(u.model, 0) == doctest::Approx(2));
        CHECK(prModelNodeFromAddress(u.model, "/Mover/Small") != kPrModelNodeNone);
        CHECK(prModelNodeFromAddress(u.model, "/Mover/Full") != kPrModelNodeNone);
        CHECK(prModelNodeFromAddress(u.model, "/Mover/Preview") == kPrModelNodeNone);
        CHECK(prModelNodeFromAddress(u.model, "/Mover/Guide") == kPrModelNodeNone);
    }
    // The second half second of the stage, its preview and its guides, in its big variant.
    const PrUsdPrimVariantSelection big{"/Mover", "size", "big"};
    PrModelUsdContext context{
        .variantSelectionCount = 1,
        .variantSelections = &big,
        .proxy = true,
        .guides = true,
        .hasTimeRange = true,
        .startTimeCode = 24,
        .endTimeCode = 36,
    };
    UsdModel u;
    u.open(body, nullptr, context);
    CHECK(prModelDiagnosticCount(u.model) == 0);
    CHECK(prModelNodeFromAddress(u.model, "/Mover/Big") != kPrModelNodeNone);
    CHECK(prModelNodeFromAddress(u.model, "/Mover/Small") == kPrModelNodeNone);
    CHECK(prModelNodeFromAddress(u.model, "/Mover/Full") == kPrModelNodeNone);
    CHECK(prModelNodeFromAddress(u.model, "/Mover/Preview") != kPrModelNodeNone);
    CHECK(prModelNodeFromAddress(u.model, "/Mover/Guide") != kPrModelNodeNone);
    REQUIRE(prModelAnimationCount(u.model) == 1);
    CHECK(prModelAnimationDuration(u.model, 0) == doctest::Approx(0.5));
    PrModelPlacementDesc desc = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
    uint32_t mover = u.node("/Mover");
    CHECK(prModelPlacementNodeWorld(placement, mover).m[0][3] == doctest::Approx(4));
    prModelPlacementSetAnimation(placement, 0, PrModelLoop_Once);
    prModelPlacementSetTime(placement, 0.5f);
    CHECK(prModelPlacementNodeWorld(placement, mover).m[0][3] == doctest::Approx(6));
    prModelPlacementDestroy(placement);
    // A source of the stage in a context whose selections the stage was not composed with says so.
    const PrUsdPrimVariantSelection small{"/Mover", "size", "small"};
    PrModelUsdContext other{.variantSelectionCount = 1, .variantSelections = &small};
    PrModel* mismatched = prModelCreate(u.source(other), nullptr);
    CHECK(prModelHasDiagnostic(mismatched, "variant-selections"));
    prModelDestroy(mismatched);
}

TEST_CASE("a source of the same stage in the same context has the same description and the same meshes") {
    UsdModel u;
    String body(kSecond);
    body.append("def Xform \"Mover\" {\n double3 xformOp:translate.timeSamples = {\n 0: (0, 0, 0),\n 24: (8, 0, 0),\n"
        " }\n uniform token[] xformOpOrder = [\"xformOp:translate\"]\n def Sphere \"Ball\" {\n }\n"
        " def Mesh \"Quad\" {\n");
    body.append(kQuad).append(" }\n}\ndef SphereLight \"Bulb\" {\n float inputs:intensity.timeSamples = {\n 0: 1,\n"
        " 24: 3,\n }\n}\n");
    u.open(body);
    String first = u.described({});
    CHECK(first.count() > 0);
    CHECK(u.described({}) == first);
    PrModelUsdContext later{.hasTimeRange = true, .startTimeCode = 12, .endTimeCode = 24};
    String moved = u.described(later);
    CHECK(moved != first);
    CHECK(u.described(later) == moved);
}

TEST_SUITE_BEGIN("model usd" * doctest::skip(!gpuTests()));

TEST_CASE("a primitive variable that a preview surface reads into its emissive color draws at each vertex") {
    onEachDevice([](Fixture& f) {
        UsdModel u;
        // The quad glows red at its bottom and green at its top, and reflects nothing.
        String body("(\n metersPerUnit = 1\n)\ndef Material \"Glow\" {\n"
            " token outputs:surface.connect = </Glow/S.outputs:surface>\n def Shader \"S\" {\n"
            " uniform token info:id = \"UsdPreviewSurface\"\n color3f inputs:emissiveColor.connect = </Glow/R.outputs:result>\n"
            " color3f inputs:diffuseColor = (0, 0, 0)\n token outputs:surface\n }\n def Shader \"R\" {\n"
            " uniform token info:id = \"UsdPrimvarReader_float3\"\n string inputs:varname = \"glow\"\n"
            " float3 outputs:result\n }\n}\n"
            "def Mesh \"Quad\" {\n rel material:binding = </Glow>\n"
            " color3f[] primvars:glow = [(1, 0, 0), (1, 0, 0), (0, 1, 0), (0, 1, 0)] (\n interpolation = \"vertex\"\n )\n");
        body.append(kQuad).append("}\n");
        u.open(body);
        prModelPopulate(u.model, f.render);
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
        prModelWait(u.model);
        prModelUpdate(u.model);
        CHECK(prModelIsLoaded(u.model));
        // The renderer's preview type declares an attribute for the emissive color, so nothing of the wiring is lost.
        CHECK(!prModelHasDiagnostic(u.model, "attribute-inputs"));
        // The attribute is optional, and the material binds it, so the mesh carries it.
        CHECK(carriesEmissiveColor(u.model));
        Image image = f.view(frontView(scene));
        const float* top = image.at(kCenter, 4);
        const float* bottom = image.at(kCenter, kExtent.y - 4);
        CAPTURE(top[0]);
        CAPTURE(top[1]);
        CAPTURE(bottom[0]);
        CAPTURE(bottom[1]);
        CHECK(top[1] > 0.8f);
        CHECK(top[0] < 0.2f);
        CHECK(bottom[0] > 0.8f);
        CHECK(bottom[1] < 0.2f);
        prModelPlacementDestroy(placement);
        prModelPopulate(u.model, nullptr);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a preview surface whose emissive color no primitive variable gives draws its mesh without the attribute") {
    onEachDevice([](Fixture& f) {
        UsdModel u;
        // The quad glows an even blue, which a value gives, and reflects nothing.
        String body("(\n metersPerUnit = 1\n)\ndef Material \"Glow\" {\n"
            " token outputs:surface.connect = </Glow/S.outputs:surface>\n def Shader \"S\" {\n"
            " uniform token info:id = \"UsdPreviewSurface\"\n color3f inputs:emissiveColor = (0, 0, 1)\n"
            " color3f inputs:diffuseColor = (0, 0, 0)\n token outputs:surface\n }\n}\n"
            "def Mesh \"Quad\" {\n rel material:binding = </Glow>\n");
        body.append(kQuad).append("}\n");
        u.open(body);
        prModelPopulate(u.model, f.render);
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
        prModelWait(u.model);
        prModelUpdate(u.model);
        CHECK(prModelIsLoaded(u.model));
        // The mesh carries the layout of the Khronos types alone, which the preview type's variant without the
        // attribute shares, and that variant reads the attribute as its value where a vertex lacks it, which is white.
        CHECK(!carriesEmissiveColor(u.model));
        const PrRenderShaderSet* set = prRenderShaderSet(f.render);
        const Model* m = reinterpret_cast<const Model*>(u.model);
        REQUIRE(m->layouts.count == 1);
        CHECK(m->layouts.data[0] == prRenderMaterialTypeLayout(set, prRenderMaterialTypeFromName(set, "KhronosPbr"), 0));
        Image image = f.view(frontView(scene));
        const float* top = image.at(kCenter, 4);
        const float* bottom = image.at(kCenter, kExtent.y - 4);
        CHECK(top[2] > 0.8f);
        CHECK(bottom[2] > 0.8f);
        CHECK(top[0] < 0.2f);
        prModelPlacementDestroy(placement);
        prModelPopulate(u.model, nullptr);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a preview surface's texture, in a file beside its layer, shows upright on its quad") {
    onEachDevice([](Fixture& f) {
        ModelCodecs codecs;
        UsdModel u;
        // The image's top half is red and its bottom half green, so an image upright on the quad is red above.
        const uint8_t texels[32] = {
            255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 0, 255, 0, 255, 0, 255, 0,
            255, 0, 255, 0, 255, 0, 255, 0, 255,
        };
        u.files.push(ModelFile{String("/assets/textures/halves.png"), codecs.png({2, 4}, texels)});
        String body("(\n metersPerUnit = 1\n)\ndef Material \"Lit\" {\n"
            " token outputs:surface.connect = </Lit/S.outputs:surface>\n def Shader \"S\" {\n"
            " uniform token info:id = \"UsdPreviewSurface\"\n color3f inputs:emissiveColor.connect = </Lit/T.outputs:rgb>\n"
            " color3f inputs:diffuseColor = (0, 0, 0)\n token outputs:surface\n }\n def Shader \"T\" {\n"
            " uniform token info:id = \"UsdUVTexture\"\n asset inputs:file = @textures/halves.png@\n"
            " token inputs:sourceColorSpace = \"raw\"\n float2 inputs:st.connect = </Lit/R.outputs:result>\n"
            " float3 outputs:rgb\n }\n def Shader \"R\" {\n uniform token info:id = \"UsdPrimvarReader_float2\"\n"
            " string inputs:varname = \"st\"\n float2 outputs:result\n }\n}\n"
            "def Mesh \"Quad\" {\n rel material:binding = </Lit>\n");
        body.append(kQuad).append("}\n");
        u.open(body, codecs.textures);
        prModelPopulate(u.model, f.render);
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
        prModelWait(u.model);
        prModelUpdate(u.model);
        CHECK(prModelIsLoaded(u.model));
        CHECK(prModelImageInfo(u.model, 0).load == PrModelLoad_Ready);
        CHECK(prModelMeshInfo(u.model, 0).load == PrModelLoad_Ready);
        Image image = f.view(frontView(scene));
        // The emission alone, which no light changes: red above the middle, and green below it.
        CHECK(near(image.at(kCenter, 8), {1, 0, 0}, 0.02f));
        const float* low = image.at(kCenter, kExtent.y - 8);
        CAPTURE(low[0]);
        CAPTURE(low[1]);
        CAPTURE(low[2]);
        CHECK(near(low, {0, 1, 0}, 0.02f));
        prModelPlacementDestroy(placement);
        prModelPopulate(u.model, nullptr);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a color texture that declares ACEScg loads as one that declares linear values") {
    onEachDevice([](Fixture& f) {
        ModelCodecs codecs;
        uint8_t texels[4 * 4 * 4];
        for (uint32_t i = 0; i < sizeof(texels); ++i)
            texels[i] = uint8_t(i * 5);
        // The texture's file names its color space, or its shader reads it raw.
        const PrStringView kSpaces[2] = {
            "asset inputs:file = @textures/color.png@ (\n colorSpace = \"acescg\"\n)\n",
            "asset inputs:file = @textures/color.png@\n token inputs:sourceColorSpace = \"raw\"\n",
        };
        uint64_t bytes[2] = {};
        Image images[2];
        for (uint32_t i = 0; i < 2; ++i) {
            UsdModel u;
            u.files.push(ModelFile{String("/assets/textures/color.png"), codecs.png({4, 4}, texels)});
            String body("(\n metersPerUnit = 1\n)\ndef Material \"Lit\" {\n"
                " token outputs:surface.connect = </Lit/S.outputs:surface>\n def Shader \"S\" {\n"
                " uniform token info:id = \"UsdPreviewSurface\"\n color3f inputs:diffuseColor.connect = </Lit/T.outputs:rgb>\n"
                " token outputs:surface\n }\n def Shader \"T\" {\n uniform token info:id = \"UsdUVTexture\"\n ");
            body.append(kSpaces[i]).append(" float3 outputs:rgb\n }\n}\ndef Mesh \"Quad\" {\n rel material:binding = </Lit>\n");
            body.append(kQuad).append("}\n");
            u.open(body, codecs.textures);
            CHECK(prModelDiagnosticCount(u.model) == 0);
            const PrModelSourceInfo& info = *prModelSourceInfo(prModelSource(u.model));
            REQUIRE(info.textureCount == 1);
            // The texture is read as the values that it stores: the color input samples it through the plain form.
            CHECK(info.textures[0].color == PrModelTextureColor_Data);
            prModelPopulate(u.model, f.render);
            CHECK(prModelDiagnosticCount(u.model) == 0);
            PrRenderScene scene = prRenderSceneCreate(f.render);
            PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
            PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
            prModelWait(u.model);
            prModelUpdate(u.model);
            CHECK(prModelImageInfo(u.model, 0).load == PrModelLoad_Ready);
            bytes[i] = prModelProgress(u.model).textureBytes;
            images[i] = f.view(frontView(scene));
            prModelPlacementDestroy(placement);
            prModelPopulate(u.model, nullptr);
            prRenderSceneDestroy(f.render, scene);
        }
        // Both realize as one texture would: of the same size, and drawn alike.
        CHECK(bytes[0] != 0);
        CHECK(bytes[0] == bytes[1]);
        const float* first = images[0].at(kCenter, kExtent.y / 2);
        const float* second = images[1].at(kCenter, kExtent.y / 2);
        CHECK(near(first, {second[0], second[1], second[2]}, 1e-6f));
    });
}

// A MaterialX document whose surface emits an image beside it, halved by a multiply node, and reflects nothing.
constexpr PrStringView kGlowLook = R"(<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709">
  <nodegraph name="NG_glow">
    <image name="halves" type="color3">
      <input name="file" type="filename" value="textures/halves.png" />
    </image>
    <multiply name="dimmed" type="color3">
      <input name="in1" type="color3" nodename="halves" />
      <input name="in2" type="float" value="0.5" />
    </multiply>
    <output name="out" type="color3" nodename="dimmed" />
  </nodegraph>
  <open_pbr_surface name="SR_glow" type="surfaceshader">
    <input name="base_weight" type="float" value="0" />
    <input name="specular_weight" type="float" value="0" />
    <input name="emission_luminance" type="float" value="1" />
    <input name="emission_color" type="color3" nodegraph="NG_glow" output="out" />
  </open_pbr_surface>
  <surfacematerial name="Glow" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR_glow" />
  </surfacematerial>
</materialx>
)";

TEST_CASE("a MaterialX surface draws as OpenPBR, or as the preview surface where the renderer has no OpenPBR") {
    // `diagnostics` is the number of the model's diagnostics: a renderer without an OpenPBR type reports one.
    auto check = [](Fixture& f, uint32_t diagnostics) {
        ModelCodecs codecs;
        UsdModel u;
        // The image's top half is red and its bottom half green.
        const uint8_t texels[32] = {
            255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 0, 255, 0, 255, 0, 255, 0,
            255, 0, 255, 0, 255, 0, 255, 0, 255,
        };
        u.files.push(ModelFile{String("/assets/textures/halves.png"), codecs.png({2, 4}, texels)});
        Array<uint8_t> look;
        look.append(Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kGlowLook.data), kGlowLook.size));
        u.files.push(ModelFile{String("/assets/look.mtlx"), static_cast<Array<uint8_t>&&>(look)});
        String body("(\n metersPerUnit = 1\n)\ndef Scope \"Looks\" (\n references = @./look.mtlx@</MaterialX/Materials>\n"
            ")\n{\n}\ndef Mesh \"Quad\" {\n rel material:binding = </Looks/Glow>\n");
        body.append(kQuad).append("}\n");
        u.open(body, codecs.textures);
        CHECK(prModelDiagnosticCount(u.model) == 0);
        const PrModelSourceInfo& info = *prModelSourceInfo(prModelSource(u.model));
        REQUIRE(info.imageCount == 1);
        CHECK(info.images[0].location == "/assets/textures/halves.png");
        prModelPopulate(u.model, f.render);
        CHECK(prModelDiagnosticCount(u.model) == diagnostics);
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
        prModelWait(u.model);
        prModelUpdate(u.model);
        CHECK(prModelIsLoaded(u.model));
        Image image = f.view(frontView(scene));
        // Half of the image's emission, upright: red above the middle, and green below it.
        CHECK(near(image.at(kCenter, 8), {0.5f, 0, 0}, 0.02f));
        CHECK(near(image.at(kCenter, kExtent.y - 8), {0, 0.5f, 0}, 0.02f));
        prModelPlacementDestroy(placement);
        prModelPopulate(u.model, nullptr);
        prRenderSceneDestroy(f.render, scene);
    };
    onEachDevice([&](Fixture& f) { check(f, 0); }, testOpenPbrFrameShaders());
    onEachDevice([&](Fixture& f) { check(f, 1); });
}

TEST_CASE("a dome light without a texture is an even environment of its color, intensity and exposure") {
    onEachDevice([](Fixture& f) {
        UsdModel u;
        u.open("(\n metersPerUnit = 1\n)\ndef DomeLight \"Dome\" {\n color3f inputs:color = (1, 0.5, 0.25)\n"
            " float inputs:intensity = 0.5\n float inputs:exposure = 1\n}\n");
        REQUIRE(prModelEnvironmentNode(u.model) == u.node("/Dome"));
        CHECK(prModelLightCount(u.model) == 0);
        prModelPopulate(u.model, f.render);
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
        prModelWait(u.model);
        PrRenderSceneEnvironment environment{};
        REQUIRE(prModelPlacementEnvironment(placement, &environment));
        CHECK(environment.scale == PrVec3{1, 0.5f, 0.25f});
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        prRenderSceneEnvironmentSet(update, &environment);
        prRenderUpdateCommit(update);
        checkColor(backgroundToward(f, scene, {0, 0, -1}), {1, 0.5f, 0.25f});
        checkColor(backgroundToward(f, scene, {0, 1, 0}), {1, 0.5f, 0.25f});
        // The scene's meter reads the dome: pi times its luminance on any plane.
        double luminance = 0.2126 + 0.7152 * 0.5 + 0.0722 * 0.25;
        CHECK(prRenderSceneIlluminance(f.render, scene, {0, 0, 0}) ==
            doctest::Approx(kPrF64Pi * luminance).epsilon(0.02));
        prModelPlacementDestroy(placement);
        prModelPopulate(u.model, nullptr);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a dome light's latlong texture is OpenEXR's map in the dome's frame, which its transform turns") {
    onEachDevice([](Fixture& f) {
        ModelCodecs codecs;
        // An image whose every pixel has the color of the axis nearest the direction that OpenEXR gives the pixel.
        constexpr PrUVec2 kSkyExtent{128, 64};
        Array<uint8_t> texels;
        for (uint32_t y = 0; y < kSkyExtent.y; ++y) {
            for (uint32_t x = 0; x < kSkyExtent.x; ++x) {
                PrVec3 color = kAxisColors[nearestAxis(latLongDirection(x, y, kSkyExtent))];
                const uint8_t pixel[4] = {uint8_t(color.x * 255), uint8_t(color.y * 255), uint8_t(color.z * 255), 255};
                texels.append(Span<const uint8_t>(pixel, 4));
            }
        }
        auto background = [&](PrStringView layer, PrStringView light, PrStringView turn, PrVec3 direction) {
            UsdModel u;
            u.files.push(ModelFile{String("/assets/sky.png"), codecs.png(kSkyExtent, texels.begin())});
            String body(layer);
            body.append("def ").append(light).append(" \"Dome\" {\n asset inputs:texture:file = @sky.png@\n"
                " token inputs:texture:format = \"latlong\"\n");
            body.append(turn).append("}\n");
            u.open(body, codecs.textures);
            prModelPopulate(u.model, f.render);
            PrRenderScene scene = prRenderSceneCreate(f.render);
            PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
            PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
            prModelWait(u.model);
            CHECK(prModelImageInfo(u.model, 0).load == PrModelLoad_Ready);
            PrRenderSceneEnvironment environment{};
            REQUIRE(prModelPlacementEnvironment(placement, &environment));
            PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
            prRenderSceneEnvironmentSet(update, &environment);
            prRenderUpdateCommit(update);
            PrVec3 color = backgroundToward(f, scene, direction);
            prModelPlacementDestroy(placement);
            prModelPopulate(u.model, nullptr);
            prRenderSceneDestroy(f.render, scene);
            return color;
        };
        const PrVec3 axes[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        PrStringView yUp = "(\n metersPerUnit = 1\n upAxis = \"Y\"\n)\n";
        for (uint32_t axis = 0; axis < 6; ++axis) {
            CAPTURE(axis);
            checkColor(background(yUp, "DomeLight", "", axes[axis]), kAxisColors[axis]);
        }
        // The dome of the OpenPBR Shader Playground's rig, turned by rotateXYZ(-21.9, -846.5, 5.3). The directions that
        // the dome's axes take in the world are the rows of the transform that OpenUSD 26.11 computes for it
        // (UsdGeomXformable::ComputeLocalToWorldTransform).
        PrStringView turned = " float3 xformOp:rotateXYZ = (-21.9, -846.5, 5.3)\n"
            " uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n";
        const PrVec3 rows[3] = {
            {-0.5922797f, -0.0549441f, 0.8038569f},
            {0.2128421f, 0.9515648f, 0.2218616f},
            {-0.7771119f, 0.3024988f, -0.5518981f},
        };
        for (uint32_t axis = 0; axis < 6; ++axis) {
            CAPTURE(axis);
            PrVec3 world = axis % 2 == 0 ? rows[axis / 2] : rows[axis / 2] * -1.0f;
            checkColor(background(yUp, "DomeLight", turned, world), kAxisColors[axis]);
        }
        // A DomeLight_1 on a stage whose up axis is z starts with its top pole along the stage's z, and longitude 0
        // along the stage's -y. The scene's +y is the stage's z, and its +z the stage's -y, so the dome lies in the
        // scene as a DomeLight on a stage whose up axis is y does.
        PrStringView zUp = "(\n metersPerUnit = 1\n upAxis = \"Z\"\n)\n";
        for (uint32_t axis = 0; axis < 6; ++axis) {
            CAPTURE(axis);
            checkColor(background(zUp, "DomeLight_1", "", axes[axis]), kAxisColors[axis]);
        }
        // A DomeLight on that stage keeps its top pole along the stage's y, which is the scene's -z.
        const PrVec3 zUpDomeAxes[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}, {0, -1, 0}};
        for (uint32_t axis = 0; axis < 6; ++axis) {
            CAPTURE(axis);
            checkColor(background(zUp, "DomeLight", "", zUpDomeAxes[axis]), kAxisColors[axis]);
        }
    });
}

// A MaterialX document of a white metal of Standard Surface whose dielectric reflects nothing.
constexpr PrStringView kMetalLook = R"(<?xml version="1.0"?>
<materialx version="1.38">
  <standard_surface name="SR_metal" type="surfaceshader">
    <input name="base" type="float" value="1" />
    <input name="base_color" type="color3" value="1, 1, 1" />
    <input name="specular" type="float" value="0" />
    <input name="specular_roughness" type="float" value="0.5" />
    <input name="metalness" type="float" value="1" />
  </standard_surface>
  <surfacematerial name="Metal" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR_metal" />
  </surfacematerial>
</materialx>
)";

TEST_CASE("Standard Surface's specular weight leaves its metal's reflection whole") {
    onEachDevice([](Fixture& f) {
        UsdModel u;
        Array<uint8_t> look;
        look.append(Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kMetalLook.data), kMetalLook.size));
        u.files.push(ModelFile{String("/assets/look.mtlx"), static_cast<Array<uint8_t>&&>(look)});
        String body("(\n metersPerUnit = 1\n)\ndef Scope \"Looks\" (\n references = @./look.mtlx@</MaterialX/Materials>\n"
            ")\n{\n}\ndef Mesh \"Quad\" {\n rel material:binding = </Looks/Metal>\n");
        body.append(kQuad).append("}\n");
        u.open(body);
        CHECK(prModelDiagnosticCount(u.model) == 0);
        prModelPopulate(u.model, f.render);
        CHECK(prModelDiagnosticCount(u.model) == 0);
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrRenderEnvironment environment = createEvenEnvironment(f, {1, 1, 1});
        setEnvironment(f, scene, environment);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
        prModelWait(u.model);
        prModelUpdate(u.model);
        Image image = f.view(frontView(scene));
        // A white metal in an even environment returns what it receives.
        const float* center = image.at(kCenter, kCenter);
        CAPTURE(center[0]);
        CHECK(near(center, {1, 1, 1}, 0.05f));
        prModelPlacementDestroy(placement);
        prModelPopulate(u.model, nullptr);
        prRenderSceneDestroy(f.render, scene);
        prRenderEnvironmentDestroy(f.render, environment);
    }, testOpenPbrFrameShaders());
}

// The primitive variables of a quad that the readers of the tests read, constant over it: a glow and its power, and a
// display color.
constexpr PrStringView kQuadGlow = " color3f[] primvars:glow = [(0.5, 0.25, 1)] (\n interpolation = \"constant\"\n )\n"
    " float[] primvars:power = [0.5] (\n interpolation = \"constant\"\n )\n";
constexpr PrStringView kQuadDisplay =
    " color3f[] primvars:displayColor = [(0.25, 0.5, 1)] (\n interpolation = \"constant\"\n )\n";

TEST_CASE("a preview surface's input reads a primitive variable of its mesh through a reader") {
    onEachDevice([](Fixture& f) {
        UsdModel u;
        String body("(\n metersPerUnit = 1\n)\ndef Material \"Lit\" {\n"
            " token outputs:surface.connect = </Lit/S.outputs:surface>\n def Shader \"S\" {\n"
            " uniform token info:id = \"UsdPreviewSurface\"\n color3f inputs:diffuseColor = (0, 0, 0)\n"
            " color3f inputs:specularColor = (0, 0, 0)\n int inputs:useSpecularWorkflow = 1\n"
            " color3f inputs:emissiveColor.connect = </Lit/R.outputs:result>\n token outputs:surface\n }\n"
            " def Shader \"R\" {\n uniform token info:id = \"UsdPrimvarReader_float3\"\n string inputs:varname = \"glow\"\n"
            " float3 outputs:result\n }\n}\ndef Mesh \"Quad\" {\n rel material:binding = </Lit>\n");
        body.append(kQuad).append(kQuadGlow).append("}\n");
        u.open(body);
        PrVec3 color = quadCenter(f, u);
        CHECK(prModelDiagnosticCount(u.model) == 0);
        CHECK(color.x == doctest::Approx(0.5).epsilon(0.03));
        CHECK(color.y == doctest::Approx(0.25).epsilon(0.03));
        CHECK(color.z == doctest::Approx(1).epsilon(0.03));
    });
}

// A MaterialX document whose emission is a primitive variable's color times another's scalar.
constexpr PrStringView kGlowVariableLook = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <nodegraph name="NG">
    <geompropvalue name="glow" type="color3">
      <input name="geomprop" type="string" value="glow" />
    </geompropvalue>
    <geompropvalue name="power" type="float">
      <input name="geomprop" type="string" value="power" />
    </geompropvalue>
    <output name="glow_out" type="color3" nodename="glow" />
    <output name="power_out" type="float" nodename="power" />
  </nodegraph>
  <open_pbr_surface name="SR" type="surfaceshader">
    <input name="specular_weight" type="float" value="0" />
    <input name="base_color" type="color3" value="1, 1, 1" />
    <input name="emission_color" type="color3" nodegraph="NG" output="glow_out" />
    <input name="emission_luminance" type="float" nodegraph="NG" output="power_out" />
  </open_pbr_surface>
  <surfacematerial name="Look" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)";

// A MaterialX document whose base color is an image times the display color.
constexpr PrStringView kTintLook = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <nodegraph name="NG">
    <image name="white" type="color3">
      <input name="file" type="filename" value="white.png" />
    </image>
    <geompropvalue name="tint" type="color3">
      <input name="geomprop" type="string" value="displayColor" />
    </geompropvalue>
    <multiply name="tinted" type="color3">
      <input name="in1" type="color3" nodename="white" />
      <input name="in2" type="color3" nodename="tint" />
    </multiply>
    <output name="base_out" type="color3" nodename="tinted" />
  </nodegraph>
  <open_pbr_surface name="SR" type="surfaceshader">
    <input name="specular_weight" type="float" value="0" />
    <input name="base_color" type="color3" nodegraph="NG" output="base_out" />
  </open_pbr_surface>
  <surfacematerial name="Look" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="SR" />
  </surfacematerial>
</materialx>
)";

TEST_CASE("a MaterialX input reads a primitive variable of its mesh, or an image tinted by one") {
    // `diagnostics` is the number of the model's diagnostics: a renderer without an OpenPBR type reports one.
    auto check = [](Fixture& f, PrStringView document, uint32_t diagnostics) {
        ModelCodecs codecs;
        UsdModel u;
        const uint8_t white[16] = {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
        u.files.push(ModelFile{String("/assets/white.png"), codecs.png({2, 2}, white)});
        Array<uint8_t> look;
        look.append(Span<const uint8_t>(reinterpret_cast<const uint8_t*>(document.data), uint32_t(document.size)));
        u.files.push(ModelFile{String("/assets/look.mtlx"), static_cast<Array<uint8_t>&&>(look)});
        String body("(\n metersPerUnit = 1\n)\ndef Scope \"Looks\" (\n references = @./look.mtlx@</MaterialX/Materials>\n"
            ")\n{\n}\ndef Mesh \"Quad\" {\n rel material:binding = </Looks/Look>\n");
        body.append(kQuad).append(kQuadDisplay).append(kQuadGlow).append("}\n");
        u.open(body, codecs.textures);
        PrVec3 color = quadCenter(f, u);
        CHECK(prModelDiagnosticCount(u.model) == diagnostics);
        return color;
    };
    onEachDevice([&](Fixture& f) {
        // A white surface without gloss in an even light of 1 returns its base color, and emits the glow times the
        // power on top.
        PrVec3 glowing = check(f, kGlowVariableLook, 0);
        CHECK(glowing.x == doctest::Approx(1.25).epsilon(0.05));
        CHECK(glowing.y == doctest::Approx(1.125).epsilon(0.05));
        CHECK(glowing.z == doctest::Approx(1.5).epsilon(0.05));
        // The display color tints the image.
        PrVec3 tinted = check(f, kTintLook, 0);
        CHECK(tinted.x == doctest::Approx(0.25).epsilon(0.05));
        CHECK(tinted.y == doctest::Approx(0.5).epsilon(0.05));
        CHECK(tinted.z == doctest::Approx(1).epsilon(0.05));
    }, testOpenPbrFrameShaders());
    // A renderer without an OpenPBR type draws the material as a preview surface, which emits the same.
    onEachDevice([&](Fixture& f) {
        PrVec3 glowing = check(f, kGlowVariableLook, 1);
        CHECK(glowing.x == doctest::Approx(1.25).epsilon(0.05));
        CHECK(glowing.y == doctest::Approx(1.125).epsilon(0.05));
        CHECK(glowing.z == doctest::Approx(1.5).epsilon(0.05));
    });
}

TEST_CASE("Standard Surface's specular rotation turns its anisotropy's tangent by a fraction of a turn") {
    // MaterialX's brushed metal, under a sun that slants across a quad, with its rotation of the tangent set.
    Array<uint8_t> pinned = readFile(format("{}/standard_surface_metal_brushed.mtlx", PR_MATERIALX_DIR));
    String document(PrStringView{reinterpret_cast<const char*>(pinned.begin()), pinned.count()});
    auto render = [&](Fixture& f, PrStringView rotation) {
        UsdModel u;
        String turned;
        PrStringView authored = "<input name=\"specular_rotation\" type=\"float\" value=\"0.0\" />";
        size_t at = prStringFind(document, authored);
        REQUIRE(at != document.count());
        turned.append(PrStringView{document.data(), at});
        turned.append("<input name=\"specular_rotation\" type=\"float\" value=\"").append(rotation).append("\" />");
        turned.append(PrStringView{document.data() + at + authored.size, document.count() - at - authored.size});
        Array<uint8_t> look;
        look.append(Span<const uint8_t>(reinterpret_cast<const uint8_t*>(turned.data()), turned.count()));
        u.files.push(ModelFile{String("/assets/look.mtlx"), static_cast<Array<uint8_t>&&>(look)});
        String body("(\n metersPerUnit = 1\n)\ndef Scope \"Looks\" (\n references = @./look.mtlx@</MaterialX/Materials>\n"
            ")\n{\n}\ndef DistantLight \"Sun\" {\n float inputs:intensity = 1\n"
            " double3 xformOp:rotateXYZ = (-20, 40, 0)\n uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n}\n"
            "def Mesh \"Quad\" {\n rel material:binding = </Looks/Metal_Brushed>\n");
        body.append(kQuad).append("}\n");
        u.open(body);
        CHECK(prModelDiagnosticCount(u.model) == 0);
        prModelPopulate(u.model, f.render);
        CHECK(prModelDiagnosticCount(u.model) == 0);
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        PrModelPlacement* placement = prModelPlacementCreate(u.model, &desc);
        prModelWait(u.model);
        prModelUpdate(u.model);
        Image image = f.view(frontView(scene));
        prModelPlacementDestroy(placement);
        prModelPopulate(u.model, nullptr);
        prRenderSceneDestroy(f.render, scene);
        return image;
    };
    onEachDevice([&](Fixture& f) {
        // The lobe is symmetric under a half turn of its tangent, and not under a quarter turn.
        Image still = render(f, "0.0");
        Image half = render(f, "0.5");
        Image quarter = render(f, "0.25");
        Difference same = compare(still, half, 0.01f);
        CHECK(same.over == 0);
        Difference turned = compare(still, quarter, 0.01f);
        CAPTURE(turned.largest);
        CHECK(turned.over > kExtent.x * kExtent.y / 8);
        CHECK(turned.largest > 0.05f);
    }, testOpenPbrFrameShaders());
}

TEST_SUITE_END();
