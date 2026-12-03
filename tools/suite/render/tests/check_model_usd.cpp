// Models of USD stages: what a model reads of a stage's schemas, and what it draws of them.

#include "pr/geom.h"
#include "pr/model.h"
#include "pr/model_usd.h"
#include "pr/render.h"
#include "pr/render_scene.h"
#include "pr/string_ops.h"
#include "pr/usd_stage.h"

#include "render_forward_shaders/TestOpenPbrForwardShaders.h"
#include "render_shaders/TestOpenPbrShaders.h"
#include "render_visbuffer_shaders/TestOpenPbrVisbufferShaders.h"
#include "tools/harness/harness_gpu.h"
#include "tools/harness/model_fixture.h"
#include "tools/suite/render/tests/render_check.h"

#include "tools/harness/test.h"

using namespace harness;
using namespace pr;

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

} // namespace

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
