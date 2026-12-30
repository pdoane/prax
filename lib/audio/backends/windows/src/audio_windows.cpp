// The WASAPI output.

#include "pr/audio_windows.h"

#include "pr/alloc.h"
#include "pr/atomic.h"
#include "pr/audio_backend.h"
#include "pr/count_of.h"
#include "pr/memory.h"
#include "pr/thread.h"

#include "audio/backends/shared/src/audio_shared_silence.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <objbase.h>

namespace pr_impl {

namespace {

// The buffer that the output asks the system for, in units of 100 nanoseconds.
constexpr REFERENCE_TIME kBufferTicks = 200000;

constexpr double kTicksPerSecond = 10000000;

// The longest wait for the device to want more frames, in milliseconds, after which its client is asked whether the
// device is still there.
constexpr DWORD kDeviceWait = 200;

// The time between attempts to open a device while the system has none, in milliseconds.
constexpr double kOpenInterval = 1000;

// Signals `changed` when another device becomes the default, on a thread of the system's. The render thread holds it,
// so its references are not counted.
struct DeviceListener : IMMNotificationClient {
    HANDLE changed;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (id == __uuidof(IUnknown) || id == __uuidof(IMMNotificationClient)) {
            *out = this;
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && role == eConsole)
            SetEvent(changed);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override {
        return S_OK;
    }
};

// The output plays on the system's default device, and follows it: a client belongs to the device that it was opened
// on, so when another device becomes the default, or the client's device goes away, the output opens a client again.
// Only the render thread uses the client while the output runs, and only the caller otherwise.
//
// While the system has no device, a running output renders in real time and drops the samples, so that what it plays
// goes on, and is heard from where it is once there is a device.
struct WindowsOutput : PrAudioOutput {
    PrAudioFormat format;

    // Keeps the multithreaded apartment alive, so that the render thread can use the client without initializing COM.
    CO_MTA_USAGE_COOKIE apartment;
    IMMDeviceEnumerator* enumerator;
    HANDLE ready;                       // signaled when the device wants more frames
    HANDLE wake;                        // signaled when the output stops, or another device becomes the default

    IAudioClient* PR_NULLABLE client;   // null while the system has no device
    IAudioRenderClient* PR_NULLABLE renderer;
    LPWSTR PR_NULLABLE device;          // the id of the device that the client was opened on
    UINT32 bufferFrames;
    Atomic<double> latency;             // the latency of the client, in seconds

    PrThread thread;
    PrAudioRenderFn render;
    void* context;
    Atomic<bool> stopping;
    bool running;
};

void closeClient(WindowsOutput* output) {
    if (output->renderer != nullptr)
        output->renderer->Release();
    if (output->client != nullptr)
        output->client->Release();
    CoTaskMemFree(output->device);
    output->renderer = nullptr;
    output->client = nullptr;
    output->device = nullptr;
    output->bufferFrames = 0;
    output->latency.store(0);
}

// Returns true if the client is open on the device that is now the default.
bool isOnDefault(const WindowsOutput* output) {
    IMMDevice* device = nullptr;
    if (output->device == nullptr || FAILED(output->enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)))
        return false;
    LPWSTR id = nullptr;
    bool same = SUCCEEDED(device->GetId(&id)) && lstrcmpW(id, output->device) == 0;
    CoTaskMemFree(id);
    device->Release();
    return same;
}

// Opens a client on the default device, in place of the one that is open. Returns false, with none open, if the system
// has no device, or the device refuses.
bool openClient(WindowsOutput* output) {
    closeClient(output);
    IMMDevice* device = nullptr;
    if (FAILED(output->enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)))
        return false;
    bool activated = SUCCEEDED(device->GetId(&output->device)) &&
        SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
            reinterpret_cast<void**>(&output->client)));
    device->Release();
    if (!activated) {
        closeClient(output);
        return false;
    }
    PrAudioFormat format = output->format;
    WAVEFORMATEX wave{};
    wave.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    wave.nChannels = WORD(format.channels);
    wave.nSamplesPerSec = format.sampleRate;
    wave.wBitsPerSample = 32;
    wave.nBlockAlign = WORD(format.channels * sizeof(float));
    wave.nAvgBytesPerSec = format.sampleRate * wave.nBlockAlign;
    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (FAILED(output->client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kBufferTicks, 0, &wave, nullptr)) ||
            FAILED(output->client->SetEventHandle(output->ready)) ||
            FAILED(output->client->GetBufferSize(&output->bufferFrames)) ||
            FAILED(output->client->GetService(IID_PPV_ARGS(&output->renderer)))) {
        closeClient(output);
        return false;
    }
    REFERENCE_TIME stream = 0;
    double seconds = double(output->bufferFrames) / format.sampleRate;
    if (SUCCEEDED(output->client->GetStreamLatency(&stream)))
        seconds += double(stream) / kTicksPerSecond;
    output->latency.store(seconds);
    return true;
}

// Opens a client on the default device and starts it. Returns false, with none open, if it cannot.
bool openStarted(WindowsOutput* output) {
    if (!openClient(output))
        return false;
    if (SUCCEEDED(output->client->Start()))
        return true;
    closeClient(output);
    return false;
}

