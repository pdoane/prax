// Every page of the render features example, on a memory device: each builds its world, and records frames by every
// technique and with the path tracer, without an error in a frame's graph. What the pages draw, alike by technique and
// tier and against the path tracer, is the prax-render suite's.

#include "pr/array.h"
#include "pr/camera.h"
#include "pr/float.h"
#include "pr/render.h"
#include "pr/render_pathtrace.h"
#include "pr/render_rays.h"
#include "pr/render_scene.h"
#include "pr/render_view.h"

#include "examples/render_features/features.h"
#include "render_forward_shaders/RenderFeaturesForwardShaders.h"
#include "render_gbuffer_shaders/RenderFeaturesGbufferShaders.h"
#include "render_pathtrace_shaders/RenderFeaturesPathtraceShaders.h"
#include "render_shaders/RenderFeaturesProbeShaders.h"
#include "render_visbuffer_shaders/RenderFeaturesVisbufferShaders.h"
#include "tools/harness/render_test.h"

namespace {

using namespace harness;
using namespace render_features;

// Returns the frame renderers' passes compiled with the set.
FrameShaders renderFeaturesFrameShaders() {
    return FrameShaders{
        renderFeaturesForwardShaders(), renderFeaturesVisbufferShaders(), renderFeaturesGbufferShaders(),
    };
}

constexpr PrUVec2 kPageExtent{16, 12};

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

} // namespace

TEST_SUITE_BEGIN("render features");

TEST_CASE("every page records a frame by every technique of its tier") {
    onEachTier([](Fixture& f) {
        for (const Page& page : pages()) {
            CAPTURE(page.name);
            World world;
            worldCreate(f.render, page, renderFeaturesProbeShaders(), false, &world);
            worldSetTime(f.render, world, kStillTime);
            Array<PrRenderContent*> contents;
            PrRenderArea shadow{};
            ViewDesc view = pageView(world, &contents, &shadow);
            for (Technique technique : techniques(f)) {
                CAPTURE(int(technique));
                view.technique = technique;
                Image image = f.view(view);
                CHECK(image.extent == kPageExtent);
            }
            worldDestroy(f.render, &world);
        }
    }, renderFeaturesFrameShaders());
}

TEST_CASE("every page records a frame of the path tracer, through the scene in buffers") {
    RenderTest f(renderFeaturesFrameShaders(), {}, Tier_Handles, PrRenderRayTracing_Software);
    PrRenderPathtrace* pathtrace = nullptr;
    REQUIRE(prRenderPathtraceCreate(f.render, renderFeaturesPathtraceShaders(), &pathtrace) == PrStatus_Ok);
    PrRenderView* traced = prRenderViewCreate(f.render);
    for (const Page& page : pages()) {
        CAPTURE(page.name);
        World world;
        worldCreate(f.render, page, renderFeaturesProbeShaders(), true, &world);
        worldSetTime(f.render, world, kStillTime);
        REQUIRE(world.rays != nullptr);
        Array<PrRenderContent*> contents;
        PrRenderArea shadow{};
        ViewDesc view = pageView(world, &contents, &shadow);
        f.frame();
        const Fixture::SceneFrame& scene = f.sceneFrame(world.scene, &view);
        PrRenderViewFrameDesc frameDesc = prRenderViewFrameDescDefault();
        frameDesc.camera = view.camera;
        frameDesc.extent = view.extent;
        PrRenderPathtraceViewDesc viewDesc = prRenderPathtraceViewDescDefault();
        viewDesc.frame = prRenderViewFrame(traced, f.graph, &frameDesc);
        PrRenderPathtraceDesc desc = prRenderPathtraceDescDefault();
        desc.rays = prRenderRaySceneFrame(world.rays, f.graph, scene.contents[0]);
        desc.lights = world.scene;
        desc.environment = scene.environment;
        desc.time = scene.time;
        desc.views = &viewDesc;
        desc.viewCount = 1;
        PrRenderPathtraceViewResult result{};
        prRenderPathtraceAdd(pathtrace, f.graph, &desc, &result);
        CHECK(result.color.id != 0);
        CHECK(result.samples == 1);
        f.record();
        worldDestroy(f.render, &world);
    }
    prRenderViewDestroy(traced);
    prRenderPathtraceDestroy(pathtrace);
}

TEST_CASE("two views of the terrain in one frame select it at the detail of each") {
    onEachTier([](Fixture& f) {
        World world;
        worldCreate(f.render, pages()[pageNamed("terrain")], renderFeaturesProbeShaders(), false, &world);
        worldSetTime(f.render, world, kStillTime);
        // One view near the ground and one far above it, of one scene, drawn by one renderer in one frame.
        Array<PrRenderContent*> contents;
        PrRenderArea shadow{};
        ViewDesc near = pageView(world, &contents, &shadow);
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
        }
        worldDestroy(f.render, &world);
    }, renderFeaturesFrameShaders());
}

TEST_SUITE_END();
