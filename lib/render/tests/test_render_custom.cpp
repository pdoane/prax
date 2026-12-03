// A shader set of the tests' own (tools/harness/render_materials.slang), built as an application builds one: its
// reflection, what a material of its types binds on each tier, and the pipelines that the frame renderers make for its
// types. What its types draw is the prax-render suite's (tools/suite/prax/render_check.cpp).

#include "pr/array.h"
#include "pr/render.h"
#include "pr/render_forward.h"
#include "pr/render_gbuffer.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"
#include "pr/render_shaders.h"
#include "pr/render_visbuffer.h"

#include "render_forward_shaders/TestRenderForwardShaders.h"
#include "render_gbuffer_shaders/TestRenderGbufferShaders.h"
#include "render_shaders/TestRenderShaders.h"
#include "render_visbuffer_shaders/TestRenderVisbufferShaders.h"
#include "tools/harness/render_materials.h"
#include "tools/harness/render_test.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// Returns the frame renderers' passes compiled with the set.
FrameShaders testRenderFrameShaders() {
    return FrameShaders{testRenderForwardShaders(), testRenderVisbufferShaders(), testRenderGbufferShaders()};
}

// Fills a table of the set with zeros: the tests read none of its texels.
void fillZero(void* PR_NULLABLE, PrUVec2 extent, float* texels) {
    for (uint32_t i = 0; i < extent.x * extent.y * 4; ++i)
        texels[i] = 0;
}

constexpr PrRenderTableSource kTestTables[] = {
    {.table = kTestRenderTableRamp, .fill = fillZero},
    {.table = kTestRenderTableFlat, .fill = fillZero},
};

// A scene of one quad of a material, and a view that it fills.
struct QuadScene {
    PrRenderScene scene;
    PrRenderMaterial material;
    ViewDesc view;
};

