// The AAudio output.

#include "pr/audio_android.h"

#include "pr/alloc.h"
#include "pr/atomic.h"
#include "pr/audio_backend.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/thread.h"

#include "audio/backends/shared/src/audio_shared_silence.h"

#include <aaudio/AAudio.h>
#include <time.h>

namespace pr_impl {

namespace {

constexpr double kNanosecondsPerSecond = 1e9;

// The longest wait for a stream to stop, in nanoseconds.
constexpr int64_t kStopWait = 200'000'000;

// The time between attempts to open a stream while the system has no device, in milliseconds.
constexpr double kOpenInterval = 1000;

// The bit of `gate` that keeps the stream's callback from rendering. The bits below it count the callbacks inside.
constexpr uint32_t kGateClosed = 0x80000000u;

// A stream belongs to the device that it was opened on, so when the route changes, the stream reports that it is lost,
// and the output opens another. AAudio reports it on a thread that may not close the stream, so the output's own thread
// does. Only that thread uses the stream while the output runs, and only the caller otherwise, so neither calls AAudio
// under the lock, which a callback of AAudio's takes.
struct AndroidOutput : PrAudioOutput {
    PrAudioFormat format;
    PrAudioUsage usage;
    bool running;
    AAudioStream* PR_NULLABLE stream;       // null while the system has no device
    PrAudioRenderFn render;
    void* PR_NULLABLE context;
    Atomic<uint32_t> gate;
    Atomic<double> latency;                 // in seconds

    int32_t underruns;                      // the data callback's: those that the buffer has grown for

    PrThread thread;
    PrMutex lock;
    PrCondition changed;
    bool stopping;                          // under the lock
    bool lost;                              // under the lock: the stream has left its device
};

// Reads the time from now until the first frame of the running callback is heard, once the device reports what it has
// played. Each callback reads it, because the callbacks of a long buffer come in groups, whose later ones render
// further ahead.
void measureLatency(AndroidOutput* output, AAudioStream* stream) {
    int64_t played = 0;
    int64_t playedAt = 0;
    if (AAudioStream_getTimestamp(stream, CLOCK_MONOTONIC, &played, &playedAt) != AAUDIO_OK)
        return;
    int64_t written = AAudioStream_getFramesWritten(stream);
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double elapsed = double(int64_t(now.tv_sec) * 1'000'000'000 + now.tv_nsec - playedAt) / kNanosecondsPerSecond;
    double latency = double(written - played) / output->format.sampleRate - elapsed;
    if (latency > 0)
        output->latency.store(latency);
}

// Lengthens the buffer of a stream of low latency by a burst for each time that it ran out.
void growBuffer(AndroidOutput* output, AAudioStream* stream) {
    int32_t underruns = AAudioStream_getXRunCount(stream);
    if (underruns <= output->underruns)
        return;
    output->underruns = underruns;
    AAudioStream_setBufferSizeInFrames(stream,
        AAudioStream_getBufferSizeInFrames(stream) + AAudioStream_getFramesPerBurst(stream));
}

aaudio_data_callback_result_t dataCallback(AAudioStream* stream, void* context, void* samples, int32_t frames) {
    AndroidOutput* output = static_cast<AndroidOutput*>(context);
    if ((output->gate.fetchAdd(1) & kGateClosed) == 0) {
        measureLatency(output, stream);
        if (output->usage != PrAudioUsage_Media)
            growBuffer(output, stream);
        output->render(output->context, static_cast<float*>(samples), uint32_t(frames));
    } else {
        prMemZero(samples, size_t(frames) * output->format.channels * sizeof(float));
    }
    output->gate.fetchSub(1);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void errorCallback(AAudioStream*, void* context, aaudio_result_t) {
    AndroidOutput* output = static_cast<AndroidOutput*>(context);
    prMutexLock(&output->lock);
    output->lost = true;
    prConditionSignal(&output->changed);
    prMutexUnlock(&output->lock);
}

// Returns once the stream's callback renders no more, and stops the stream.
void stopStream(AndroidOutput* output) {
    output->gate.fetchAdd(kGateClosed);
    while (output->gate.load() != kGateClosed)
        prThreadSleep(1);
    AAudioStream* stream = output->stream;
    if (stream == nullptr || AAudioStream_requestStop(stream) != AAUDIO_OK)
        return;
    aaudio_stream_state_t state = AAUDIO_STREAM_STATE_STOPPING;
    AAudioStream_waitForStateChange(stream, state, &state, kStopWait);
}

void closeStream(AndroidOutput* output) {
    if (output->stream != nullptr)
        AAudioStream_close(output->stream);
    output->stream = nullptr;
}

// Opens a stream, with none open. Returns false if the system has no device, or refuses the format.
bool openStream(AndroidOutput* output) {
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK)
        return false;
    PrAudioFormat format = output->format;
    AAudioStreamBuilder_setSampleRate(builder, int32_t(format.sampleRate));
    AAudioStreamBuilder_setChannelCount(builder, int32_t(format.channels));
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    switch (output->usage) {
        case PrAudioUsage_Game:
            AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_GAME);
            break;
        case PrAudioUsage_Interface:
            AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_ASSISTANCE_SONIFICATION);
            AAudioStreamBuilder_setContentType(builder, AAUDIO_CONTENT_TYPE_SONIFICATION);
            break;
        default:
            AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_MEDIA);
            break;
    }
    bool low = output->usage != PrAudioUsage_Media;
    if (low)
        AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setDataCallback(builder, dataCallback, output);
    AAudioStreamBuilder_setErrorCallback(builder, errorCallback, output);
    aaudio_result_t result = AAudioStreamBuilder_openStream(builder, &output->stream);
    AAudioStreamBuilder_delete(builder);
    if (result != AAUDIO_OK) {
        output->stream = nullptr;
        return false;
    }
    AAudioStream* stream = output->stream;
    if (AAudioStream_getFormat(stream) != AAUDIO_FORMAT_PCM_FLOAT ||
            AAudioStream_getSampleRate(stream) != int32_t(format.sampleRate) ||
            AAudioStream_getChannelCount(stream) != int32_t(format.channels)) {
        closeStream(output);
        return false;
    }
    // Two bursts are the fewest that play without a gap when a callback comes late.
    if (low)
        AAudioStream_setBufferSizeInFrames(stream, 2 * AAudioStream_getFramesPerBurst(stream));
    output->underruns = 0;
    output->latency.store(double(AAudioStream_getBufferSizeInFrames(stream)) / format.sampleRate);
    return true;
}

