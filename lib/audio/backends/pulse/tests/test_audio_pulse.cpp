// The PulseAudio output over a server of the tests' own, which stands in for libpulse and answers as the loop turns. No
// library, no device and no time: a wait moves the test's clock.

#include "pr/array.h"
#include "pr/audio.h"
#include "pr/audio_select.h"
#include "pr/mutex.h"
#include "pr/thread.h"

#include "audio/backends/pulse/src/pulse_api.h"
#include "audio/backends/pulse/src/pulse_output.h"
#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

// What libpulse keeps to itself, which is the tests' own here.
struct pa_mainloop {};
struct pa_context {
    pa_context_state_t state;
};
struct pa_stream {
    pa_stream_state_t state;
};
struct pa_operation {};
struct pa_proplist {};

namespace pr_impl {

namespace {

constexpr PrAudioFormat kStereo{48000, 2};

// The server, and what the output did with it.
struct Server {
    TestClock clock;

    // How it behaves.
    bool runs = true;
    bool answers = true;
    const char* device = "speakers";
    bool refusesFormat = false;
    size_t memory = 256;            // the most bytes that the stream gives at once
    size_t wanted = 0;              // the bytes that it wants

    // What it holds.
    pa_mainloop loop;
    pa_mainloop_api loopApi;
    pa_context context{};
    pa_stream stream{};
    pa_operation operation;
    pa_proplist properties;
    PrStringView role;
    pa_server_info_cb_t infoFn = nullptr;
    void* infoUser = nullptr;
    int timeout = 0;
    int loops = 0;
    int contexts = 0;
    int streams = 0;
    int connections = 0;            // made so far
    int flags = 0;
    pa_sample_spec spec{};
    pa_buffer_attr buffer{};
    int order = -1;
    float given[1024] = {};
    Array<float> played;

    bool holdsNothing() const { return loops == 0 && contexts == 0 && streams == 0; }
};

// The server of the test that runs, which libpulse's functions have no argument to pass.
Server* server = nullptr;

constexpr PulseApi kApi{
    .mainloop_new = []() -> pa_mainloop* {
        ++server->loops;
        return &server->loop;
    },
    .mainloop_free = [](pa_mainloop*) { --server->loops; },
    .mainloop_get_api = [](pa_mainloop*) { return &server->loopApi; },
    .mainloop_prepare = [](pa_mainloop*, int microseconds) {
        server->timeout = microseconds;
        return 0;
    },
    .mainloop_poll = [](pa_mainloop*) {
        // A server that says nothing leaves the loop waiting for its whole timeout.
        if (server->timeout > 0 && (!server->answers || server->contexts == 0))
            prClockManualAdvance(server->clock.get(), server->timeout / 1e3);
        return 0;
    },
    .mainloop_dispatch = [](pa_mainloop*) {
        if (!server->answers)
            return 0;
        if (server->context.state == PA_CONTEXT_CONNECTING)
            server->context.state = PA_CONTEXT_READY;
        if (server->stream.state == PA_STREAM_CREATING)
            server->stream.state = server->refusesFormat ? PA_STREAM_FAILED : PA_STREAM_READY;
        if (server->infoFn != nullptr) {
            pa_server_info info{};
            info.default_sink_name = server->device;
            pa_server_info_cb_t fn = server->infoFn;
            server->infoFn = nullptr;
            fn(&server->context, &info, server->infoUser);
        }
        return 1;
    },
    .mainloop_wakeup = [](pa_mainloop*) {},
    .context_new = [](pa_mainloop_api*, const char*) -> pa_context* {
        ++server->contexts;
        server->context.state = PA_CONTEXT_UNCONNECTED;
        return &server->context;
    },
    .context_connect = [](pa_context* context, const char*, pa_context_flags_t, const pa_spawn_api*) {
        ++server->connections;
        if (!server->runs)
            return -1;
        context->state = PA_CONTEXT_CONNECTING;
        return 0;
    },
    .context_get_state = [](const pa_context* context) { return context->state; },
    .context_get_server_info = [](pa_context*, pa_server_info_cb_t fn, void* user) -> pa_operation* {
        server->infoFn = fn;
        server->infoUser = user;
        return &server->operation;
    },
    .context_disconnect = [](pa_context*) {},
    .context_unref = [](pa_context*) {
        server->infoFn = nullptr;
        --server->contexts;
    },
    .operation_unref = [](pa_operation*) {},
    .channel_map_init_extend = [](pa_channel_map* map, unsigned channels, pa_channel_map_def_t order) -> pa_channel_map* {
        map->channels = uint8_t(channels);
        server->order = order;
        return map;
    },
    .proplist_new = []() -> pa_proplist* { return &server->properties; },
    .proplist_sets = [](pa_proplist*, const char* key, const char* value) {
        if (PrStringView(key) == PA_PROP_MEDIA_ROLE)
            server->role = value;
        return 0;
    },
    .proplist_free = [](pa_proplist*) {},
    .stream_new_with_proplist = [](pa_context*, const char*, const pa_sample_spec* spec, const pa_channel_map*,
        pa_proplist*) -> pa_stream* {
            ++server->streams;
            server->spec = *spec;
            server->stream.state = PA_STREAM_UNCONNECTED;
            return &server->stream;
        },
    .stream_connect_playback = [](pa_stream* stream, const char*, const pa_buffer_attr* buffer, pa_stream_flags_t flags,
        const pa_cvolume*, pa_stream*) {
            server->buffer = *buffer;
            server->flags = flags;
            stream->state = PA_STREAM_CREATING;
            return 0;
        },
    .stream_get_state = [](const pa_stream* stream) { return stream->state; },
    .stream_writable_size = [](const pa_stream*) { return server->wanted; },
    .stream_begin_write = [](pa_stream*, void** data, size_t* size) {
        *data = server->given;
        *size = *size < server->memory ? *size : server->memory;
        return 0;
    },
    .stream_cancel_write = [](pa_stream*) { return 0; },
    .stream_write = [](pa_stream*, const void* data, size_t size, pa_free_cb_t, int64_t, pa_seek_mode_t) {
        server->played.append(static_cast<const float*>(data), uint32_t(size / sizeof(float)));
        server->wanted -= size;
        return 0;
    },
    .stream_get_latency = [](pa_stream*, pa_usec_t* microseconds, int* negative) {
        *microseconds = 25000;
        *negative = 0;
        return 0;
    },
    .stream_disconnect = [](pa_stream*) { return 0; },
    .stream_unref = [](pa_stream*) { --server->streams; },
};

// The server of a test, for the test's length.
struct Fixture : Server {
    Fixture() { server = this; }
    ~Fixture() { server = nullptr; }

