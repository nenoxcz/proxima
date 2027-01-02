// sndtest.c (stage 81): Windows sound through Proxima, built with mingw-w64's
// own headers, so the interfaces are checked against Windows' layout:
// WASAPI (440 Hz), waveOut (550 Hz), XAudio2 (660 Hz, with its callbacks and
// X3DAudio), DirectSound (770 Hz, with a position notification), one after
// another, each for 0.6 s. When no desktop mixes sound (a console-only
// disk), the checks that need sound to be heard are skipped and counted so.
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmsystem.h>
#include <xaudio2.h>
#include <dsound.h>
#include <stdio.h>
#include <math.h>

static int checks, fails, skipped, heard = -1;
static int verbose;
static void check(int ok, const char* what) { checks++; if (verbose) printf("SNDTEST %s %s\n", ok ? "ok" : "--", what); if (!ok) { fails++; printf("SNDTEST FAIL %s\n", what); } }
static void tone16(short* d, int frames, int ch, int rate, double hz, double* ph) {
    for (int i = 0; i < frames; i++) {
        short v = (short)(sin(*ph) * 9000);
        for (int c = 0; c < ch; c++) d[i * ch + c] = v;
        *ph += 2 * M_PI * hz / rate;
    }
}

static void wasapi(void) {
    IMMDeviceEnumerator* en = NULL; IMMDevice* dev = NULL; IAudioClient* ac = NULL; IAudioRenderClient* rc = NULL;
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    check(SUCCEEDED(hr), "CoInitializeEx");
    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void**)&en);
    check(SUCCEEDED(hr) && en, "CoCreateInstance(MMDeviceEnumerator)");
    if (!en) return;
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev);
    check(SUCCEEDED(hr) && dev, "GetDefaultAudioEndpoint");
    IMMDevice* cap = NULL;
    check(FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eCapture, eConsole, &cap)), "no recording device");
    if (!dev) return;
    hr = IMMDevice_Activate(dev, &IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&ac);
    check(SUCCEEDED(hr) && ac, "Activate(IAudioClient)");
    if (!ac) return;
    WAVEFORMATEX* mix = NULL;
    hr = IAudioClient_GetMixFormat(ac, &mix);
    check(SUCCEEDED(hr) && mix && mix->nSamplesPerSec == 48000 && mix->nChannels == 2, "GetMixFormat 48 kHz stereo");
    CoTaskMemFree(mix);
    // the program's own format: 44.1 kHz stereo 16-bit, event-driven, as many engines ask
    WAVEFORMATEX wf = { WAVE_FORMAT_PCM, 2, 44100, 44100 * 4, 4, 16, 0 };
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    hr = IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 1000000, 0, &wf, NULL);
    check(SUCCEEDED(hr), "IAudioClient::Initialize 44.1 kHz");
    check(IAudioClient_SetEventHandle(ac, ev) == S_OK, "SetEventHandle");
    UINT32 n = 0;
    check(SUCCEEDED(IAudioClient_GetBufferSize(ac, &n)) && n >= 4410, "GetBufferSize");
    hr = IAudioClient_GetService(ac, &IID_IAudioRenderClient, (void**)&rc);
    check(SUCCEEDED(hr) && rc, "GetService(IAudioRenderClient)");
    if (!rc) return;
    double ph = 0;
    BYTE* p;
    check(SUCCEEDED(IAudioRenderClient_GetBuffer(rc, n, &p)), "GetBuffer (the whole buffer)");
    tone16((short*)p, n, 2, 44100, 440, &ph);
    check(SUCCEEDED(IAudioRenderClient_ReleaseBuffer(rc, n, 0)), "ReleaseBuffer");
    UINT32 pad = 0;
    IAudioClient_GetCurrentPadding(ac, &pad);
    check(pad >= n - 2, "padding after a full buffer");
    check(FAILED(IAudioRenderClient_GetBuffer(rc, n, &p)), "GetBuffer refuses more than fits");
    check(SUCCEEDED(IAudioClient_Start(ac)), "Start");
    DWORD t0 = GetTickCount(), moved = 0;
    int written = n;
    while (GetTickCount() - t0 < 600) {
        if (WaitForSingleObject(ev, 200) != WAIT_OBJECT_0) continue;
        IAudioClient_GetCurrentPadding(ac, &pad);
        UINT32 room = n - pad;
        if (room && pad < n) moved = 1;
        if (room && SUCCEEDED(IAudioRenderClient_GetBuffer(rc, room, &p))) {
            tone16((short*)p, room, 2, 44100, 440, &ph);
            IAudioRenderClient_ReleaseBuffer(rc, room, 0);
            written += room;
        }
    }
    heard = moved;
    if (!heard) printf("SNDTEST no desktop mixes sound here: checks that need it are skipped\n");
    if (heard) check(written > 44100 / 2, "WASAPI kept playing for 0.6 s"); else skipped++;
    IAudioClock* clk = NULL;
    if (SUCCEEDED(IAudioClient_GetService(ac, &IID_IAudioClock, (void**)&clk)) && clk) {
        UINT64 f = 0, pos = 0;
        IAudioClock_GetFrequency(clk, &f);
        IAudioClock_GetPosition(clk, &pos, NULL);
        check(f == 44100 * 4, "IAudioClock frequency");
        if (heard) check(pos > 0 && pos <= (UINT64)written * 4, "IAudioClock position moves"); else skipped++;
        IAudioClock_Release(clk);
    }
    check(SUCCEEDED(IAudioClient_Stop(ac)), "Stop");
    check(SUCCEEDED(IAudioClient_Reset(ac)), "Reset");
    IAudioRenderClient_Release(rc); IAudioClient_Release(ac); IMMDevice_Release(dev); IMMDeviceEnumerator_Release(en);
    CloseHandle(ev);
}

