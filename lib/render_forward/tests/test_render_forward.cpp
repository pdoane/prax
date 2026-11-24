#include "pr/array.h"
#include "pr/count_of.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/render_forward.h"
#include "pr/render_gbuffer.h"
#include "pr/render_mesh_content.h"
#include "pr/render_visbuffer.h"

#include "render_forward/src/render_forward_uniforms.h"
#include "render_forward_shaders/TestRenderForwardShaders.h"
#include "tools/harness/render_fixture.h"

#include "tools/harness/test.h"

extern "C" int prTestRenderForwardCApi(void);

using namespace harness;

TEST_SUITE_BEGIN("render_forward");

TEST_CASE("the public header compiles as C") {
    CHECK(prTestRenderForwardCApi() == 0);
}

TEST_CASE("the renderer's pipelines declare their slots at the numbers of its header") {
    // The surfaces declare every slot of the header, and the masked depth some of them, at the same numbers.
    const PrGpuShaderSlot every[] = {
        {PrGpuSlotKind_Buffer, PR_RENDER_SLOT_INSTANCES},
        {PrGpuSlotKind_Buffer, PR_RENDER_SLOT_DRAWS},
        {PrGpuSlotKind_Buffer, PR_RENDER_SLOT_PARTS},
        {PrGpuSlotKind_Buffer, PR_RENDER_SLOT_MATERIALS},
        {PrGpuSlotKind_Buffer, PR_RENDER_SLOT_LIGHTS},
        {PrGpuSlotKind_Buffer, PR_RENDER_SLOT_LIGHT_CLUSTERS},
        {PrGpuSlotKind_Texture, PR_RENDER_SLOT_ENVIRONMENT},
        {PrGpuSlotKind_Texture, PR_RENDER_SLOT_SHADOW_MAP},
        {PrGpuSlotKind_Texture, PR_RENDER_SLOT_TABLES},
        {PrGpuSlotKind_Texture, PR_RENDER_SLOT_MATERIAL_TEXTURE_0},
        {PrGpuSlotKind_Texture, PR_RENDER_SLOT_MATERIAL_TEXTURE_1},
        {PrGpuSlotKind_Texture, PR_RENDER_SLOT_MATERIAL_TEXTURE_2},
        {PrGpuSlotKind_Texture, PR_RENDER_SLOT_MATERIAL_TEXTURE_3},
        {PrGpuSlotKind_Texture, PR_RENDER_SLOT_MATERIAL_TEXTURE_4},
        {PrGpuSlotKind_Texture, PR_RENDER_SLOT_MATERIAL_TEXTURE_5},
        {PrGpuSlotKind_Texture, PR_RENDER_SLOT_MATERIAL_TEXTURE_6},
        {PrGpuSlotKind_Texture, PR_RENDER_SLOT_MATERIAL_TEXTURE_7},
        {PrGpuSlotKind_Texture, PR_RENDER_SLOT_MATERIAL_TEXTURE_8},
    };
    static_assert(PR_RENDER_SLOT_MATERIAL_TEXTURES == 9);
    auto declared = [](PrByteView library) {
        Array<PrGpuShaderSlot> slots(prGpuShaderLibrarySlots(library, nullptr, 0));
        prGpuShaderLibrarySlots(library, slots.data(), slots.count());
        return slots;
    };
    auto declares = [&](const PrGpuShaderSlot& slot) {
        bool found = false;
        for (const PrGpuShaderSlot& e : every)
            found = found || (e.kind == slot.kind && e.slot == slot.slot);
        return found;
    };
    const PrRenderForwardShaders* shaders = testRenderForwardShaders();
    Array<PrGpuShaderSlot> surfaces = declared(shaders->surfaceSlots);
    REQUIRE(surfaces.count() == countOf(every));
    for (const PrGpuShaderSlot& slot : surfaces)
        CHECK(declares(slot));
    Array<PrGpuShaderSlot> mask = declared(shaders->depthMaskSlots);
    CHECK(mask.count() != 0);
    for (const PrGpuShaderSlot& slot : mask)
        CHECK(declares(slot));
}

TEST_CASE("the defaults are the ones that the header states") {
    PrRenderForwardDesc desc = prRenderForwardDescDefault();
    CHECK(desc.contentCount == 0);
    CHECK(desc.lights.id == 0);
    CHECK(desc.shadowMapSize == 2048);
    CHECK(desc.viewCount == 0);
    PrRenderForwardViewDesc view = prRenderForwardViewDescDefault();
    CHECK(view.samples == 4);
    CHECK(view.mask == 0xffffffffu);
    CHECK(view.exposure == 1);
    CHECK(view.shadows);
    CHECK_FALSE(view.keepsDepth);
    CHECK(view.camera.view.m[0][0] == 1);
    CHECK(view.camera.projection.m[3][3] == 1);
}

TEST_CASE("a frame draws no view of an empty extent, and the background of contents without draws" *
        doctest::skip(!gpuTests())) {
    onEachDevice([](Fixture& f) {
        PrRenderScene scene = prRenderSceneCreate(f.render);
        f.frame();
        PrRenderForwardViewDesc views[2] = {prRenderForwardViewDescDefault(), prRenderForwardViewDescDefault()};
        views[1].extent = kExtent;
        views[1].keepsDepth = false;
        PrRenderForwardViewTextures textures[2];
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
        PrRenderForwardDesc desc = prRenderForwardDescDefault();
        desc.contents = contents;
        desc.contentCount = 2;
        desc.views = views;
        desc.viewCount = 2;
        prRenderForwardAdd(f.forward, f.graph, &desc, textures);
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
