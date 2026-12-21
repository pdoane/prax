// A test executor that runs no pass: it keeps what each plan asked of it, so that the planner and the renderer's core
// can be tested without the CPU and GPU executors. And the checks that every plan meets.

#pragma once

#include "pr/array.h"
#include "pr/construct.h"
#include "pr/draw_plan.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/draw_stream.h"
#include "pr/gpu.h"
#include "pr/gpu_memory.h"
#include "pr/mem.h"
#include "pr/string.h"

#include "tools/harness/test.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace harness;

// What the test executor saw.
struct TestExecutor : PrDrawExecutor {
    uint32_t frames = 0;
    uint32_t prepares = 0;
    uint32_t renders = 0;
    Array<uint64_t> plans;          // the ids of the plans prepared, in order
    Array<uint64_t> released;       // the keys of Kept surfaces released through plans
};

// A frame of the test executor.
struct TestExecutorFrame : PrDrawExecutorFrame {
    TestExecutor* executor;
};

// Returns what a draw pass of the plan draws.
inline PrDrawStreamPassData passOf(const PrDrawPlan& plan, const PrDrawPlanPass& pass) {
    REQUIRE(plan.stream != nullptr);
    PrDrawStreamPassData data;
    prDrawStreamPass(plan.stream, pass.stream, &data);
    return data;
}

// Checks what the plan promises its executor: indices in range, passes in an order that runs, Render passes last, runs
// within their surfaces, and each surface's passes from the first that uses it to the last.
inline void checkPlan(const PrDrawPlan& plan) {
    REQUIRE(plan.surfaceCount >= 1);
    CHECK(plan.surfaces[0].kind == PrDrawSurfaceKind_Target);
    for (uint32_t v = 0; v < plan.viewCount; ++v) {
        CHECK(plan.views[v].surface <= plan.surfaceCount);
        CHECK(plan.views[v].under <= v);
    }
    bool rendering = false;
    Array<bool> drawn;
    for (uint32_t s = 0; s < plan.surfaceCount; ++s)
        drawn.push(false);
    for (uint32_t p = 0; p < plan.passCount; ++p) {
        const PrDrawPlanPass& pass = plan.passes[p];
        REQUIRE(pass.surface < plan.surfaceCount);
        const PrDrawPlanSurface& surface = plan.surfaces[pass.surface];
        bool render = (pass.flags & PrDrawPassFlag_Render) != 0;
        CHECK((!rendering || render));
        rendering = rendering || render;
        CHECK(render == (pass.surface == 0));
        CHECK(surface.firstPass <= p);
        CHECK(surface.lastPass >= p);
        CHECK((surface.flags & PrDrawSurfaceFlag_Drawn) != 0);
        for (uint32_t r = 0; r < pass.readCount; ++r) {
            uint32_t read = plan.reads[pass.firstRead + r];
            REQUIRE(read < plan.surfaceCount);
            const PrDrawPlanSurface& s = plan.surfaces[read];
            // What a pass reads was drawn by an earlier pass, unless the plan only reads it.
            if ((s.flags & PrDrawSurfaceFlag_Drawn) != 0)
                CHECK(drawn[read]);
            CHECK(s.firstPass <= p);
            CHECK(s.lastPass >= p);
        }
        drawn[pass.surface] = true;
        if (pass.kind == PrDrawPassKind_Step) {
            // A pass's steps read views, or earlier steps' results at their own pixels, of at most a few views.
            CHECK(pass.stepCount >= 1);
            CHECK(pass.stepCount <= uint32_t(kPrDrawPassMaxSteps));
            REQUIRE(pass.step + pass.stepCount <= plan.stepCount);
            Array<uint32_t> views;
            for (uint32_t s = 0; s < pass.stepCount; ++s) {
                const PrDrawPlanStep& step = plan.steps[pass.step + s];
                for (uint32_t k = 0; k < 3; ++k) {
                    uint32_t input = step.inputs[k];
                    if (input >= uint32_t(kPrDrawStepInputEarlier)) {
                        CHECK(input - uint32_t(kPrDrawStepInputEarlier) < s);
                        CHECK(prDrawStepReadsAtPixel(step.op, k));
                    } else if (input != 0) {
                        CHECK(input <= plan.viewCount);
                        if (!views.contains(input))
                            views.push(input);
                    }
                }
            }
            CHECK(views.count() <= uint32_t(kPrDrawPassMaxViews));
        }
        if (pass.kind == PrDrawPassKind_Draw) {
            // A draw pass draws a pass of the plan's streams within its surface, and binds the slots of the stream's
            // pass that holds them.
            const PrDrawStreamPassData data = passOf(plan, pass);
            if (data.instanceCount != 0)
                CHECK(prIRectContains(surface.box, pass.box));
            REQUIRE(pass.firstSlot + pass.slotCount <= plan.slotCount);
            REQUIRE(data.slotCount == pass.slotCount);
            for (uint32_t k = 0; k < pass.slotCount; ++k) {
                CHECK(plan.slots[pass.firstSlot + k] < plan.viewCount);
                CHECK(plan.slots[pass.firstSlot + k] == data.slots[k].view);
            }
        }
    }
}