QuadScene createQuadScene(Fixture& f, const PrRenderMaterialDesc& desc) {
    QuadScene s{};
    s.scene = prRenderSceneCreate(f.render);
    s.material = createMaterial(f, desc);
    PrRenderUpdate* update = prRenderUpdateBegin(f.render, s.scene);
    addInstance(update, createQuad(f), s.material, placed({0, 0, 0}));
    prRenderUpdateCommit(update);
    s.view = frontView(s.scene);
    return s;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("render custom");

TEST_CASE("a shader set lists the library's material types and then its own, with each one's record and textures") {
    const PrRenderShaderSet* set = testRenderShaderSet();
    CHECK(set->name == "TestRender");
    REQUIRE(set->materialTypeCount == kTestRenderMaterialCount);
    CHECK(kTestRenderMaterialKhronosPbr == prRenderMaterialTypeFromName(set, "KhronosPbr"));
    CHECK(kTestRenderMaterialUnlit == prRenderMaterialTypeFromName(set, "Unlit"));
    CHECK(kTestRenderMaterialHeat == prRenderMaterialTypeFromName(set, "Heat"));
    CHECK(kTestRenderMaterialCount == 11);

    const PrRenderMaterialType& rings = set->materialTypes[kTestRenderMaterialRings];
    CHECK(rings.name == "Rings");
    CHECK(rings.shadingModel == "RenderPbrSurface");
    CHECK(rings.parameterBytes == sizeof(TestRingsParameters));
    CHECK(rings.textureCount == 1);
    CHECK(rings.textures[kTestRenderRingsTexturePattern].standIn.x == 0.25f);
    CHECK(rings.textures[kTestRenderRingsTexturePattern].standIn.z == 0.75f);
    CHECK(rings.textures[kTestRenderRingsTexturePattern].name == "pattern");
    const PrRenderMaterialType& toon = set->materialTypes[kTestRenderMaterialToonPaint];
    CHECK(toon.shadingModel == "TestToonSurface");
    CHECK(toon.parameterBytes == sizeof(TestToonParameters));
    CHECK(toon.textureCount == 0);
    REQUIRE(toon.variantCount == 1);
    CHECK(set->variants[toon.firstVariant].type == kTestRenderMaterialToonPaint);
    // The parameters of a type are its record's fields, by name, at the offsets that a shader loads them from.
    REQUIRE(rings.parameterCount == kTestRenderRingsParameterCount);
    const PrRenderMaterialParameter& lit = rings.parameters[kTestRenderRingsParameterLit];
    CHECK(lit.name == "lit");
    CHECK(lit.offset == offsetof(TestRingsParameters, lit));
    CHECK(lit.componentCount == 1);
    CHECK(rings.parameters[kTestRenderRingsParameterHigh].componentCount == 4);
    const PrRenderMaterialType& quilt = set->materialTypes[kTestRenderMaterialQuilt];
    const PrRenderMaterialParameter& weights = quilt.parameters[prRenderMaterialParameterFromName(&quilt, "weights")];
    CHECK(weights.elementCount == kTestQuiltTextures);
    CHECK(weights.offset == offsetof(TestQuiltParameters, weights));
    const PrRenderMaterialType& probe = set->materialTypes[kTestRenderMaterialProbe];
    CHECK(probe.parameters[prRenderMaterialParameterFromName(&probe, "shows")].kind == PrRenderParameterKind_Uint);
    CHECK(set->materialTypes[kTestRenderMaterialFelt].shadingModel == "TestWrapSurface");
    CHECK(set->materialTypes[kTestRenderMaterialFelt].parameterBytes == sizeof(TestFeltParameters));

    // Types whose declarations of attributes are equal share a layout: the library's Khronos types', its preview
    // type's, the types that read one set of coordinates, the types that read none, and the type of its own attributes.
    auto layoutOf = [set](uint32_t type) { return prRenderMaterialTypeLayout(set, type, 0); };
    CHECK(set->layoutCount == 5);
    CHECK(layoutOf(kTestRenderMaterialRings) == layoutOf(kTestRenderMaterialQuilt));
    CHECK(layoutOf(kTestRenderMaterialRings) == layoutOf(kTestRenderMaterialProbe));
    CHECK(layoutOf(kTestRenderMaterialToonPaint) == layoutOf(kTestRenderMaterialFelt));
    CHECK(layoutOf(kTestRenderMaterialRings) != layoutOf(kTestRenderMaterialKhronosPbr));
    CHECK(layoutOf(kTestRenderMaterialToonPaint)->attributeCount == 0);
    const PrRenderVertexLayout& heat = *layoutOf(kTestRenderMaterialHeat);
    REQUIRE(heat.attributeCount == 2);
    CHECK(heat.attributes[kTestRenderHeatAttributeTemperature].name == "temperature");
    CHECK(heat.attributes[kTestRenderHeatAttributeBand].semantic == PrRenderSemantic_Custom);
    CHECK(heat.attributes[kTestRenderHeatAttributeBand].format.component == PrMeshComponent_Uint32);
    CHECK(heat.attributes[kTestRenderHeatAttributeBand].fallback.x == 3);
    CHECK(heat.stride == 8);

    // Each frame renderer's passes compiled with the set have a library for a device with bindless, and the forward
    // renderer's for the slots too, with an entry point for each layout and each variant of the set.
    const PrRenderForwardShaders* forward = testRenderForwardShaders();
    const PrRenderVisbufferShaders* visbuffer = testRenderVisbufferShaders();
    CHECK(forward->set == set);
    CHECK(visbuffer->set == set);
    CHECK(forward->depthMaskHandles.size != 0);
    CHECK(forward->depthMaskSlots.size != 0);
    CHECK(forward->surfaceHandles.size != 0);
    CHECK(forward->surfaceSlots.size != 0);
    CHECK(visbuffer->depthMaskHandles.size != 0);
    CHECK(visbuffer->surfaceHandles.size != 0);
    CHECK(visbuffer->visibilityHandles.size != 0);
    CHECK(forward->surfaceVertex[set->layoutCount - 1] == "surfaceVertex4");
    for (const PrStringView* surfaceFragment : forward->surfaceFragment)
        CHECK(surfaceFragment[toon.firstVariant].size != 0);
    CHECK(visbuffer->depthMaskFragment[0] == "depthMaskPixel0");
    for (const PrStringView* shadeFragment : visbuffer->shadeFragment)
        CHECK(shadeFragment[toon.firstVariant].size != 0);

    // A renderer draws with the set that its passes were compiled with, or with the library's.
    {
        RenderTest f(testRenderFrameShaders(), kTestTables);
        CHECK(prRenderShaderSet(f.render) == set);
    }
    RenderTest library;
    CHECK(prRenderShaderSet(library.render) == prRenderShaderSetLibrary());
}

TEST_CASE("a material's textures are bound past what a draw binds through slots only on a device with bindless") {
    const PrRenderShaderSet* set = testRenderShaderSet();
    const PrRenderMaterialType& type = set->materialTypes[kTestRenderMaterialQuilt];
    CHECK(type.textureCount == kTestQuiltTextures);
    CHECK(type.parameterBytes == sizeof(TestQuiltParameters));
    CHECK(sizeof(TestQuiltParameters) > 128);
    static_assert(kPrRenderMaterialDefaultTextureSlots == 9);
    onEachTier([](Fixture& f) {
        TestQuiltParameters quilt{};
        PrRenderMaterialDesc desc = prRenderMaterialDescDefault(kTestRenderMaterialQuilt, &quilt, sizeof(quilt));
        uint32_t limit = prRenderMaterialTextureLimit(f.render, desc.flags);
        CHECK(limit == (f.bindless ? UINT32_MAX : kPrRenderMaterialDefaultTextureSlots));
        CHECK((f.bindless || kTestQuiltTextures > limit));
    }, testRenderFrameShaders(), kTestTables);
}

TEST_CASE("a frame renderer makes a pipeline for a material type when a pass first draws a material of the type") {
    TestRingsParameters rings{.low = {0.1f, 0.2f, 0.9f, 1}, .high = {1.5f, 0.6f, 0.05f, 1}};
    TestFeltParameters felt{.color = {0.6f, 0.3f, 0.9f, 1}};
    PrRenderMaterialDesc ringsMaterial = prRenderMaterialDescDefault(kTestRenderMaterialRings, &rings, sizeof(rings));
    PrRenderMaterialDesc feltMaterial = prRenderMaterialDescDefault(kTestRenderMaterialFelt, &felt, sizeof(felt));
    RenderTest f(testRenderFrameShaders(), kTestTables);
    QuadScene s = createQuadScene(f, ringsMaterial);

    // The visibility buffer shades each type with a pipeline of its own, so a type costs one pipeline when a view first
    // shows it, and the first type again costs none.
    REQUIRE(f.visbuffer != nullptr);
    s.view.technique = Technique_Visbuffer;
    f.view(s.view);
    uint32_t shaded = prRenderVisbufferPipelineInfo(f.visbuffer).count;
    prRenderMaterialSet(f.render, s.material, &feltMaterial);
    f.view(s.view);
    CHECK(prRenderVisbufferPipelineInfo(f.visbuffer).count == shaded + 1);
    prRenderMaterialSet(f.render, s.material, &ringsMaterial);
    f.view(s.view);
    CHECK(prRenderVisbufferPipelineInfo(f.visbuffer).count == shaded + 1);

    s.view.technique = Technique_Forward;
    f.view(s.view);
    uint32_t made = prRenderForwardPipelineInfo(f.forward).count;
    // Setting a material of a new type makes no pipeline. The frame that first draws the material makes the type's
    // pipeline for the view's states, and the depth's pipeline for the geometry of the type's layout of attributes,
    // which the rings' type does not share.
    prRenderMaterialSet(f.render, s.material, &feltMaterial);
    CHECK(prRenderForwardPipelineInfo(f.forward).count == made);
    f.view(s.view);
    CHECK(prRenderForwardPipelineInfo(f.forward).count == made + 2);
    // A type that the view has drawn has its pipeline.
    prRenderMaterialSet(f.render, s.material, &ringsMaterial);
    f.view(s.view);
    CHECK(prRenderForwardPipelineInfo(f.forward).count == made + 2);
    // A blended material of the type is drawn in other states, which are a pipeline of their own.
    feltMaterial.alphaMode = PrRenderAlphaMode_Blend;
    prRenderMaterialSet(f.render, s.material, &feltMaterial);
    CHECK(prRenderForwardPipelineInfo(f.forward).count == made + 2);
    f.view(s.view);
    CHECK(prRenderForwardPipelineInfo(f.forward).count == made + 3);
}

TEST_SUITE_END();
