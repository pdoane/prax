// The AAudio output, Android's.
//
// The output plays through one AAudio stream at a time, which a callback of AAudio's own thread renders. When the
// stream leaves its device (headphones plugged in or out), AAudio reports it on another of its threads, which must not
// close the stream; a thread of the output's own closes it and opens another on the new default device, and starts it
// if the output was started (aaudioShouldReopen). The lock keeps the stream, and what the output is doing, between the
// caller's thread, AAudio's error callback and that thread. The render callback takes no lock.

#include "pr/audio_aaudio.h"

#include "pr/alloc.h"
#include "pr/audio_backend.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/thread.h"

#include "audio/backends/aaudio/src/aaudio_stream.h"

#include <aaudio/AAudio.h>
#include <android/log.h>

namespace pr_impl {

static_assert(kAAudioFormatPcmFloat == AAUDIO_FORMAT_PCM_FLOAT);
static_assert(kAAudioSharingModeShared == AAUDIO_SHARING_MODE_SHARED);
static_assert(kAAudioPerformanceModeLowLatency == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
static_assert(kAAudioUsageAssistanceSonification == AAUDIO_USAGE_ASSISTANCE_SONIFICATION);
static_assert(kAAudioContentTypeSonification == AAUDIO_CONTENT_TYPE_SONIFICATION);
static_assert(kAAudioErrorDisconnected == AAUDIO_ERROR_DISCONNECTED);

namespace {

// How long a stop waits for each of the stream's state changes, in nanoseconds.
constexpr int64_t kStopWaitNanoseconds = 100 * 1000 * 1000;

const char* const kLogTag = "prax";

struct AAudioOutput : PrAudioOutput {
    PrAudioFormat requested;
    PrAudioFormat format;           // what the first stream plays, which every stream after it must play too
    PrAudioRenderFn render;
    void* context;
    PrMutex lock;
    AAudioStream* stream;           // under the lock; null while no stream is open
    int32_t bufferFrames;           // under the lock
    bool started;                   // under the lock
    bool stopping;                  // under the lock
    bool reopening;                 // under the lock
    bool reopenerStarted;           // under the lock: `reopener` has started, and is not yet joined
    PrThread reopener;
};

aaudio_data_callback_result_t renderCallback(AAudioStream*, void* context, void* samples, int32_t frames) {
    AAudioOutput* output = static_cast<AAudioOutput*>(context);
    output->render(output->context, static_cast<float*>(samples), uint32_t(frames));
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

const char* resultText(aaudio_result_t result) {
    return AAudio_convertResultToText(result);
}

// Opens a stream into `output`, which has none. Under the lock. Returns false, and logs why, if AAudio refuses, or the
// stream plays another format than the output's.
bool openStream(AAudioOutput* output);

// Closes the output's stream, if it has one. Under the lock.
void closeStream(AAudioOutput* output) {
    if (output->stream == nullptr)
        return;
    AAudioStream_close(output->stream);
    output->stream = nullptr;
}

// Stops the stream, and returns once its callbacks have stopped. Under the lock.
void stopStream(AAudioStream* stream) {
    if (AAudioStream_requestStop(stream) != AAUDIO_OK)
        return;
    aaudio_stream_state_t state = AAUDIO_STREAM_STATE_STOPPING;
    for (int i = 0; i < 10 && state == AAUDIO_STREAM_STATE_STOPPING; ++i) {
        aaudio_stream_state_t next = AAUDIO_STREAM_STATE_UNINITIALIZED;
        if (AAudioStream_waitForStateChange(stream, state, &next, kStopWaitNanoseconds) != AAUDIO_OK)
            return;
        state = next;
    }
}

// The output's thread that opens the stream again after it left its device.
void reopenRun(void* context) {
    AAudioOutput* output = static_cast<AAudioOutput*>(context);
    prMutexLock(&output->lock);
    if (!output->stopping && output->started) {
        closeStream(output);
        bool playing = openStream(output);
        aaudio_result_t result = playing ? AAudioStream_requestStart(output->stream) : AAUDIO_ERROR_UNAVAILABLE;
        if (result == AAUDIO_OK)
            __android_log_print(ANDROID_LOG_INFO, kLogTag, "audio: the AAudio stream is open again, and plays");
        else
            __android_log_print(ANDROID_LOG_WARN, kLogTag, "audio: the AAudio stream did not open again (%s)",
                resultText(result));
    }
    output->reopening = false;
    prMutexUnlock(&output->lock);
}

// AAudio's report of an error on `stream`, on a thread of its own, where the stream must not be closed.
void errorCallback(AAudioStream* stream, void* context, aaudio_result_t error) {
    AAudioOutput* output = static_cast<AAudioOutput*>(context);
    prMutexLock(&output->lock);
    bool reopen = stream == output->stream &&
        aaudioShouldReopen(error, AAudioRun{output->started, output->stopping, output->reopening});
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "audio: the AAudio stream reports %s%s", resultText(error),
        reopen ? "; opening it again" : "");
    if (reopen) {
        // A thread that opened the stream again before has finished its work, so it is joined at once.
        if (output->reopenerStarted)
            prThreadJoin(&output->reopener);
        output->reopening = true;
        output->reopenerStarted = true;
        prThreadStart(&output->reopener, reopenRun, output);
    }
    prMutexUnlock(&output->lock);
}

bool openStream(AAudioOutput* output) {
    AAudioStreamBuilder* builder = nullptr;
    aaudio_result_t result = AAudio_createStreamBuilder(&builder);
    if (result != AAUDIO_OK) {
        __android_log_print(ANDROID_LOG_WARN, kLogTag, "audio: no AAudio stream builder (%s)", resultText(result));
        return false;
    }
    AAudioRequest request = aaudioRequest(output->requested);
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(builder, request.sampleRate);
    AAudioStreamBuilder_setChannelCount(builder, request.channelCount);
    AAudioStreamBuilder_setFormat(builder, request.format);
    AAudioStreamBuilder_setSharingMode(builder, request.sharingMode);
    AAudioStreamBuilder_setPerformanceMode(builder, request.performanceMode);
    AAudioStreamBuilder_setUsage(builder, request.usage);
    AAudioStreamBuilder_setContentType(builder, request.contentType);
    AAudioStreamBuilder_setDataCallback(builder, renderCallback, output);
    AAudioStreamBuilder_setErrorCallback(builder, errorCallback, output);
    AAudioStream* stream = nullptr;
    result = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);
    if (result != AAUDIO_OK) {
        __android_log_print(ANDROID_LOG_WARN, kLogTag, "audio: AAudio refused the stream (%s)", resultText(result));
        return false;
    }
    PrAudioFormat format = aaudioOpenedFormat(AAudioStream_getSampleRate(stream), AAudioStream_getChannelCount(stream),
        AAudioStream_getFormat(stream));
    bool same = output->format.sampleRate == 0 ||
        (format.sampleRate == output->format.sampleRate && format.channels == output->format.channels);
    if (format.sampleRate == 0 || !same) {
        __android_log_print(ANDROID_LOG_WARN, kLogTag, "audio: the AAudio stream plays %d Hz, %d channels, format %d, "
            "which the output cannot render", AAudioStream_getSampleRate(stream), AAudioStream_getChannelCount(stream),
            AAudioStream_getFormat(stream));
        AAudioStream_close(stream);
        return false;
    }
    int32_t burst = AAudioStream_getFramesPerBurst(stream);
    int32_t capacity = AAudioStream_getBufferCapacityInFrames(stream);
    AAudioStream_setBufferSizeInFrames(stream, aaudioBufferFrames(burst, capacity));
    output->stream = stream;
    output->format = format;
    output->bufferFrames = AAudioStream_getBufferSizeInFrames(stream);
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "audio: AAudio stream open on device %d: %u Hz, %u channels, float, "
        "buffer %d frames (burst %d), performance mode %d, sharing mode %d, usage %d, content type %d",
        AAudioStream_getDeviceId(stream), format.sampleRate, format.channels, output->bufferFrames, burst,
        AAudioStream_getPerformanceMode(stream), AAudioStream_getSharingMode(stream), AAudioStream_getUsage(stream),
        AAudioStream_getContentType(stream));
    return true;
}

bool start(PrAudioOutput* base, PrAudioRenderFn render, void* PR_NULLABLE context) {
    AAudioOutput* output = static_cast<AAudioOutput*>(base);
    output->render = render;
    output->context = context;
    prMutexLock(&output->lock);
    // A stream that left its device while the output was stopped is opened again now.
    if (output->stream != nullptr && AAudioStream_getState(output->stream) == AAUDIO_STREAM_STATE_DISCONNECTED)
        closeStream(output);
    aaudio_result_t result = AAUDIO_ERROR_UNAVAILABLE;
    if (output->stream != nullptr || openStream(output))
        result = AAudioStream_requestStart(output->stream);
    output->started = result == AAUDIO_OK;
    prMutexUnlock(&output->lock);
    if (result != AAUDIO_OK)
        __android_log_print(ANDROID_LOG_WARN, kLogTag, "audio: the AAudio stream did not start (%s)",
            resultText(result));
    return result == AAUDIO_OK;
}

void stop(PrAudioOutput* base) {
    AAudioOutput* output = static_cast<AAudioOutput*>(base);
    prMutexLock(&output->lock);
    output->stopping = true;
    bool join = output->reopenerStarted;
    output->reopenerStarted = false;
    prMutexUnlock(&output->lock);
    // No error callback starts another thread from here on, since the output is stopping.
    if (join)
        prThreadJoin(&output->reopener);
    prMutexLock(&output->lock);
    if (output->started && output->stream != nullptr)
        stopStream(output->stream);
    output->started = false;
    output->stopping = false;
    prMutexUnlock(&output->lock);
}

double latency(PrAudioOutput* base) {
    AAudioOutput* output = static_cast<AAudioOutput*>(base);
    prMutexLock(&output->lock);
    double seconds = aaudioLatency(output->bufferFrames, int32_t(output->format.sampleRate));
    prMutexUnlock(&output->lock);
    return seconds;
}

void destroy(PrAudioOutput* base) {
    AAudioOutput* output = static_cast<AAudioOutput*>(base);
    stop(output);
    prMutexLock(&output->lock);
    closeStream(output);
    prMutexUnlock(&output->lock);
    prMutexReset(&output->lock);
    prMemoryFree(output);
}

PrAudioFormat formatOf(const PrAudioOutput* output) {
    return static_cast<const AAudioOutput*>(output)->format;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrAudioOutput* PR_NULLABLE prAudioAAudioCreate(PrAudioFormat format) {
    AAudioOutput* output = allocZeroed<AAudioOutput>();
    output->requested = format;
    output->destroyFn = destroy;
    output->formatFn = formatOf;
    output->startFn = start;
    output->stopFn = stop;
    output->latencyFn = latency;
    prMutexInit(&output->lock);
    prMutexLock(&output->lock);
    bool opened = openStream(output);
    prMutexUnlock(&output->lock);
    if (!opened) {
        prMutexReset(&output->lock);
        prMemoryFree(output);
        return nullptr;
    }
    return output;
}
