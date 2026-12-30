#include "pr/audio.h"
#include "pr/audio_memory.h"
#include "pr/audio_select.h"
#include "pr/thread.h"
#include "pr/time.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestAudioCApi(void);

namespace pr_impl {

namespace {

// The renders of an output: the frames of each, and the output's clock as each began.
struct Renders {
    PrAudioOutput* output;
    Array<uint32_t> frames;
    Array<PrClockTime> times;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public headers compile as C") {
    CHECK(prTestAudioCApi() == 0);
}

TEST_CASE("a backend's name round trips, ignoring case") {
    CHECK(prBackendFromName(prAudioOutputSelectInterface(), "MEMORY") == PrAudioOutputBackend_Memory);
    CHECK(prBackendName(prAudioOutputSelectInterface(), PrAudioOutputBackend_Memory) == "memory");
    CHECK(prBackendFromName(prAudioOutputSelectInterface(), "nothing") == PrAudioOutputBackend_Count);
}

TEST_CASE("a memory output keeps what it renders on its own thread, at the pace of its clock" *
        doctest::skip(!prThreadSupported())) {
    TestClock clock;
    PrAudioOutput* output =
        prAudioOutputCreate(PrAudioOutputBackend_Memory, PrAudioFormat{48000, 2}, PrAudioUsage_Media, clock.get());
    REQUIRE(output != nullptr);
    CHECK(prAudioOutputLatency(output) == 0);
    CHECK(!prAudioOutputIsHostPaced(output));
    PrAudioRenderFn render = [](void*, float* samples, uint32_t frames) {
        for (uint32_t i = 0; i < frames * 2; ++i)
            samples[i] = 0.5f;
    };
    REQUIRE(prAudioOutputStart(output, render, nullptr));
    prClockManualAdvance(clock.get(), 100);
    prAudioOutputStop(output);
    // The output holds every frame of the time that it ran, however late its thread ran.
    uint64_t frames = prAudioMemoryFrameCount(output);
    CHECK(frames == 4800);
    CHECK(prAudioMemorySamples(output)[frames * 2 - 1] == 0.5f);
    prAudioOutputDestroy(output);
}

TEST_CASE("a memory output that its host paces renders on the host's thread as its clock moves") {
    TestClock clock;
    PrAudioOutput* output = prAudioMemoryCreate(PrAudioFormat{48000, 1}, PrAudioMemoryPace_Host, clock.get());
    CHECK(prAudioOutputIsHostPaced(output));
    // A stopped output's time is its clock's.
    CHECK(prAudioOutputNow(output) == clock.at(kTestMilliseconds));
    Renders renders{.output = output};
    PrAudioRenderFn render = [](void* context, float* samples, uint32_t frames) {
        Renders* r = static_cast<Renders*>(context);
        r->frames.push(frames);
        r->times.push(prAudioOutputNow(r->output));
        for (uint32_t i = 0; i < frames; ++i)
            samples[i] = 0.5f;
    };
    REQUIRE(prAudioOutputStart(output, render, &renders));
    CHECK(renders.frames.isEmpty());
    prClockManualAdvance(clock.get(), 100);
    prAudioMemoryAdvance(output, prClockNow(clock.get()));
    uint64_t total = 0;
    for (uint32_t i = 0; i < renders.frames.count(); ++i) {
        // Each render begins where the frames before it end.
        CHECK(renders.times[i] - clock.at(kTestMilliseconds) == doctest::Approx(double(total) / 48));
        total += renders.frames[i];
    }
    CHECK(total == 4800);
    CHECK(prAudioOutputNow(output) - clock.at(kTestMilliseconds + 100) == doctest::Approx(0));
    prAudioOutputStop(output);
    CHECK(prAudioMemoryFrameCount(output) == 4800);
    // A stopped output renders nothing.
    prClockManualAdvance(clock.get(), 100);
    prAudioMemoryAdvance(output, prClockNow(clock.get()));
    CHECK(prAudioMemoryFrameCount(output) == 4800);
    prAudioOutputDestroy(output);
}