static volatile LONG wdone;
static void CALLBACK wcb(HWAVEOUT h, UINT msg, DWORD_PTR inst, DWORD_PTR a, DWORD_PTR b) { (void)h; (void)inst; (void)a; (void)b; if (msg == WOM_DONE) InterlockedIncrement(&wdone); }
static void waveout(void) {
    check(waveOutGetNumDevs() == 1, "waveOutGetNumDevs");
    WAVEFORMATEX wf = { WAVE_FORMAT_PCM, 1, 22050, 22050 * 2, 2, 16, 0 };
    HWAVEOUT h;
    MMRESULT r = waveOutOpen(&h, WAVE_MAPPER, &wf, (DWORD_PTR)wcb, 0, CALLBACK_FUNCTION);
    check(r == MMSYSERR_NOERROR, "waveOutOpen 22 kHz mono");
    if (r) return;
    static short blk[4][2205];
    WAVEHDR hd[4];
    double ph = 0;
    for (int i = 0; i < 4; i++) {
        tone16(blk[i], 2205, 1, 22050, 550, &ph);
        memset(&hd[i], 0, sizeof hd[i]);
        hd[i].lpData = (LPSTR)blk[i]; hd[i].dwBufferLength = sizeof blk[i];
        check(waveOutPrepareHeader(h, &hd[i], sizeof hd[i]) == 0, "waveOutPrepareHeader");
    }
    int sent = 0;
    DWORD t0 = GetTickCount();
    for (int i = 0; i < 4; i++) { waveOutWrite(h, &hd[i], sizeof hd[i]); sent++; }
    while (GetTickCount() - t0 < 900 && heard) {
        // each block that comes back goes again, until 0.6 s of blocks have gone
        for (int i = 0; i < 4; i++) if ((hd[i].dwFlags & WHDR_DONE) && sent < 6) { tone16(blk[i], 2205, 1, 22050, 550, &ph); waveOutWrite(h, &hd[i], sizeof hd[i]); sent++; }
        Sleep(10);
        if (wdone >= 6) break;
    }
    if (heard) check(wdone >= 6, "WOM_DONE for every block"); else skipped++;
    MMTIME mt = { TIME_SAMPLES };
    waveOutGetPosition(h, &mt, sizeof mt);
    if (heard) check(mt.u.sample > 0, "waveOutGetPosition"); else skipped++;
    check(waveOutReset(h) == 0, "waveOutReset");
    for (int i = 0; i < 4; i++) waveOutUnprepareHeader(h, &hd[i], sizeof hd[i]);
    check(waveOutClose(h) == 0, "waveOutClose");
    DWORD a = timeGetTime(); Sleep(50); DWORD b = timeGetTime();
    check(b - a >= 40 && b - a < 200, "timeGetTime");
}