// Renders the frames that the client's buffer has room for. Returns false if the client no longer plays, as when its
// device is gone.
bool renderClient(WindowsOutput* output) {
    UINT32 padding = 0;
    if (FAILED(output->client->GetCurrentPadding(&padding)))
        return false;
    UINT32 frames = output->bufferFrames - padding;
    if (frames == 0)
        return true;
    BYTE* samples = nullptr;
    if (FAILED(output->renderer->GetBuffer(frames, &samples)))
        return false;
    output->render(output->context, reinterpret_cast<float*>(samples), frames);
    return SUCCEEDED(output->renderer->ReleaseBuffer(frames, 0));
}

// Renders in real time, dropping the samples, until a client opens or the output stops.
void renderSilently(WindowsOutput* output) {
    PrClockTime tried = prClockNow(output->clock);
    AudioSharedSilence silence{tried, 0};
    while (!output->stopping.load()) {
        bool woken = WaitForSingleObject(output->wake, DWORD(kAudioSharedSilentWait)) == WAIT_OBJECT_0;
        PrClockTime now = prClockNow(output->clock);
        if (woken || now - tried >= kOpenInterval) {
            if (openStarted(output))
                return;
            tried = now;
        }
        if (!output->stopping.load())
            audioSharedSilenceRender(&silence, now, output->format, output->render, output->context);
    }
}

void renderLoop(WindowsOutput* output) {
    DWORD task = 0;
    HANDLE priority = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    DeviceListener listener;
    listener.changed = output->wake;
    bool listening = SUCCEEDED(output->enumerator->RegisterEndpointNotificationCallback(&listener));
    // The default may have changed before the listener heard of changes.
    SetEvent(output->wake);
    while (!output->stopping.load()) {
        if (output->client == nullptr) {
            renderSilently(output);
            continue;
        }
        HANDLE events[] = {output->wake, output->ready};
        bool woken = WaitForMultipleObjects(DWORD(countOf(events)), events, FALSE, kDeviceWait) == WAIT_OBJECT_0;
        if (output->stopping.load())
            break;
        if ((woken && !isOnDefault(output)) || !renderClient(output))
            openStarted(output);
    }
    // Once this returns, the system makes no more calls of the listener.
    if (listening)
        output->enumerator->UnregisterEndpointNotificationCallback(&listener);
    if (priority != nullptr)
        AvRevertMmThreadCharacteristics(priority);
}

bool start(PrAudioOutput* base, PrAudioRenderFn render, void* PR_NULLABLE context) {
    WindowsOutput* output = static_cast<WindowsOutput*>(base);
    // The default device may have changed while the output was stopped, or the client's device gone.
    bool started = output->client != nullptr && isOnDefault(output) && SUCCEEDED(output->client->Start());
    if (!started && !openStarted(output))
        return false;
    output->render = render;
    output->context = context;
    output->stopping.store(false);
    output->running = true;
    prThreadStart(&output->thread, [](void* context) { renderLoop(static_cast<WindowsOutput*>(context)); }, output);
    return true;
}

void stop(PrAudioOutput* base) {
    WindowsOutput* output = static_cast<WindowsOutput*>(base);
    if (!output->running)
        return;
    output->stopping.store(true);
    SetEvent(output->wake);
    prThreadJoin(&output->thread);
    if (output->client != nullptr) {
        output->client->Stop();
        output->client->Reset();
    }
    output->running = false;
}

double latency(PrAudioOutput* base) {
    return static_cast<WindowsOutput*>(base)->latency.load();
}

void destroy(PrAudioOutput* base) {
    WindowsOutput* output = static_cast<WindowsOutput*>(base);
    stop(output);
    closeClient(output);
    if (output->enumerator != nullptr)
        output->enumerator->Release();
    if (output->ready != nullptr)
        CloseHandle(output->ready);
    if (output->wake != nullptr)
        CloseHandle(output->wake);
    CO_MTA_USAGE_COOKIE apartment = output->apartment;
    prMemoryFree(output);
    CoDecrementMTAUsage(apartment);
}

// Makes what the output keeps for its life, and opens its first client. Returns false if the system refuses, or has no
// device.
bool init(WindowsOutput* output) {
    output->ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    output->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (output->ready == nullptr || output->wake == nullptr)
        return false;
    HRESULT result =
        CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&output->enumerator));
    if (FAILED(result)) {
        output->enumerator = nullptr;
        return false;
    }
    return openClient(output);
}

PrAudioFormat formatOf(const PrAudioOutput* output) {
    return static_cast<const WindowsOutput*>(output)->format;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrAudioOutput* PR_NULLABLE prAudioWindowsCreate(PrAudioFormat format, const PrClock* clock) {
    CO_MTA_USAGE_COOKIE apartment = nullptr;
    if (FAILED(CoIncrementMTAUsage(&apartment)))
        return nullptr;
    WindowsOutput* output = allocZeroed<WindowsOutput>();
    output->format = format;
    output->clock = clock;
    output->destroyFn = destroy;
    output->formatFn = formatOf;
    output->startFn = start;
    output->stopFn = stop;
    output->latencyFn = latency;
    output->apartment = apartment;
    if (!init(output)) {
        destroy(output);
        return nullptr;
    }
    return output;
}
