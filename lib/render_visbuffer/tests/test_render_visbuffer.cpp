#include "pr/gpu_select.h"
#include "pr/render_forward.h"
#include "pr/render_gbuffer.h"
#include "pr/render_mesh_content.h"
#include "pr/render_visbuffer.h"

#include "tools/harness/render_fixture.h"

#include "tools/harness/test.h"

extern "C" int prTestRenderVisbufferCApi(void);

using namespace harness;

TEST_SUITE_BEGIN("render_visbuffer");

TEST_CASE("the public header compiles as C") {
    CHECK(prTestRenderVisbufferCApi() == 0);
}

TEST_CASE("the defaults are the ones that the header states") {
    PrRenderVisbufferDesc desc = prRenderVisbufferDescDefault();
    CHECK(desc.contentCount == 0);
    CHECK(desc.lights.id == 0);
    CHECK(desc.shadowMapSize == 2048);
    CHECK(desc.viewCount == 0);
    PrRenderVisbufferViewDesc view = prRenderVisbufferViewDescDefault();
    CHECK(view.mask == 0xffffffffu);
    CHECK(view.exposure == 1);
    CHECK(view.shadows);
    CHECK_FALSE(view.keepsDepth);
    CHECK(view.camera.view.m[0][0] == 1);
    CHECK(view.camera.projection.m[3][3] == 1);
}

TEST_CASE("a renderer is made only on a device with bindless" * doctest::skip(!gpuTests())) {
    onEachDevice([](Fixture& f) {
        PrRenderVisbuffer* visbuffer = nullptr;
        PrStatus status = prRenderVisbufferCreate(f.render, nullptr, &visbuffer);
        CHECK(status == (f.bindless ? PrStatus_Ok : PrStatus_NotSupported));
        CHECK((visbuffer != nullptr) == f.bindless);
        prRenderVisbufferDestroy(visbuffer);
    });
}

TEST_CASE("a frame draws no view of an empty extent, and the background of contents without draws" *
        doctest::skip(!gpuTests())) {
    onEachDevice([](Fixture& f) {
        if (f.visbuffer == nullptr)
            return;
        PrRenderScene scene = prRenderSceneCreate(f.render);
        f.frame();
        PrRenderVisbufferViewDesc views[2] = {prRenderVisbufferViewDescDefault(), prRenderVisbufferViewDescDefault()};
        views[1].extent = kExtent;
        views[1].keepsDepth = false;
        PrRenderVisbufferViewTextures textures[2];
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
        PrRenderVisbufferDesc desc = prRenderVisbufferDescDefault();
        desc.contents = contents;
        desc.contentCount = 2;
        desc.views = views;
        desc.viewCount = 2;
        prRenderVisbufferAdd(f.visbuffer, f.graph, &desc, textures);
        CHECK(textures[0].color.id == 0);
        CHECK(textures[1].color.id != 0);
        CHECK((textures[1].depth.id != 0) == false);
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