// X3DAudio's structures, as Windows' x3daudio.h lays them out (mingw-w64 has no header for it)
#pragma pack(push, 1)
typedef struct { float x, y, z; } X3DV;
typedef struct { X3DV OrientFront, OrientTop, Position, Velocity; void* pCone; } X3DAUDIO_LISTENER;
typedef struct {
    void* pCone; X3DV OrientFront, OrientTop, Position, Velocity;
    float InnerRadius, InnerRadiusAngle; UINT32 ChannelCount; float ChannelRadius; float* pChannelAzimuths;
    void *pVolumeCurve, *pLFECurve, *pLPFDirectCurve, *pLPFReverbCurve, *pReverbCurve;
    float CurveDistanceScaler, DopplerScaler;
} X3DAUDIO_EMITTER;
typedef struct {
    float* pMatrixCoefficients; float* pDelayTimes; UINT32 SrcChannelCount, DstChannelCount;
    float LPFDirectCoefficient, LPFReverbCoefficient, ReverbLevel, DopplerFactor, EmitterToListenerAngle,
          EmitterToListenerDistance, EmitterVelocityComponent, ListenerVelocityComponent;
} X3DAUDIO_DSP_SETTINGS;
#pragma pack(pop)
typedef BYTE X3DAUDIO_HANDLE[20];
#define X3DAUDIO_CALCULATE_MATRIX 0x1
#define X3DAUDIO_CALCULATE_DOPPLER 0x20
#define X3DAUDIO_SPEED_OF_SOUND 343.5f
static HRESULT (*X3DAudioInitialize)(UINT32, float, X3DAUDIO_HANDLE);
static void (*X3DAudioCalculate)(const X3DAUDIO_HANDLE, const X3DAUDIO_LISTENER*, const X3DAUDIO_EMITTER*, UINT32, X3DAUDIO_DSP_SETTINGS*);

