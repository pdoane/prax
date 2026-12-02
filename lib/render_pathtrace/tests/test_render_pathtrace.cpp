// The path tracer's records and what it decides on the CPU: the samples that a view holds, which frames add up to the
// view's limit, and which begin again with the view or with the scene. Its estimates against the equations are the
// prax-render suite's (tools/suite/prax/render_check.cpp).

#include "pr/render.h"
#include "pr/render_mesh_content.h"
#include "pr/render_pathtrace.h"
#include "pr/render_rays.h"
#include "pr/render_scene.h"
#include "pr/render_view.h"

#include "tools/harness/render_test.h"

#include "tools/harness/test.h"

extern "C" int prTestRenderPathtraceCApi(void);

namespace pr_impl {

using namespace harness;

namespace {

// A renderer that keeps a ray scene, on the memory device, which traces the scene in buffers, with a path tracer and
// one view of a scene of one quad.
struct Tracer {
    RenderTest f{{}, {}, Tier_Handles, PrRenderRayTracing_Software};
    PrRenderPathtrace* pathtrace = nullptr;
    PrRenderView* view = nullptr;
    PrRenderRayScene* rays = nullptr;
    PrRenderScene scene{};
    PrRenderInstance quad{};
    ViewDesc camera{};

    Tracer() {
        REQUIRE(prRenderPathtraceCreate(f.render, nullptr, &pathtrace) == PrStatus_Ok);
        view = prRenderViewCreate(f.render);
        scene = prRenderSceneCreate(f.render);
        REQUIRE(prRenderRaySceneCreate(f.render, scene, &rays) == PrStatus_Ok);
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        quad = addInstance(update, createQuad(f), createGltf(f, prRenderKhronosPbrMaterialDefault()), placed({0, 0, 0}));
        prRenderUpdateCommit(update);
        camera = frontView(scene);
        camera.extent = {8, 8};
    }

    ~Tracer() {
        prRenderRaySceneDestroy(rays);
        prRenderViewDestroy(view);
        prRenderPathtraceDestroy(pathtrace);
    }

    // Traces a frame that adds `samples` to each pixel of the view, up to `limit`, and returns the samples that the
    // view holds after it.
    uint32_t trace(uint32_t samples, uint32_t limit) {
        f.frame();
        const Fixture::SceneFrame& frame = f.sceneFrame(scene, &camera);
        PrRenderViewFrameDesc viewFrame = prRenderViewFrameDescDefault();
        viewFrame.camera = camera.camera;
        viewFrame.extent = camera.extent;
        PrRenderPathtraceViewDesc traced = prRenderPathtraceViewDescDefault();
        traced.frame = prRenderViewFrame(view, f.graph, &viewFrame);
        traced.samples = samples;
        traced.sampleLimit = limit;
        PrRenderPathtraceDesc desc = prRenderPathtraceDescDefault();
        desc.rays = prRenderRaySceneFrame(rays, f.graph, frame.contents[0]);
        desc.lights = scene;
        desc.environment = frame.environment;
        desc.time = frame.time;
        desc.views = &traced;
        desc.viewCount = 1;
        PrRenderPathtraceViewResult result{};
        prRenderPathtraceAdd(pathtrace, f.graph, &desc, &result);
        CHECK(result.color.id != 0);
        f.record();
        return result.samples;
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("render_pathtrace");

TEST_CASE("the public header compiles as C") {
    CHECK(prTestRenderPathtraceCApi() == 0);
}

TEST_CASE("the defaults are the ones that the header states") {
    PrRenderPathtraceDesc desc = prRenderPathtraceDescDefault();
    CHECK(desc.rays == nullptr);
    CHECK(desc.maxBounces == 16);
    CHECK(desc.rouletteBounces == 3);
    CHECK(desc.clamp == 0);
    CHECK(desc.viewCount == 0);
    PrRenderPathtraceViewDesc view = prRenderPathtraceViewDescDefault();
    CHECK(view.mask == 0xffu);
    CHECK(view.exposure == 1);
    CHECK(view.lensRadius == 0);
    CHECK(view.samples == 1);
    CHECK(view.sampleLimit == 0);
}

TEST_CASE("a view holds the samples that its frames add, up to its limit, until the view or the scene begins again") {
    Tracer t;
    CHECK(t.trace(4, 10) == 4);
    CHECK(t.trace(4, 10) == 8);
    // The frame that reaches the limit adds only what the limit leaves, and later frames add none.
    CHECK(t.trace(4, 10) == 10);
    CHECK(t.trace(4, 10) == 10);
    // A view without a limit adds every frame's samples.
    CHECK(t.trace(3, 0) == 13);
    // A camera cut begins the view again.
    prRenderViewReset(t.view);
    CHECK(t.trace(2, 0) == 2);
    // So does a change of the scene, which the samples so far no longer show.
    PrRenderUpdate* update = prRenderUpdateBegin(t.f.render, t.scene);
    PrAffine3 moved = placed({0.5f, 0, 0});
    prRenderInstanceSetTransform(update, t.quad, &moved);
    prRenderUpdateCommit(update);
    CHECK(t.trace(2, 0) == 2);
    CHECK(t.trace(2, 0) == 4);
}

TEST_SUITE_END();
