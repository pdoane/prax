#include "pr/render_gbuffer.h"
#include "pr/render_mesh_content.h"

#include "render_gbuffer_shaders/RenderGbufferTestGbufferShaders.h"
#include "tools/harness/render_test.h"

#include "tools/harness/test.h"

extern "C" int prTestRenderGbufferCApi(void);

using namespace harness;

TEST_SUITE_BEGIN("render_gbuffer");

TEST_CASE("the public header compiles as C") {
    CHECK(prTestRenderGbufferCApi() == 0);
}

TEST_CASE("the defaults are the ones that the header states") {
    PrRenderGbufferDesc desc = prRenderGbufferDescDefault();
    CHECK(desc.contentCount == 0);
    CHECK(desc.lights.id == 0);
    CHECK(desc.shadowMapSize == 2048);
    CHECK(desc.viewCount == 0);
    PrRenderGbufferViewDesc view = prRenderGbufferViewDescDefault();
    CHECK(view.mask == 0xffffffffu);
    CHECK(view.exposure == 1);
    CHECK(view.shadows);
    CHECK_FALSE(view.keepsDepth);
    CHECK(view.show == PrRenderGbufferShow_Lit);
    CHECK(view.camera.view.m[0][0] == 1);
    CHECK(view.camera.projection.m[3][3] == 1);
}

TEST_CASE("a layout's shaders name its targets and the variants of the types that it stores") {
    const PrRenderGbufferShaders* shaders = renderGbufferTestGbufferShaders();
    const PrRenderShaderSet* set = shaders->set;
    REQUIRE(set == prRenderShaderSetLibrary());
    REQUIRE(shaders->targetCount == 5);
    CHECK(shaders->targetFormats[0] == PrGpuFormat_Rgba8Srgb);
    CHECK(shaders->targetFormats[1] == PrGpuFormat_Rg16);
    CHECK(shaders->targetFormats[2] == PrGpuFormat_Rg16);
    CHECK(shaders->targetFormats[3] == PrGpuFormat_Rgba8);
    CHECK(shaders->targetFormats[4] == PrGpuFormat_Rgba16F);
    // The layout stores the core glTF type alone: its variants have G-buffer shaders, and every other variant is drawn
    // forward.
    for (uint32_t variant = 0; variant < set->variantCount; ++variant) {
        PrStringView name = set->materialTypes[set->variants[variant].type].name;
        CAPTURE(name);
        CHECK((shaders->geometryFragment[variant].size != 0) == (name == "KhronosPbr"));
        for (const PrStringView* surfaceFragment : shaders->surfaceFragment)
            CHECK(surfaceFragment[variant].size != 0);
    }
}

TEST_CASE("a renderer is made only on a device with bindless") {
    onEachTier([](Fixture& f) {
        PrRenderGbuffer* gbuffer = nullptr;
        PrStatus status = prRenderGbufferCreate(f.render, nullptr, &gbuffer);
        CHECK(status == (f.bindless ? PrStatus_Ok : PrStatus_NotSupported));
        CHECK((gbuffer != nullptr) == f.bindless);
        prRenderGbufferDestroy(gbuffer);
    });
}

TEST_CASE("a frame draws no view of an empty extent, and the background of contents without draws") {
    onEachTier([](Fixture& f) {
        if (f.gbuffer == nullptr)
            return;
        PrRenderScene scene = prRenderSceneCreate(f.render);
        f.frame();
        PrRenderGbufferViewDesc views[2] = {prRenderGbufferViewDescDefault(), prRenderGbufferViewDescDefault()};
        views[1].extent = kExtent;
        views[1].keepsDepth = true;
        PrRenderGbufferViewTextures textures[2];
        // A scene that does not exist, and one without instances, are contents without draws.
        PrRenderContent* const meshes[] = {
            prRenderMeshContentCreate(f.render, PrRenderScene{}),
            prRenderMeshContentCreate(f.render, scene),
        };
        PrRenderContentFrame* const contents[] = {
            prRenderContentPrepare(meshes[0], f.graph, nullptr, 0),
            prRenderContentPrepare(meshes[1], f.graph, nullptr, 0),
        };
        CHECK(prRenderMeshContentDeformed(contents[1]).vertices.id == 0);
        PrRenderGbufferDesc desc = prRenderGbufferDescDefault();
        desc.contents = contents;
        desc.contentCount = 2;
        desc.views = views;
        desc.viewCount = 2;
        prRenderGbufferAdd(f.gbuffer, f.graph, &desc, textures);
        CHECK(textures[0].color.id == 0);
        CHECK(textures[1].color.id != 0);
        CHECK((textures[1].depth.id != 0) == true);
        // The wide layout's four targets.
        REQUIRE(textures[1].targetCount == 4);
        for (uint32_t i = 0; i < 4; ++i)
            CHECK(textures[1].targets[i].id != 0);
        Image image;
        f.addRead(textures[1].color, &image);
        f.record();
        for (PrRenderContent* mesh : meshes)
            prRenderContentDestroy(mesh);
        CHECK(near(image.at(kCenter, kCenter), {0, 0, 0}, 0));
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_SUITE_END();