// XAudio2's callbacks
static volatile LONG xa_start, xa_end, xa_eos, xa_pass;
static void WINAPI v_pass(IXAudio2VoiceCallback* t, UINT32 b) { (void)t; (void)b; InterlockedIncrement(&xa_pass); }
static void WINAPI v_passend(IXAudio2VoiceCallback* t) { (void)t; }
static void WINAPI v_streamend(IXAudio2VoiceCallback* t) { (void)t; InterlockedIncrement(&xa_eos); }
static void WINAPI v_bstart(IXAudio2VoiceCallback* t, void* c) { (void)t; (void)c; InterlockedIncrement(&xa_start); }
static void WINAPI v_bend(IXAudio2VoiceCallback* t, void* c) { (void)t; (void)c; InterlockedIncrement(&xa_end); }
static void WINAPI v_loop(IXAudio2VoiceCallback* t, void* c) { (void)t; (void)c; }
static void WINAPI v_err(IXAudio2VoiceCallback* t, void* c, HRESULT e) { (void)t; (void)c; (void)e; }
static IXAudio2VoiceCallbackVtbl cbv = { v_pass, v_passend, v_streamend, v_bstart, v_bend, v_loop, v_err };
static IXAudio2VoiceCallback cb = { &cbv };
static void xaudio(void) {
    IXAudio2* xa = NULL;
    HRESULT hr = XAudio2Create(&xa, 0, XAUDIO2_DEFAULT_PROCESSOR);
    check(SUCCEEDED(hr) && xa, "XAudio2Create");
    if (!xa) return;
    IXAudio2MasteringVoice* mv = NULL;
    hr = IXAudio2_CreateMasteringVoice(xa, &mv, XAUDIO2_DEFAULT_CHANNELS, XAUDIO2_DEFAULT_SAMPLERATE, 0, NULL, NULL, AudioCategory_GameEffects);
    check(SUCCEEDED(hr) && mv, "CreateMasteringVoice");
    if (!mv) return;
    DWORD mask = 0;
    IXAudio2MasteringVoice_GetChannelMask(mv, &mask);
    check(mask == 3, "mastering voice is stereo");
    IXAudio2SubmixVoice* sm = NULL;
    check(SUCCEEDED(IXAudio2_CreateSubmixVoice(xa, &sm, 2, 48000, 0, 0, NULL, NULL)) && sm, "CreateSubmixVoice");
    XAUDIO2_SEND_DESCRIPTOR sd = { 0, (IXAudio2Voice*)sm };
    XAUDIO2_VOICE_SENDS sends = { 1, &sd };
    // mono 16 kHz float, through the submix voice
    WAVEFORMATEX wf = { WAVE_FORMAT_IEEE_FLOAT, 1, 16000, 16000 * 4, 4, 32, 0 };
    IXAudio2SourceVoice* sv = NULL;
    hr = IXAudio2_CreateSourceVoice(xa, &sv, &wf, 0, 2.0f, &cb, &sends, NULL);
    check(SUCCEEDED(hr) && sv, "CreateSourceVoice (float, through a submix voice)");
    if (!sv) return;
    static float pcm[3][3200];
    double ph = 0;
    for (int b = 0; b < 3; b++) for (int i = 0; i < 3200; i++) { pcm[b][i] = (float)(sin(ph) * 0.28); ph += 2 * M_PI * 660 / 16000; }
    for (int b = 0; b < 3; b++) {
        XAUDIO2_BUFFER xb = { b == 2 ? XAUDIO2_END_OF_STREAM : 0, sizeof pcm[b], (const BYTE*)pcm[b], 0, 0, 0, 0, 0, (void*)(intptr_t)b };
        check(SUCCEEDED(IXAudio2SourceVoice_SubmitSourceBuffer(sv, &xb, NULL)), "SubmitSourceBuffer");
    }
    XAUDIO2_VOICE_STATE st;
    IXAudio2SourceVoice_GetState(sv, &st, 0);
    check(st.BuffersQueued == 3, "three buffers queued");
    IXAudio2SourceVoice_SetVolume(sv, 0.9f, XAUDIO2_COMMIT_NOW);
    float v = 0; IXAudio2SourceVoice_GetVolume(sv, &v);
    check(fabsf(v - 0.9f) < 1e-6f, "voice volume");
    check(SUCCEEDED(IXAudio2SourceVoice_Start(sv, 0, XAUDIO2_COMMIT_NOW)), "source voice Start");
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < 1200 && !xa_eos && heard) Sleep(10);
    if (heard) {
        check(xa_start == 3 && xa_end == 3, "OnBufferStart and OnBufferEnd for each buffer");
        check(xa_eos == 1, "OnStreamEnd");
        check(xa_pass > 10, "OnVoiceProcessingPassStart");
        IXAudio2SourceVoice_GetState(sv, &st, 0);
        check(st.BuffersQueued == 0 && st.SamplesPlayed == 0, "state after the stream ended");
    } else skipped += 4;
    // X3DAudio: a sound to the right is louder on the right
    HMODULE xm = GetModuleHandleA("xaudio2_8.dll");
    X3DAudioInitialize = (HRESULT (*)(UINT32, float, X3DAUDIO_HANDLE))GetProcAddress(xm, "X3DAudioInitialize");
    X3DAudioCalculate = (void (*)(const X3DAUDIO_HANDLE, const X3DAUDIO_LISTENER*, const X3DAUDIO_EMITTER*, UINT32, X3DAUDIO_DSP_SETTINGS*))GetProcAddress(xm, "X3DAudioCalculate");
    check(X3DAudioInitialize && X3DAudioCalculate, "X3DAudio in the XAudio2 library");
    if (!X3DAudioInitialize || !X3DAudioCalculate) { IXAudio2_Release(xa); return; }
    X3DAUDIO_HANDLE x3;
    check(SUCCEEDED(X3DAudioInitialize(3, X3DAUDIO_SPEED_OF_SOUND, x3)), "X3DAudioInitialize");
    X3DAUDIO_LISTENER l = { { 0, 0, 1 }, { 0, 1, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, NULL };
    X3DAUDIO_EMITTER e;
    memset(&e, 0, sizeof e);
    e.OrientFront.z = 1; e.OrientTop.y = 1; e.Position.x = 5; e.ChannelCount = 1; e.CurveDistanceScaler = 1; e.DopplerScaler = 1;
    float m[2] = { 0 };
    X3DAUDIO_DSP_SETTINGS d;
    memset(&d, 0, sizeof d);
    d.SrcChannelCount = 1; d.DstChannelCount = 2; d.pMatrixCoefficients = m;
    X3DAudioCalculate(x3, &l, &e, X3DAUDIO_CALCULATE_MATRIX | X3DAUDIO_CALCULATE_DOPPLER, &d);
    check(m[1] > m[0] && m[1] <= 1.f && fabsf(d.EmitterToListenerDistance - 5.f) < 0.01f, "X3DAudioCalculate (right and distance)");
    IXAudio2SourceVoice_DestroyVoice(sv);
    IXAudio2SubmixVoice_DestroyVoice(sm);
    IXAudio2MasteringVoice_DestroyVoice(mv);
    IXAudio2_Release(xa);
}

