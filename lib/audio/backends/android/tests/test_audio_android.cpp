// The AAudio output, on the device's own output. Every render is silence.

#include "pr/atomic.h"
#include "pr/audio_android.h"
#include "pr/mem.h"
#include "pr/thread.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// Counts the frames that an output renders.
struct Silence {
    uint32_t channels;
    Atomic<uint64_t> frames;
    Atomic<uint32_t> inside;

    explicit Silence(uint32_t channels) : channels(channels) {
        frames.store(0);
        inside.store(0);
    }

    static void render(void* context, float* samples, uint32_t count) {
        Silence* silence = static_cast<Silence*>(context);
        silence->inside.fetchAdd(1);
        prMemZero(samples, size_t(count) * silence->channels * sizeof(float));
        silence->frames.fetchAdd(count);
        silence->inside.fetchSub(1);
    }

    // Returns true once more than `count` frames are rendered, within two seconds.
    bool reaches(uint64_t count) const {
        for (int i = 0; i < 400 && frames.load() <= count; ++i)
            prThreadSleep(5);
        return frames.load() > count;
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an output of each usage renders in real time, and knows its latency") {
    const PrAudioUsage usages[] = {PrAudioUsage_Media, PrAudioUsage_Game, PrAudioUsage_Interface};
    for (PrAudioUsage usage : usages) {
        CAPTURE(usage);
        PrAudioOutput* output = prAudioAndroidCreate(PrAudioFormat{48000, 2}, usage, systemClock());
        REQUIRE(output != nullptr);
        CHECK(prAudioOutputFormat(output).sampleRate == 48000);
        CHECK(prAudioOutputFormat(output).channels == 2);
        CHECK_FALSE(prAudioOutputIsHostPaced(output));
        Silence silence(2);
        REQUIRE(prAudioOutputStart(output, Silence::render, &silence));
        REQUIRE(silence.reaches(9600));
        uint64_t before = silence.frames.load();
        PrClockTime started = prClockNow(systemClock());
        prThreadSleep(1000);
        double seconds = (prClockNow(systemClock()) - started) / 1000;
        double rate = double(silence.frames.load() - before) / seconds;
        CHECK(rate == doctest::Approx(48000).epsilon(0.1));
        double latency = prAudioOutputLatency(output);
        CHECK(latency > 0);
        CHECK(latency < 1);
        MESSAGE("usage " << int(usage) << ": latency " << latency * 1000 << " ms");
        prAudioOutputDestroy(output);
        CHECK(silence.inside.load() == 0);
    }
}

TEST_CASE("an output that is stopped renders nothing, and starts again") {
    PrAudioOutput* output = prAudioAndroidCreate(PrAudioFormat{44100, 1}, PrAudioUsage_Game, systemClock());
    REQUIRE(output != nullptr);
    Silence silence(1);
    for (int i = 0; i < 5; ++i) {
        CAPTURE(i);
        REQUIRE(prAudioOutputStart(output, Silence::render, &silence));
        CHECK(silence.reaches(silence.frames.load() + 2000));
        prAudioOutputStop(output);
        uint64_t stopped = silence.frames.load();
        CHECK(silence.inside.load() == 0);
        prThreadSleep(50);
        CHECK(silence.frames.load() == stopped);
    }
    prAudioOutputDestroy(output);
}

TEST_CASE("an output is destroyed whether or not it started, or as soon as it starts") {
    PrAudioOutput* output = prAudioAndroidCreate(PrAudioFormat{48000, 2}, PrAudioUsage_Media, systemClock());
    REQUIRE(output != nullptr);
    prAudioOutputDestroy(output);
    Silence silence(2);
    output = prAudioAndroidCreate(PrAudioFormat{48000, 2}, PrAudioUsage_Media, systemClock());
    REQUIRE(output != nullptr);
    REQUIRE(prAudioOutputStart(output, Silence::render, &silence));
    prAudioOutputDestroy(output);
    CHECK(silence.inside.load() == 0);
}