    PulseOutput* create() {
        return static_cast<PulseOutput*>(pulseOutputCreate(&kApi, kStereo, PrAudioUsage_Game, clock.get()));
    }
};

// Renders the numbers from the count in `context` up.
void count(void* PR_NULLABLE context, float* samples, uint32_t frames) {
    uint32_t* next = static_cast<uint32_t*>(context);
    for (uint32_t i = 0; i < frames * kStereo.channels; ++i)
        samples[i] = float((*next)++);
}

// Returns true if what played is the numbers from zero, each once and in order.
bool playedInOrder(const Array<float>& played) {
    for (uint32_t i = 0; i < played.count(); ++i) {
        if (played[i] != float(i))
            return false;
    }
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the PulseAudio backend's name round trips, ignoring case") {
    CHECK(prBackendFromName(prAudioOutputSelectInterface(), "PULSE") == PrAudioOutputBackend_Pulse);
    CHECK(prBackendName(prAudioOutputSelectInterface(), PrAudioOutputBackend_Pulse) == "pulse");
}

TEST_CASE("a PulseAudio output is created where the server has a device, and holds nothing until it starts") {
    Fixture f;
    PulseOutput* output = f.create();
    REQUIRE(output != nullptr);
    CHECK(prAudioOutputFormat(output).sampleRate == 48000);
    CHECK(prAudioOutputFormat(output).channels == 2);
    CHECK(prAudioOutputLatency(output) == doctest::Approx(0.04));
    // The stream that tried the device does not play.
    CHECK((f.flags & PA_STREAM_START_CORKED) != 0);
    CHECK(f.holdsNothing());
    prAudioOutputDestroy(output);
    CHECK(f.holdsNothing());
}

TEST_CASE("a PulseAudio output asks for floats of its format in Windows' order of channels, 40 ms ahead") {
    Fixture f;
    PulseOutput* output = f.create();
    REQUIRE(output != nullptr);
    CHECK(f.role == "game");
    CHECK(f.spec.format == PA_SAMPLE_FLOAT32NE);
    CHECK(f.spec.rate == 48000);
    CHECK(f.spec.channels == 2);
    CHECK(f.order == PA_CHANNEL_MAP_WAVEEX);
    CHECK(f.buffer.tlength == 1920 * 2 * sizeof(float));
    CHECK(f.buffer.maxlength == UINT32_MAX);
    prAudioOutputDestroy(output);
}

TEST_CASE("no PulseAudio output is created without a server, an answer or a device, or in a format that is refused") {
    Fixture f;
    SUBCASE("no server") {
        f.runs = false;
    }
    SUBCASE("a server that does not answer") {
        f.answers = false;
    }
    SUBCASE("the sink that stands in for no device") {
        f.device = "auto_null";
    }
    SUBCASE("no default device") {
        f.device = nullptr;
    }
    SUBCASE("the placeholder for no default device") {
        f.device = "@DEFAULT_SINK@";
    }
    SUBCASE("a refused format") {
        f.refusesFormat = true;
    }
    CHECK(f.create() == nullptr);
    CHECK(f.holdsNothing());
}

TEST_CASE("a PulseAudio output renders what the server wants, in as many parts as the stream's memory needs") {
    Fixture f;
    PulseOutput* output = f.create();
    REQUIRE(output != nullptr);
    uint32_t next = 0;
    REQUIRE(pulseOutputBegin(output, count, &next));
    CHECK((f.flags & PA_STREAM_START_CORKED) == 0);
    f.wanted = 1000 * sizeof(float);
    pulseOutputStep(output);
    CHECK(f.played.count() == 1000);
    // A server that wants nothing gets nothing, and less than a frame is nothing.
    pulseOutputStep(output);
    f.wanted = sizeof(float);
    pulseOutputStep(output);
    CHECK(f.played.count() == 1000);
    f.wanted = 4 * sizeof(float);
    pulseOutputStep(output);
    CHECK(f.played.count() == 1004);
    CHECK(playedInOrder(f.played));
    CHECK(prAudioOutputLatency(output) == doctest::Approx(0.025));
    pulseOutputFinish(output);
    prAudioOutputDestroy(output);
    CHECK(f.holdsNothing());
}

TEST_CASE("a PulseAudio output that loses its server or its stream plays on once there is one again") {
    Fixture f;
    PulseOutput* output = f.create();
    REQUIRE(output != nullptr);
    uint32_t next = 0;
    REQUIRE(pulseOutputBegin(output, count, &next));
    f.wanted = 8 * sizeof(float);
    pulseOutputStep(output);
    SUBCASE("the server goes") {
        f.context.state = PA_CONTEXT_FAILED;
    }
    SUBCASE("the stream goes") {
        f.stream.state = PA_STREAM_FAILED;
    }
    f.runs = false;
    int connections = f.connections;
    pulseOutputStep(output);
    CHECK(f.streams == 0);
    CHECK(f.contexts == 0);
    // It renders unheard until it tries again, and again after a try that fails.
    PrClockTime lost = prClockNow(f.clock.get());
    while (f.connections == connections)
        pulseOutputStep(output);
    double silent = prClockNow(f.clock.get()) - lost;
    CHECK(silent >= kPulseRetryMilliseconds);
    CHECK(next == 8 + uint32_t(silent / 1000 * kStereo.sampleRate) * kStereo.channels);
    pulseOutputStep(output);
    CHECK(f.connections == connections + 1);
    f.runs = true;
    while (f.connections == connections + 1)
        pulseOutputStep(output);
    // What plays is from where it is by now.
    CHECK(f.played.count() == 8);
    uint32_t from = next;
    CHECK(from > 8);
    f.wanted = 8 * sizeof(float);
    pulseOutputStep(output);
    REQUIRE(f.played.count() == 16);
    CHECK(f.played[8] == float(from));
    pulseOutputFinish(output);
    prAudioOutputDestroy(output);
    CHECK(f.holdsNothing());
}

TEST_CASE("a PulseAudio output does not start once its device is gone, and starts when it is back") {
    Fixture f;
    PulseOutput* output = f.create();
    REQUIRE(output != nullptr);
    uint32_t next = 0;
    f.device = "auto_null";
    CHECK(!prAudioOutputStart(output, count, &next));
    CHECK(f.holdsNothing());
    f.device = "headphones";
    REQUIRE(pulseOutputBegin(output, count, &next));
    pulseOutputFinish(output);
    prAudioOutputDestroy(output);
}

TEST_CASE("a PulseAudio output renders on a thread of its own from its start to its stop, and starts again" *
        doctest::skip(!prThreadSupported())) {
    Fixture f;
    PulseOutput* output = f.create();
    REQUIRE(output != nullptr);
    // The first render of each start, which the output's thread signals.
    struct Rendered {
        uint32_t next = 0;
        PrMutex lock;
        PrCondition changed;
        bool any = false;
    } rendered;
    prMutexInit(&rendered.lock);
    prConditionInit(&rendered.changed);
    PrAudioRenderFn render = [](void* PR_NULLABLE context, float* samples, uint32_t frames) {
        Rendered* r = static_cast<Rendered*>(context);
        count(&r->next, samples, frames);
        prMutexLock(&r->lock);
        r->any = true;
        prConditionSignal(&r->changed);
        prMutexUnlock(&r->lock);
    };
    for (uint32_t starts = 1; starts <= 2; ++starts) {
        rendered.any = false;
        f.wanted = 16 * sizeof(float);
        REQUIRE(prAudioOutputStart(output, render, &rendered));
        prMutexLock(&rendered.lock);
        while (!rendered.any)
            prConditionWait(&rendered.changed, &rendered.lock);
        prMutexUnlock(&rendered.lock);
        prAudioOutputStop(output);
        CHECK(f.holdsNothing());
        CHECK(f.played.count() == starts * 16);
    }
    CHECK(playedInOrder(f.played));
    prConditionReset(&rendered.changed);
    prMutexReset(&rendered.lock);
    prAudioOutputDestroy(output);
}