// Returns the plan as text.
inline String planDump(const PrDrawPlan& plan) {
    return String::adopt(prDrawPlanDump(&plan));
}

// Returns the images that the plan's draw passes read, each once, in the order that they first read them.
inline Array<PrDrawStreamImage> imagesOf(const PrDrawPlan& plan) {
    Array<uint32_t> found;
    Array<PrDrawStreamImage> images;
    for (uint32_t p = 0; p < plan.passCount; ++p) {
        if (plan.passes[p].kind != PrDrawPassKind_Draw)
            continue;
        const PrDrawStreamPassData data = passOf(plan, plan.passes[p]);
        for (uint32_t k = 0; k < data.imageCount; ++k) {
            if (found.find(data.images[k]) != kArrayMissing)
                continue;
            found.push(data.images[k]);
            images.push(*prDrawStreamImage(plan.stream, data.images[k]));
        }
    }
    return images;
}

// Returns the number of the ramps that the plan's draw passes read, each once.
inline uint32_t rampCountOf(const PrDrawPlan& plan) {
    Array<uint32_t> found;
    for (uint32_t p = 0; p < plan.passCount; ++p) {
        if (plan.passes[p].kind != PrDrawPassKind_Draw)
            continue;
        const PrDrawStreamPassData data = passOf(plan, plan.passes[p]);
        for (uint32_t k = 0; k < data.rampCount; ++k) {
            if (found.find(data.ramps[k]) == kArrayMissing)
                found.push(data.ramps[k]);
        }
    }
    return found.count();
}

// An instance that a draw pass of a plan draws, as its executor reads it: the pass; the run that it is in, and the
// run's place among the pass's; and the view that its View paint reads, plus one, or zero.
struct TestInstance {
    uint32_t pass;
    PrDrawStreamRun run;
    uint32_t runIndex;
    PrDrawStreamInstanceQuad quad;
    uint32_t view;
};

// Returns the instances of the plan's draw passes, each pass's in the order of its runs.
inline Array<TestInstance> instancesOf(const PrDrawPlan& plan) {
    Array<TestInstance> instances;
    for (uint32_t p = 0; p < plan.passCount; ++p) {
        const PrDrawPlanPass& pass = plan.passes[p];
        if (pass.kind != PrDrawPassKind_Draw)
            continue;
        const PrDrawStreamPassData data = passOf(plan, pass);
        Array<uint8_t> written(data.instanceBytes);
        Array<uint8_t> records(data.recordBytes);
        Array<uint32_t> firsts(data.runCount);
        prDrawStreamWriteInstances(plan.stream, pass.stream, 0, nullptr, written.data(), firsts.data());
        prDrawStreamWriteRecords(plan.stream, pass.stream, nullptr, nullptr, records.data());
        for (uint32_t r = 0; r < data.runCount; ++r) {
            const PrDrawStreamRun& run = data.runs[r];
            const uint32_t bytes = prDrawStreamInstanceBytes(run.program);
            Array<PrDrawStreamInstanceQuad> quads(run.count);
            for (uint32_t i = 0; i < run.count; ++i)
                prDrawStreamInstanceRead(run.program, written.data() + firsts[r] + i * bytes, &quads[i]);
            for (uint32_t i = 0; i < run.count; ++i) {
                uint32_t view = 0;
                if (quads[i].paint == PrDrawStreamPaintForm_View) {
                    PrDrawStreamViewRecord record;
                    prMemCopy(&record, records.data() + (quads[i].paintAt - data.recordBase), sizeof(record));
                    REQUIRE(record.slot >= 1);
                    REQUIRE(record.slot <= pass.slotCount);
                    view = plan.slots[pass.firstSlot + record.slot - 1] + 1;
                }
                instances.push(TestInstance{.pass = p, .run = run, .runIndex = r, .quad = quads[i], .view = view});
            }
        }
    }
    return instances;
}

