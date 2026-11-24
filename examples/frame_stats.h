// The frame times of the examples that draw with lib/render: the frames' average times on the CPU and on the GPU, and
// the average GPU time of each pass of their graphs, which an example shows or which --stats prints with the pipelines
// that the frame renderers have made.
//
// An example holds a FrameStats in the structure of its window, which is static, so the counters start at zero. It
// calls frameStatsSubmit with each frame's command buffer before it submits it, frameStatsPasses after each
// prGpuGraphBegin of a graph whose passes it times (prGpuGraphSetTiming), and frameStatsReport after each frame.

#pragma once

#include "pr/array.h"
#include "pr/atomic.h"
#include "pr/base.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/print.h"
#include "pr/sort.h"
#include "pr/string.h"
#include "pr/string_view.h"
#include "pr/time.h"

PR_ASSUME_NONNULL_BEGIN

namespace frame_stats {

using namespace pr;

// The GPU time of the passes of one name in a frame, added together, in milliseconds.
struct PassTime {
    String name;
    double milliseconds = 0;
};

// The frames since the last report, and the last report's averages. The device's thread adds each frame's time on the
// GPU once its work is done.
struct FrameStats {
    PrTimePerf reported;
    bool began;
    uint32_t frames;
    double cpuMilliseconds;
    Atomic<uint64_t> gpuNanoseconds;
    Atomic<uint32_t> gpuFrames;
    bool hasAverages;           // a report has been made
    bool hasGpuAverage;         // the device measures time on the GPU
    double cpuAverage;          // milliseconds a frame
    double gpuAverage;          // milliseconds a frame

    // The passes' times since the last report, added over `passFrames` timed frames, and the last report's averages,
    // from the most costly.
    uint64_t timedFrames;       // the graph's count of timed frames that frameStatsPasses last saw
    uint32_t passFrames;
    Array<PassTime> passTotals;
    Array<PassTime> passAverages;
};

// The pipelines that an example's frame renderers have made, and the seconds that making them took.
struct FramePipelines {
    uint32_t count;
    double seconds;
};

// The seconds between reports.
constexpr double kFrameStatsSeconds = 1;

// The most passes that --stats prints in a report.
constexpr uint32_t kFrameStatsPrintedPasses = 16;

// Adds a frame to the report: the milliseconds that the thread spent on it, and its time on the GPU once the work of
// `commands` is done. `stats` must outlive that work.
inline void frameStatsSubmit(FrameStats& stats, PrGpuCommands* commands, double cpuMilliseconds) {
    stats.cpuMilliseconds += cpuMilliseconds;
    ++stats.frames;
    prGpuCommandsOnDone(commands, [](void* PR_NULLABLE context, PrGpuOutcome outcome, double seconds) {
        if (outcome != PrGpuOutcome_Done)
            return;
        FrameStats& held = *static_cast<FrameStats*>(context);
        held.gpuNanoseconds.fetchAdd(uint64_t(seconds * 1e9));
        held.gpuFrames.fetchAdd(1);
    }, &stats);
}

// Adds the pass times of the graph's latest timed frame to the report, by the passes' names, if the graph has timed a
// frame since the last call. Called after prGpuGraphBegin, which takes the times of the frames that are done.
inline void frameStatsPasses(FrameStats& stats, const PrGpuGraph* graph) {
    uint64_t timed = prGpuGraphTimedFrames(graph);
    if (timed == stats.timedFrames)
        return;
    stats.timedFrames = timed;
    ++stats.passFrames;
    uint32_t count = prGpuGraphPassTimes(graph, nullptr, 0);
    Array<PrGpuGraphPassTime> times(count);
    prGpuGraphPassTimes(graph, times.begin(), count);
    for (const PrGpuGraphPassTime& time : times) {
        PassTime* found = nullptr;
        for (PassTime& total : stats.passTotals) {
            if (total.name == time.name)
                found = &total;
        }
        if (found == nullptr) {
            stats.passTotals.push(PassTime{.name = time.name});
            found = &stats.passTotals[stats.passTotals.count() - 1];
        }
        found->milliseconds += time.milliseconds;
    }
}

// Averages the frames' times since the last report into `stats`, once kFrameStatsSeconds have passed. With `prints`, it
// prints them with the pipelines that the frame renderers have made, and the most costly passes. A device without
// timestamps reports no time on the GPU. `name` is the example's.
inline void frameStatsReport(FrameStats& stats, PrStringView name, PrGpuDevice* device, FramePipelines pipelines, bool prints) {
    PrTimePerf now = prTimePerfNow();
    if (!stats.began) {
        stats.began = true;
        stats.reported = now;
    }
    if (prTimePerfSeconds(stats.reported, now) < kFrameStatsSeconds || stats.frames == 0)
        return;
    uint64_t gpuNanoseconds = stats.gpuNanoseconds.exchange(0);
    uint32_t gpuFrames = stats.gpuFrames.exchange(0);
    PrGpuDeviceInfo info = prGpuDeviceInfo(device);
    stats.hasAverages = true;
    stats.hasGpuAverage = (info.features & PrGpuFeatureFlag_Timestamps) != 0 && gpuFrames != 0;
    stats.cpuAverage = stats.cpuMilliseconds / stats.frames;
    stats.gpuAverage = gpuFrames != 0 ? double(gpuNanoseconds) / 1e6 / gpuFrames : 0;
    stats.passAverages.clear();
    for (const PassTime& total : stats.passTotals)
        stats.passAverages.push(PassTime{.name = total.name, .milliseconds = total.milliseconds / stats.passFrames});
    sortItems(stats.passAverages.span(), [](const PassTime& a, const PassTime& b) {
        return a.milliseconds > b.milliseconds;
    });
    if (prints && stats.hasGpuAverage) {
        print("{}: cpu {:.2f} ms, gpu {:.2f} ms a frame over {} frames, {} pipelines made in {:.1f} ms\n", name,
            stats.cpuAverage, stats.gpuAverage, stats.frames, pipelines.count, pipelines.seconds * 1e3);
    } else if (prints) {
        print("{}: cpu {:.2f} ms a frame over {} frames, {} pipelines made in {:.1f} ms\n", name, stats.cpuAverage,
            stats.frames, pipelines.count, pipelines.seconds * 1e3);
    }
    for (uint32_t i = 0; prints && i < stats.passAverages.count() && i < kFrameStatsPrintedPasses; ++i)
        print("{}:   {:8.3f} ms  {}\n", name, stats.passAverages[i].milliseconds, stats.passAverages[i].name);
    stats.reported = now;
    stats.frames = 0;
    stats.cpuMilliseconds = 0;
    stats.passFrames = 0;
    stats.passTotals.clear();
}

} // namespace frame_stats

PR_ASSUME_NONNULL_END
