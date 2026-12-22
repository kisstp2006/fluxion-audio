/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* WASAPI in shared mode, at the endpoint's own mix format, fed from a thread
 * of its own whenever the endpoint has taken a period. The buffer has room for
 * 200 ms, but only a few periods of it are kept full, as what is in it is how
 * late a sound is heard; each time it runs dry one period more is kept. COM
 * comes with every Windows, so ole32 is linked rather than opened. */

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

/* The interfaces' and the enumerator's own ids, so nothing needs libuuid. */
static const GUID wasapi_enumerator_class = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
static const GUID wasapi_enumerator_id = { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
static const GUID wasapi_client_id = { 0x1CB9AD4C, 0xDBFA, 0x4C32, { 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2 } };
static const GUID wasapi_render_id = { 0xF294ACFC, 0x3146, 0x4483, { 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2 } };

/* The endpoint counts time in steps of 100 ns. */
#define WASAPI_STEPS_PER_SECOND 10000000
#define WASAPI_BUFFER_STEPS (WASAPI_STEPS_PER_SECOND / 5)
/* How many periods are kept full to begin with. */
#define WASAPI_FIRST_PERIODS 3
/* The longest wait for the endpoint, should it stop asking. */
#define WASAPI_WAIT_MS 100

typedef struct wasapi {
    void *mixer;
    HANDLE thread;
    /* 0 while it opens, 1 playing, 2 failed. */
    atomic_int state;
    atomic_bool stop;
} wasapi;

static UINT32 wasapi_fewer(UINT32 a, UINT32 b) { return a < b ? a : b; }

/* The calling thread among the ones Windows runs on time for sound, where avrt
 * is there to ask. */
static void wasapi_hurry(void) {
    typedef HANDLE(WINAPI * set_task)(LPCWSTR task, LPDWORD index);
    const HMODULE avrt = LoadLibraryExW(L"avrt.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const set_task set = avrt ? (set_task)(void *)GetProcAddress(avrt, "AvSetMmThreadCharacteristicsW") : NULL;
    DWORD index = 0;
    if (!set || !set(L"Pro Audio", &index)) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
}

static DWORD WINAPI wasapi_render(void *context) {
    wasapi *self = context;
    IMMDeviceEnumerator *enumerator = NULL;
    IMMDevice *device = NULL;
    IAudioClient *client = NULL;
    IAudioRenderClient *render = NULL;
    WAVEFORMATEX *format = NULL;
    float *planar = NULL;
    UINT32 frames = 0;
    REFERENCE_TIME period = 0;
    const HANDLE wanted = CreateEventW(NULL, FALSE, FALSE, NULL);
    const bool com = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    const bool open =
        com && wanted &&
        SUCCEEDED(CoCreateInstance(&wasapi_enumerator_class, NULL, CLSCTX_INPROC_SERVER, &wasapi_enumerator_id, (void **)&enumerator)) &&
        SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &device)) &&
        SUCCEEDED(IMMDevice_Activate(device, &wasapi_client_id, CLSCTX_INPROC_SERVER, NULL, (void **)&client)) &&
        SUCCEEDED(IAudioClient_GetMixFormat(client, &format)) && (format->wBitsPerSample == 32 || format->wBitsPerSample == 16) &&
        SUCCEEDED(IAudioClient_GetDevicePeriod(client, &period, NULL)) &&
        SUCCEEDED(IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, WASAPI_BUFFER_STEPS, 0, format, NULL)) &&
        SUCCEEDED(IAudioClient_SetEventHandle(client, wanted)) &&
        SUCCEEDED(IAudioClient_GetBufferSize(client, &frames)) &&
        SUCCEEDED(IAudioClient_GetService(client, &wasapi_render_id, (void **)&render)) &&
        (planar = malloc((size_t)frames * format->nChannels * sizeof(float))) && SUCCEEDED(IAudioClient_Start(client));
    atomic_store_explicit(&self->state, open ? 1 : 2, memory_order_release);
    if (open) wasapi_hurry();
    const UINT32 period_frames = open ? (UINT32)(period * format->nSamplesPerSec / WASAPI_STEPS_PER_SECOND) : 0;
    UINT32 kept = wasapi_fewer(WASAPI_FIRST_PERIODS * period_frames, frames);
    bool filled = false;
    while (open && !atomic_load_explicit(&self->stop, memory_order_acquire)) {
        WaitForSingleObject(wanted, WASAPI_WAIT_MS);
        UINT32 padding;
        BYTE *data;
        if (FAILED(IAudioClient_GetCurrentPadding(client, &padding))) break;
        if (filled && !padding) kept = wasapi_fewer(kept + period_frames, frames);
        if (padding >= kept) continue;
        const UINT32 room = kept - padding, channels = format->nChannels;
        if (FAILED(IAudioRenderClient_GetBuffer(render, room, &data))) break;
        au_mixer_pull(self->mixer, channels, format->nSamplesPerSec, planar, (size_t)room * channels);
        au_interleave(planar, room, channels, data, format->wBitsPerSample == 32);
        IAudioRenderClient_ReleaseBuffer(render, room, 0);
        filled = true;
    }
    if (open) IAudioClient_Stop(client);
    if (render) IAudioRenderClient_Release(render);
    if (format) CoTaskMemFree(format);
    if (client) IAudioClient_Release(client);
    if (device) IMMDevice_Release(device);
    if (enumerator) IMMDeviceEnumerator_Release(enumerator);
    if (com) CoUninitialize();
    if (wanted) CloseHandle(wanted);
    free(planar);
    return 0;
}

static void wasapi_close(void *context) {
    wasapi *self = context;
    atomic_store_explicit(&self->stop, true, memory_order_release);
    WaitForSingleObject(self->thread, INFINITE);
    CloseHandle(self->thread);
    free(self);
}

/* The endpoint says how many channels and at what rate. */
static void *wasapi_start(void *mixer, uint32_t channels, uint32_t sample_rate) {
    (void)channels, (void)sample_rate;
    wasapi *self = calloc(1, sizeof *self);
    if (!self) return NULL;
    self->mixer = mixer;
    if (!(self->thread = CreateThread(NULL, 0, wasapi_render, self, 0, NULL))) {
        free(self);
        return NULL;
    }
    int state;
    while (!(state = atomic_load_explicit(&self->state, memory_order_acquire))) Sleep(1);
    if (state == 1) return self;
    wasapi_close(self);
    return NULL;
}

AU_FN fx_audio_status au_wasapi_open(const fx_audio_device_desc *desc, void **impl, const fx_audio_backend_vtable **vtable) {
    static const au_output_kind kind = { FX_AUDIO_WASAPI, "WASAPI default render endpoint", wasapi_start, wasapi_close };
    return au_output_open(&kind, desc, impl, vtable);
}
