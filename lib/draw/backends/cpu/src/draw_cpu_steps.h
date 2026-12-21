// Filter steps for the CPU executor (PrDrawPlanStep, whose values and data pr/draw_plan.h lays out), and the loops that
// spread work over threads.

#pragma once

#include "pr/draw_plan.h"
#include "pr/task.h"

#include "draw/backends/cpu/src/draw_cpu_pixels.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The threads that a loop runs on: the pool's, up to `width`, or the caller's alone without a pool.
struct DrawCpuTasks {
    PrTaskPool* PR_NULLABLE pool;
    uint32_t width;
};

// Calls `fn(index, thread)` for every index below `count`, on the tasks' threads, and returns when all have returned.
template <typename F>
void drawCpuForEach(const DrawCpuTasks& tasks, uint32_t count, F fn) {
    if (tasks.pool == nullptr || tasks.width < 2 || count < 2) {
        for (uint32_t i = 0; i < count; ++i)
            fn(i, 0u);
        return;
    }
    prTaskPoolRun(tasks.pool, count, tasks.width, [](void* PR_NULLABLE context, uint32_t index, uint32_t thread) {
        (*static_cast<F*>(context))(index, thread);
    }, &fn);
}

// Computes a pass's steps in order (pr/draw_plan.h) into `out`, the pixels of the pass's surface: the last step's box
// from its inputs, transparent elsewhere. `inputs` holds three input views for each step, null where it has none or
// reads an earlier step's result, and `data` is the plan's step data.
void drawCpuRunSteps(const PrDrawPlanStep* steps, uint32_t count, const float* PR_NULLABLE data,
    const DrawCpuView* PR_NULLABLE const* PR_NONNULL inputs, const DrawCpuPixels& out, const DrawCpuTasks& tasks);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
