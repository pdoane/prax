// The AAudio output's decisions, without AAudio: what it asks a stream for, the format and buffer it keeps of what the
// stream gives, and when it opens a stream again. No NDK header, so that its tests run on any Linux, and through qemu's
// user mode in Android's own build. audio_aaudio.cpp checks each of AAudio's values here against <aaudio/AAudio.h>.

#pragma once

#include "pr/audio.h"
#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// AAudio's values that the output uses.
constexpr int32_t kAAudioFormatPcmFloat = 2;                // AAUDIO_FORMAT_PCM_FLOAT
constexpr int32_t kAAudioSharingModeShared = 1;             // AAUDIO_SHARING_MODE_SHARED
constexpr int32_t kAAudioPerformanceModeLowLatency = 12;    // AAUDIO_PERFORMANCE_MODE_LOW_LATENCY
constexpr int32_t kAAudioUsageAssistanceSonification = 13;  // AAUDIO_USAGE_ASSISTANCE_SONIFICATION
constexpr int32_t kAAudioContentTypeSonification = 4;       // AAUDIO_CONTENT_TYPE_SONIFICATION
constexpr int32_t kAAudioErrorDisconnected = -899;          // AAUDIO_ERROR_DISCONNECTED

// What the output asks a stream builder for: interleaved floats of the caller's format, in shared mode at low latency,
// as a sonification, which mixes with other apps and follows the ringer's volume and silent mode.
struct AAudioRequest {
    int32_t sampleRate;
    int32_t channelCount;
    int32_t format;
    int32_t sharingMode;
    int32_t performanceMode;
    int32_t usage;
    int32_t contentType;
};

// The request for an output of `format`.
AAudioRequest aaudioRequest(PrAudioFormat format);

// The format that an opened stream plays, from what it reports: its rate, its channels and its sample format. A zero
// format ({0, 0}) is a stream that the output cannot render to: not of floats, without a rate, or with no channels or
// more than kPrAudioMaxChannels.
PrAudioFormat aaudioOpenedFormat(int32_t sampleRate, int32_t channelCount, int32_t format);

// The frames of the stream's buffer that the output plays ahead: two bursts, the least that does not glitch when a
// callback is late by up to a burst, within the stream's capacity. A stream that reports no burst keeps its capacity.
int32_t aaudioBufferFrames(int32_t framesPerBurst, int32_t capacity);

// The time that a buffer of `bufferFrames` takes to play, in seconds: the output's latency. Zero without a rate.
double aaudioLatency(int32_t bufferFrames, int32_t sampleRate);

// What the output is doing when its stream reports an error.
struct AAudioRun {
    bool started;       // the caller started it, and has not stopped it
    bool stopping;      // the caller is stopping it, or destroying it
    bool reopening;     // a stream is being opened again already
};

// Whether a stream's error opens a stream again: the stream left its device (AAUDIO_ERROR_DISCONNECTED: headphones
// plugged in or out, a Bluetooth device gone), while the output plays and no one stops it, once. Any other error, a
// stopped output's, or a second of the same loss, does not: a stopped output opens its stream again when it starts.
bool aaudioShouldReopen(int32_t error, AAudioRun run);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
