// The PulseAudio output.
//
// The output runs libpulse's loop on a thread of its own, which renders into the memory that the stream shares with the
// server whenever the server wants frames. The server follows the default device and moves the stream when its device
// goes, so the output only has to connect again when the server itself goes, as when it restarts. Until then, it
// renders unheard.

#include "audio/backends/pulse/src/pulse_output.h"

#include "pr/alloc.h"
#include "pr/memory.h"
#include "pr/string_view.h"

namespace pr_impl {

namespace {

// The sink that PulseAudio and PipeWire make while the system has no device, which plays to nothing.
constexpr PrStringView kNoDevice = "auto_null";

size_t frameSize(const PulseOutput* output) {
    return output->format.channels * sizeof(float);
}

// Runs the loop once, waiting up to `milliseconds`, or for as long as nothing happens if it is negative. Returns false
// if the loop fails.
bool turn(PulseOutput* output, double milliseconds) {
    int microseconds = milliseconds < 0 ? -1 : int(milliseconds * 1000) + 1;
    return output->api->mainloop_prepare(output->loop, microseconds) >= 0 &&
        output->api->mainloop_poll(output->loop) >= 0 && output->api->mainloop_dispatch(output->loop) >= 0;
}

// Closes the stream and the connection. What the server has not played is dropped.
void close(PulseOutput* output) {
    if (output->stream != nullptr) {
        output->api->stream_disconnect(output->stream);
        output->api->stream_unref(output->stream);
        output->stream = nullptr;
    }
    if (output->connection != nullptr) {
        output->api->context_disconnect(output->connection);
        output->api->context_unref(output->connection);
        output->connection = nullptr;
    }
}

// The role that the server knows the sounds of `usage` by.
const char* roleOf(PrAudioUsage usage) {
    switch (usage) {
        case PrAudioUsage_Game: return "game";
        case PrAudioUsage_Interface: return "event";
        default: return "music";
    }
}

void serverInfo(pa_context*, const pa_server_info* PR_NULLABLE info, void* PR_NULLABLE user) {
    PulseOutput* output = static_cast<PulseOutput*>(user);
    PrStringView device = info != nullptr ? PrStringView(info->default_sink_name) : PrStringView{};
    output->answered = true;
    // A server that has no default yet names it by the placeholder that a request gives, @DEFAULT_SINK@.
    output->hasDevice = device.size != 0 && device.data[0] != '@' && device != kNoDevice;
}

// Runs the loop until `done` returns true of the output. Returns false if the connection or the stream fails first, the
// server does not answer in time, or the output stops.
bool waitUntil(PulseOutput* output, PrClockTime started, bool (*done)(const PulseOutput* output)) {
    while (!done(output)) {
        double left = kPulseOpenMilliseconds - prClockElapsed(output->clock, started);
        if (left <= 0 || output->stopping.load() || !turn(output, left))
            return false;
        if (output->api->context_get_state(output->connection) > PA_CONTEXT_READY)
            return false;
        if (output->stream != nullptr && output->api->stream_get_state(output->stream) > PA_STREAM_READY)
            return false;
    }
    return true;
}

// Connects to the server and opens a stream on its default device, stopped if `corked`. Returns false if there is no
// server or no device, or the server refuses the format, and leaves what it opened to `close`.
bool open(PulseOutput* output, bool corked) {
    const PulseApi* api = output->api;
    PrClockTime started = prClockNow(output->clock);
    // Without a name, the server shows the program's.
    output->connection = api->context_new(api->mainloop_get_api(output->loop), nullptr);
    if (output->connection == nullptr || api->context_connect(output->connection, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0)
        return false;
    bool connected = waitUntil(output, started, [](const PulseOutput* o) {
        return o->api->context_get_state(o->connection) == PA_CONTEXT_READY;
    });
    if (!connected)
        return false;
    output->answered = false;
    output->hasDevice = false;
    pa_operation* operation = api->context_get_server_info(output->connection, serverInfo, output);
    if (operation == nullptr)
        return false;
    api->operation_unref(operation);
    if (!waitUntil(output, started, [](const PulseOutput* o) { return o->answered; }) || !output->hasDevice)
        return false;
    pa_sample_spec spec{PA_SAMPLE_FLOAT32NE, output->format.sampleRate, uint8_t(output->format.channels)};
    pa_channel_map map{};
    if (api->channel_map_init_extend(&map, output->format.channels, PA_CHANNEL_MAP_WAVEEX) == nullptr)
        return false;
    pa_proplist* properties = api->proplist_new();
    api->proplist_sets(properties, PA_PROP_MEDIA_ROLE, roleOf(output->usage));
    output->stream = api->stream_new_with_proplist(output->connection, "audio", &spec, &map, properties);
    api->proplist_free(properties);
    if (output->stream == nullptr)
        return false;
    pa_buffer_attr buffer{
        .maxlength = UINT32_MAX,
        .tlength = uint32_t(output->format.sampleRate * kPulseBufferMilliseconds / 1000 * frameSize(output)),
        .prebuf = UINT32_MAX,
        .minreq = UINT32_MAX,
        .fragsize = UINT32_MAX,
    };
    int flags = PA_STREAM_INTERPOLATE_TIMING | PA_STREAM_AUTO_TIMING_UPDATE | PA_STREAM_ADJUST_LATENCY |
        (corked ? PA_STREAM_START_CORKED : PA_STREAM_NOFLAGS);
    if (api->stream_connect_playback(output->stream, nullptr, &buffer, pa_stream_flags_t(flags), nullptr, nullptr) < 0)
        return false;
    return waitUntil(output, started, [](const PulseOutput* o) {
        return o->api->stream_get_state(o->stream) == PA_STREAM_READY;
    });
}

// Renders the frames that the server wants, straight into the stream's memory. Returns false if the stream is lost.
bool renderWanted(PulseOutput* output) {
    const PulseApi* api = output->api;
    for (;;) {
        if (output->stopping.load())
            return true;
        size_t wanted = api->stream_writable_size(output->stream);
        if (wanted == SIZE_MAX)
            return false;
        if (wanted < frameSize(output))
            return true;
        // The stream may give less memory than the server wants, and the next pass renders the rest.
        void* samples = nullptr;
        size_t size = wanted;
        if (api->stream_begin_write(output->stream, &samples, &size) < 0 || samples == nullptr)
            return false;
        size_t frames = size / frameSize(output);
        if (frames == 0) {
            api->stream_cancel_write(output->stream);
            return true;
        }
        // The time until the next sample that is written is heard, once the server has said.
        pa_usec_t microseconds = 0;
        int negative = 0;
        if (api->stream_get_latency(output->stream, &microseconds, &negative) >= 0)
            output->latency.store(negative != 0 ? 0 : double(microseconds) / 1e6);
        output->render(output->context, static_cast<float*>(samples), uint32_t(frames));
        if (api->stream_write(output->stream, samples, frames * frameSize(output), nullptr, 0, PA_SEEK_RELATIVE) < 0)
            return false;
    }
}

bool isLost(const PulseOutput* output) {
    return output->api->context_get_state(output->connection) != PA_CONTEXT_READY ||
        output->api->stream_get_state(output->stream) != PA_STREAM_READY;
}

bool start(PrAudioOutput* base, PrAudioRenderFn render, void* PR_NULLABLE context) {
    PulseOutput* output = static_cast<PulseOutput*>(base);
    if (!pulseOutputBegin(output, render, context)) {
        pulseOutputFinish(output);
        return false;
    }
    output->running = true;
    prThreadStart(&output->thread, [](void* PR_NULLABLE user) {
        PulseOutput* running = static_cast<PulseOutput*>(user);
        while (!running->stopping.load())
            pulseOutputStep(running);
    }, output);
    return true;
}

void stop(PrAudioOutput* base) {
    PulseOutput* output = static_cast<PulseOutput*>(base);
    if (!output->running)
        return;
    output->stopping.store(true);
    output->api->mainloop_wakeup(output->loop);
    prThreadJoin(&output->thread);
    pulseOutputFinish(output);
    output->running = false;
}

double latency(PrAudioOutput* base) {
    return static_cast<PulseOutput*>(base)->latency.load();
}

void destroy(PrAudioOutput* base) {
    stop(base);
    prMemoryFree(static_cast<PulseOutput*>(base));
}

PrAudioFormat formatOf(const PrAudioOutput* output) {
    return static_cast<const PulseOutput*>(output)->format;
}

} // namespace

PrAudioOutput* PR_NULLABLE pulseOutputCreate(const PulseApi* api, PrAudioFormat format, PrAudioUsage usage,
        const PrClock* clock) {
    PulseOutput* output = allocZeroed<PulseOutput>();
    output->destroyFn = destroy;
    output->formatFn = formatOf;
    output->startFn = start;
    output->stopFn = stop;
    output->latencyFn = latency;
    output->clock = clock;
    output->api = api;
    output->format = format;
    output->usage = usage;
    output->latency.store(kPulseBufferMilliseconds / 1e3);
    // A stream that never plays shows whether an output can play here.
    output->loop = api->mainloop_new();
    bool opened = output->loop != nullptr && open(output, true);
    pulseOutputFinish(output);
    if (!opened) {
        destroy(output);
        return nullptr;
    }
    return output;
}

bool pulseOutputBegin(PulseOutput* output, PrAudioRenderFn render, void* PR_NULLABLE context) {
    output->render = render;
    output->context = context;
    output->stopping.store(false);
    output->loop = output->api->mainloop_new();
    return output->loop != nullptr && open(output, false);
}

void pulseOutputStep(PulseOutput* output) {
    if (output->stream != nullptr) {
        if (renderWanted(output) && (output->stopping.load() || turn(output, -1)) && !isLost(output))
            return;
        close(output);
        output->lost = prClockNow(output->clock);
        output->silence = AudioSharedSilence{output->lost, 0};
        return;
    }
    if (prClockElapsed(output->clock, output->lost) < kPulseRetryMilliseconds) {
        // A loop that fails returns at once, and the wait is the thread's.
        if (!turn(output, kAudioSharedSilentWait))
            prThreadSleep(kAudioSharedSilentWait);
        if (!output->stopping.load()) {
            audioSharedSilenceRender(&output->silence, prClockNow(output->clock), output->format, output->render,
                output->context);
        }
        return;
    }
    if (!open(output, false)) {
        close(output);
        output->lost = prClockNow(output->clock);
    }
}

void pulseOutputFinish(PulseOutput* output) {
    close(output);
    if (output->loop != nullptr)
        output->api->mainloop_free(output->loop);
    output->loop = nullptr;
}

} // namespace pr_impl