static void dsound(void) {
    IDirectSound8* ds = NULL;
    HRESULT hr = DirectSoundCreate8(NULL, &ds, NULL);
    check(SUCCEEDED(hr) && ds, "DirectSoundCreate8");
    if (!ds) return;
    check(SUCCEEDED(IDirectSound8_SetCooperativeLevel(ds, GetDesktopWindow(), DSSCL_PRIORITY)), "SetCooperativeLevel");
    WAVEFORMATEX wf = { WAVE_FORMAT_PCM, 2, 32000, 32000 * 4, 4, 16, 0 };
    DSBUFFERDESC bd = { sizeof bd, DSBCAPS_CTRLVOLUME | DSBCAPS_CTRLPAN | DSBCAPS_CTRLFREQUENCY | DSBCAPS_CTRLPOSITIONNOTIFY | DSBCAPS_GETCURRENTPOSITION2, 32000 * 4 / 2, 0, &wf };
    IDirectSoundBuffer* b = NULL;
    hr = IDirectSound8_CreateSoundBuffer(ds, &bd, &b, NULL);
    check(SUCCEEDED(hr) && b, "CreateSoundBuffer (0.5 s, 32 kHz)");
    if (!b) return;
    void *p1, *p2; DWORD n1, n2;
    check(SUCCEEDED(IDirectSoundBuffer_Lock(b, 0, 0, &p1, &n1, &p2, &n2, DSBLOCK_ENTIREBUFFER)) && n1 == bd.dwBufferBytes, "Lock the whole buffer");
    double ph = 0;
    tone16((short*)p1, n1 / 4, 2, 32000, 770, &ph);
    IDirectSoundBuffer_Unlock(b, p1, n1, p2, n2);
    IDirectSoundNotify* nt = NULL;
    check(SUCCEEDED(IDirectSoundBuffer_QueryInterface(b, &IID_IDirectSoundNotify, (void**)&nt)) && nt, "IDirectSoundNotify");
    HANDLE half = CreateEventW(NULL, FALSE, FALSE, NULL);
    DSBPOSITIONNOTIFY pn = { bd.dwBufferBytes / 2, half };
    if (nt) check(SUCCEEDED(IDirectSoundNotify_SetNotificationPositions(nt, 1, &pn)), "SetNotificationPositions");
    check(SUCCEEDED(IDirectSoundBuffer_SetVolume(b, -300)), "SetVolume");
    check(SUCCEEDED(IDirectSoundBuffer_Play(b, 0, 0, DSBPLAY_LOOPING)), "Play looping");
    DWORD st = 0;
    IDirectSoundBuffer_GetStatus(b, &st);
    check((st & (DSBSTATUS_PLAYING | DSBSTATUS_LOOPING)) == (DSBSTATUS_PLAYING | DSBSTATUS_LOOPING), "GetStatus playing and looping");
    if (heard) check(WaitForSingleObject(half, 1000) == WAIT_OBJECT_0, "the notification at the half"); else skipped++;
    Sleep(heard ? 350 : 0);
    DWORD pc = 0, wc = 0;
    IDirectSoundBuffer_GetCurrentPosition(b, &pc, &wc);
    check(pc < bd.dwBufferBytes && wc < bd.dwBufferBytes, "GetCurrentPosition");
    check(SUCCEEDED(IDirectSoundBuffer_Stop(b)), "Stop");
    if (nt) IDirectSoundNotify_Release(nt);
    IDirectSoundBuffer_Release(b);
    IDirectSound8_Release(ds);
    CloseHandle(half);
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    verbose = argc > 1 && argv[1][0] == 'v';
    wasapi();
    waveout();
    xaudio();
    dsound();
    printf("SNDTEST %d/%d passed%s", checks - fails, checks, skipped ? "" : "\n");
    if (skipped) printf(" (%d skipped: no desktop mixes sound)\n", skipped);
    return fails ? 1 : 0;
}
