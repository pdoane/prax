// The AAudio output's decisions without AAudio (aaudio_stream.h): what it asks a stream for, the format and buffer it
// keeps of what a stream gives, and when it opens a stream again. No device, no thread and no clock.

#include "pr/audio.h"
#include "pr/audio_select.h"

#include "audio/backends/aaudio/src/aaudio_stream.h"

#include "tools/harness/test.h"

using namespace pr_impl;

TEST_CASE("the AAudio backend's name round trips, ignoring case") {
    CHECK(prBackendFromName(prAudioOutputSelectInterface(), "AAUDIO") == PrAudioOutputBackend_AAudio);
    CHECK(prBackendName(prAudioOutputSelectInterface(), PrAudioOutputBackend_AAudio) == "aaudio");
}

TEST_CASE("an AAudio output asks for floats of its format, shared, at low latency, as a sonification") {
    AAudioRequest request = aaudioRequest(PrAudioFormat{48000, 2});
    CHECK(request.sampleRate == 48000);
    CHECK(request.channelCount == 2);
    CHECK(request.format == kAAudioFormatPcmFloat);
    CHECK(request.sharingMode == kAAudioSharingModeShared);
    CHECK(request.performanceMode == kAAudioPerformanceModeLowLatency);
    // A sonification mixes with what other apps play, and follows the ringer's volume and silent mode.
    CHECK(request.usage == kAAudioUsageAssistanceSonification);
    CHECK(request.contentType == kAAudioContentTypeSonification);
    AAudioRequest mono = aaudioRequest(PrAudioFormat{44100, 1});
    CHECK(mono.sampleRate == 44100);
    CHECK(mono.channelCount == 1);
}

TEST_CASE("an AAudio output plays the format that its stream reports, and refuses one that it cannot render") {
    PrAudioFormat format = aaudioOpenedFormat(48000, 2, kAAudioFormatPcmFloat);
    CHECK(format.sampleRate == 48000);
    CHECK(format.channels == 2);
    format = aaudioOpenedFormat(44100, kPrAudioMaxChannels, kAAudioFormatPcmFloat);
    CHECK(format.sampleRate == 44100);
    CHECK(format.channels == kPrAudioMaxChannels);
    // Not floats (AAUDIO_FORMAT_PCM_I16 is 1), no rate, no channels, or too many.
    CHECK(aaudioOpenedFormat(48000, 2, 1).sampleRate == 0);
    CHECK(aaudioOpenedFormat(0, 2, kAAudioFormatPcmFloat).sampleRate == 0);
    CHECK(aaudioOpenedFormat(48000, 0, kAAudioFormatPcmFloat).sampleRate == 0);
    CHECK(aaudioOpenedFormat(48000, kPrAudioMaxChannels + 1, kAAudioFormatPcmFloat).sampleRate == 0);
    CHECK(aaudioOpenedFormat(48000, kPrAudioMaxChannels + 1, kAAudioFormatPcmFloat).channels == 0);
}

TEST_CASE("an AAudio output's buffer is two bursts, within the stream's capacity") {
    CHECK(aaudioBufferFrames(192, 3072) == 384);
    CHECK(aaudioBufferFrames(96, 192) == 192);
    CHECK(aaudioBufferFrames(256, 384) == 384);
    // A stream without a burst keeps its capacity; one without a capacity takes the two bursts.
    CHECK(aaudioBufferFrames(0, 3072) == 3072);
    CHECK(aaudioBufferFrames(192, 0) == 384);
}

TEST_CASE("an AAudio output's latency is its buffer's time") {
    CHECK(aaudioLatency(384, 48000) == doctest::Approx(0.008));
    CHECK(aaudioLatency(960, 48000) == doctest::Approx(0.02));
    CHECK(aaudioLatency(384, 0) == 0);
}

TEST_CASE("an AAudio output opens its stream again once when the stream leaves its device while it plays") {
    AAudioRun playing{.started = true, .stopping = false, .reopening = false};
    CHECK(aaudioShouldReopen(kAAudioErrorDisconnected, playing));
    // Any other error (AAUDIO_ERROR_INTERNAL is -896, AAUDIO_ERROR_TIMEOUT -885) is left to the stream.
    CHECK(!aaudioShouldReopen(-896, playing));
    CHECK(!aaudioShouldReopen(-885, playing));
    // A stopped output opens its stream again when it starts; one that is stopping is stopped.
    CHECK(!aaudioShouldReopen(kAAudioErrorDisconnected, AAudioRun{.started = false, .stopping = false, .reopening = false}));
    CHECK(!aaudioShouldReopen(kAAudioErrorDisconnected, AAudioRun{.started = true, .stopping = true, .reopening = false}));
    // A second report of the same loss, while the stream opens again, opens no other.
    CHECK(!aaudioShouldReopen(kAAudioErrorDisconnected, AAudioRun{.started = true, .stopping = false, .reopening = true}));
}