// A renderer on the test executor and a memory device, with a frame, which plans and checks plays.
struct TestRenderer {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    TestExecutor* executor = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrDrawFrame* frame = nullptr;

    explicit TestRenderer(PrDrawExecutorFlags flags = PrDrawExecutorFlag_ReadsDestination,
            const PrDrawRendererOptions* options = nullptr) {
        executor = create<TestExecutor>();
        executor->destroyFn = [](PrDrawExecutor* e) { destroy(static_cast<TestExecutor*>(e)); };
        executor->name = "test";
        executor->capabilities = PrDrawCapabilities{.flags = flags, .maxSurfaceSide = 4096};
        executor->device = device;
        executor->frameCreateFn = [](PrDrawExecutor* e) -> PrDrawExecutorFrame* {
            TestExecutorFrame* f = create<TestExecutorFrame>();
            f->executor = static_cast<TestExecutor*>(e);
            ++f->executor->frames;
            f->destroyFn = [](PrDrawExecutorFrame* frame) {
                TestExecutorFrame* t = static_cast<TestExecutorFrame*>(frame);
                --t->executor->frames;
                destroy(t);
            };
            f->prepareFn = [](PrDrawExecutorFrame* frame, const PrDrawPlan* plan, const PrDrawTarget*) -> PrStatus {
                TestExecutor& t = *static_cast<TestExecutorFrame*>(frame)->executor;
                ++t.prepares;
                t.plans.push(plan->id);
                for (uint32_t i = 0; i < plan->releaseCount; ++i)
                    t.released.push(plan->releases[i]);
                return PrStatus_Ok;
            };
            f->renderFn = [](PrDrawExecutorFrame* frame, const PrDrawPlan*, PrGpuPass*, PrIVec2) {
                ++static_cast<TestExecutorFrame*>(frame)->executor->renders;
            };
            return f;
        };
        REQUIRE(prDrawRendererCreate(executor, options, &renderer) == PrStatus_Ok);
        frame = prDrawFrameCreate(renderer);
    }

    ~TestRenderer() {
        prDrawFrameDestroy(frame);
        prDrawRendererDestroy(renderer);
        prGpuDeviceDestroy(device);
    }

    // Prepares the play into `extent` pixels and submits, or cancels, its commands, and returns the checked plan.
    const PrDrawPlan& prepare(const PrDrawPlay& play, PrUVec2 extent = PrUVec2{64, 64},
            PrPixelFormat format = PrPixelFormat_Rgba8, bool cancel = false, PrDrawFrame* into = nullptr) {
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
        PrDrawTarget target{.extent = extent, .format = format, .commands = commands};
        PrDrawFrame* f = into != nullptr ? into : frame;
        REQUIRE(prDrawFramePrepare(f, &play, &target) == PrStatus_Ok);
        if (cancel)
            prGpuCommandsCancel(commands);
        else
            prGpuCommandsSubmit(commands);
        const PrDrawPlan* plan = prDrawFramePlan(f);
        REQUIRE(plan != nullptr);
        checkPlan(*plan);
        return *plan;
    }

    const PrDrawPlan& prepare(const PrDrawPicture* picture, PrUVec2 extent = PrUVec2{64, 64}) {
        PrDrawPlay play{.picture = picture};
        return prepare(play, extent);
    }

    // Returns the dump of the picture's plan.
    String dump(const PrDrawPicture* picture, PrUVec2 extent = PrUVec2{64, 64}) {
        return planDump(prepare(picture, extent));
    }
};

} // namespace pr_impl

PR_ASSUME_NONNULL_END
