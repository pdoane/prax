#include "pr/audio.h"
#include "pr/audio_mixer.h"
#include "pr/audio_select.h"

int prTestAudioCApi(void);

// The public headers compiled as C.
int prTestAudioCApi(void) {
    int result = prBackendFromName(prAudioOutputSelectInterface(), PR_SV("default")) != PrAudioOutputBackend_Default;
    result |= prBackendName(prAudioOutputSelectInterface(), PrAudioOutputBackend_Memory).size != 6;
    PrAudioClock clock = {0};
    result |= clock.valid;
    prAudioOutputDestroy(NULL);
    prAudioMixerDestroy(NULL);
    prAudioSourceDestroy(NULL);
    return result;
}
