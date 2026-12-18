// Audio: outputs that play sound on a device.

#include "pr/audio.h"

#include "pr/assert.h"
#include "pr/audio_backend.h"
#include "pr/time.h"

void prAudioOutputDestroy(PrAudioOutput* PR_NULLABLE output) {
    if (output != nullptr)
        output->destroyFn(output);
}

PrAudioFormat prAudioOutputFormat(const PrAudioOutput* output) {
    return output->formatFn(output);
}

bool prAudioOutputStart(PrAudioOutput* output, PrAudioRenderFn render, void* PR_NULLABLE context) {
    return output->startFn(output, render, context);
}

void prAudioOutputStop(PrAudioOutput* output) {
    output->stopFn(output);
}

double prAudioOutputLatency(PrAudioOutput* output) {
    return output->latencyFn(output);
}

PrClockTime prAudioOutputNow(const PrAudioOutput* output) {
    return output->nowFn != nullptr ? output->nowFn(output) : prClockNow(output->clock);
}

bool prAudioOutputIsHostPaced(const PrAudioOutput* output) {
    return output->isHostPacedFn != nullptr && output->isHostPacedFn(output);
}