bool startStream(AndroidOutput* output) {
    output->gate.fetchSub(kGateClosed);
    if (AAudioStream_requestStart(output->stream) == AAUDIO_OK)
        return true;
    output->gate.fetchAdd(kGateClosed);
    return false;
}

// Opens a stream in place of the one that is open, and starts it. Returns false, with none open, if it cannot.
bool openStarted(AndroidOutput* output) {
    closeStream(output);
    prMutexLock(&output->lock);
    output->lost = false;
    prMutexUnlock(&output->lock);
    if (openStream(output) && startStream(output))
        return true;
    closeStream(output);
    return false;
}

// Renders in real time, dropping the samples, until a stream opens or the output stops.
void renderSilently(AndroidOutput* output) {
    PrClockTime tried = prClockNow(output->clock);
    AudioSharedSilence silence{tried, 0};
    while (true) {
        prMutexLock(&output->lock);
        if (!output->stopping)
            prConditionWaitFor(&output->changed, &output->lock, kAudioSharedSilentWait);
        bool stopping = output->stopping;
        prMutexUnlock(&output->lock);
        if (stopping)
            return;
        PrClockTime now = prClockNow(output->clock);
        if (now - tried >= kOpenInterval) {
            if (openStarted(output))
                return;
            tried = now;
        }
        audioSharedSilenceRender(&silence, now, output->format, output->render, output->context);
    }
}

// The output's thread, which replaces a stream that is lost.
void followRoute(AndroidOutput* output) {
    while (true) {
        prMutexLock(&output->lock);
        while (!output->stopping && !output->lost)
            prConditionWait(&output->changed, &output->lock);
        bool stopping = output->stopping;
        prMutexUnlock(&output->lock);
        if (stopping)
            return;
        stopStream(output);
        if (!openStarted(output))
            renderSilently(output);
    }
}

bool start(PrAudioOutput* base, PrAudioRenderFn render, void* PR_NULLABLE context) {
    AndroidOutput* output = static_cast<AndroidOutput*>(base);
    output->render = render;
    output->context = context;
    output->stopping = false;
    prMutexLock(&output->lock);
    bool lost = output->lost;
    prMutexUnlock(&output->lock);
    // The stream may have left its device while the output was stopped, and then does not start.
    if ((output->stream == nullptr || lost || !startStream(output)) && !openStarted(output))
        return false;
    output->running = true;
    prThreadStart(&output->thread, [](void* context) { followRoute(static_cast<AndroidOutput*>(context)); }, output);
    return true;
}

void stop(PrAudioOutput* base) {
    AndroidOutput* output = static_cast<AndroidOutput*>(base);
    if (!output->running)
        return;
    prMutexLock(&output->lock);
    output->stopping = true;
    prConditionSignal(&output->changed);
    prMutexUnlock(&output->lock);
    prThreadJoin(&output->thread);
    if (output->stream != nullptr)
        stopStream(output);
    output->running = false;
}

double latency(PrAudioOutput* base) {
    return static_cast<AndroidOutput*>(base)->latency.load();
}

void destroy(PrAudioOutput* base) {
    AndroidOutput* output = static_cast<AndroidOutput*>(base);
    stop(output);
    closeStream(output);
    prConditionReset(&output->changed);
    prMutexReset(&output->lock);
    prMemoryFree(output);
}

PrAudioFormat formatOf(const PrAudioOutput* output) {
    return static_cast<const AndroidOutput*>(output)->format;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrAudioOutput* PR_NULLABLE prAudioAndroidCreate(PrAudioFormat format, PrAudioUsage usage, const PrClock* clock) {
    AndroidOutput* output = allocZeroed<AndroidOutput>();
    output->format = format;
    output->usage = usage;
    output->clock = clock;
    output->destroyFn = destroy;
    output->formatFn = formatOf;
    output->startFn = start;
    output->stopFn = stop;
    output->latencyFn = latency;
    output->gate.store(kGateClosed);
    prMutexInit(&output->lock);
    prConditionInit(&output->changed);
    if (!openStream(output)) {
        destroy(output);
        return nullptr;
    }
    return output;
}
