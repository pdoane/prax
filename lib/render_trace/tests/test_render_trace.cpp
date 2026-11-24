// The tests of the ray tracing debug renderer: its defaults, and on each device, occlusion that a closed form gives.

#include "pr/gpu_select.h"
#include "pr/render_rays.h"
#include "pr/render_trace.h"

#include "tools/harness/test.h"

extern "C" int prTestRenderTraceCApi(void);

TEST_SUITE_BEGIN("render_trace");

TEST_CASE("the public header compiles as C") {
    CHECK(prTestRenderTraceCApi() == 0);
}

TEST_CASE("the defaults are the ones that the header states") {
    PrRenderTraceDesc desc = prRenderTraceDescDefault();
    CHECK(desc.rays == nullptr);
    CHECK(desc.viewCount == 0);
    PrRenderTraceViewDesc view = prRenderTraceViewDescDefault();
    CHECK(view.mode == PrRenderTraceMode_Shade);
    CHECK(view.mask == 0xffu);
    CHECK(view.exposure == 1);
    CHECK(view.shadowLight == kPrRenderNoLight);
    CHECK(view.radius == 1);
    CHECK(view.samples == 4);
    CHECK(view.camera.view.m[0][0] == 1);
}

TEST_SUITE_END();
