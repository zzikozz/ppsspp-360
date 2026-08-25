#include <xtl.h>
#include <PPCIntrinsics.h>
#include <xaudio2.h>
#include "Common/FileUtil.h"
#include "Common/LogManager.h"
#include "Core/PSPMixer.h"
#include "Core/CPU.h"
#include "Core/Config.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/Host.h"
#include "Core/SaveState.h"
#include "Common/MemArena.h"

#include "XaudioSound.h"

// 4 buffers of 1024 stereo frames each.
// 1024 frames at 48000Hz = ~21ms per buffer. Four buffers give ~85ms of audio
// in flight: enough cushion that callback jitter and short source stalls don't
// drain the pipeline (an underrun shows up as a click, so more buffering smooths
// it out). Tradeoff is ~85ms latency, which PSP games tolerate fine.
//
// The 360's audio device runs at 48 kHz. XAudio2's built-in fixed-rate SRC
// from 44.1 kHz to 48 kHz sounds muffled, so we resample in software (linear
// interpolation, audibly transparent at 1.088x) and feed XAudio2 pure 48 kHz.
#define SAMPLES_PER_BUFFER  1024
#define NUM_BUFFERS         4
#define BYTES_PER_SAMPLE    4   // stereo 16-bit = 2 channels * 2 bytes

#define INPUT_MAX_FRAMES    4096  // 44.1 kHz staging window

static short xaudio_buffers[NUM_BUFFERS][SAMPLES_PER_BUFFER * 2];
static int nextBuffer = 0;

static WAVEFORMATEX wfx;
static IXAudio2 *lpXAudio2 = NULL;
static IXAudio2MasteringVoice *lpMasterVoice = NULL;
static IXAudio2SourceVoice *lpSourceVoice = NULL;

static PMixer *g_mixer = 0;
static CRITICAL_SECTION audioCriticalSection;
static bool audioCritSecInit = false;
static volatile bool shuttingDown = false;

static int NativeMix(short *audio, int num_samples);

// --- 44.1 kHz -> 48 kHz resampler state (linear interpolation) ---
// in_stage is a rolling window of native (big-endian) s16 stereo frames pulled
// from the PSP mixer. resample_pos is the fractional source frame index of the
// next output sample; stage_start_abs is the absolute index of in_stage[0].
static const double RESAMPLE_RATIO = 44100.0 / 48000.0;
static double resample_pos = 0.0;
static __int64 stage_start_abs = 0;
static int stage_frames = 0;
static short in_stage[INPUT_MAX_FRAMES * 2];

class XAudioCallback : public IXAudio2VoiceCallback
{
public:
    void OnBufferEnd(void *pBufferContext) {
        XAudioUpdate();
    }

    XAudioCallback() {}
    ~XAudioCallback() {}
    void OnVoiceProcessingPassEnd() {}
    void OnVoiceProcessingPassStart(UINT32 SamplesRequired) {}
    void OnStreamEnd() {}
    void OnBufferStart(void *pBufferContext) {}
    void OnLoopEnd(void *pBufferContext) {}
    void OnVoiceError(void *pBufferContext, HRESULT Error) {}
};

static XAudioCallback voice;

int NativeMix(short *audio, int num_samples) {
    if (!g_mixer) {
        memset(audio, 0, num_samples * 2 * sizeof(short));
        return num_samples;
    }

    // Source position at the end of this chunk, and the last source index we
    // must have available for interpolation.
    double end_pos = resample_pos + num_samples * RESAMPLE_RATIO;
    __int64 need_abs = (__int64)end_pos + 1;

    // Pull 44.1 kHz frames until the window covers need_abs.
    while (stage_start_abs + stage_frames <= need_abs) {
        int avail = INPUT_MAX_FRAMES - stage_frames;
        if (avail <= 0)
            break;  // window full; cannot happen with valid math
        int want = (int)(need_abs - (stage_start_abs + stage_frames));
        if (want > avail) want = avail;
        int got = g_mixer->Mix(in_stage + stage_frames * 2, want);
        if (got <= 0)
            break;  // underrun; interpolate with what we have (silence beyond)
        stage_frames += got;
    }

    // Linear interpolation between floor(pos) and floor(pos)+1.
    // If a source frame is missing (underrun), output silence and FREEZE the
    // position: the pull loop above advances the window to cover need_abs, but
    // during a silent stretch Mix() returns 0 so the window can't advance. If
    // we advanced resample_pos anyway it would run forever ahead of the data
    // and audio would never resume. Freezing keeps us in sync instead.
    for (int i = 0; i < num_samples; i++) {
        __int64 i0abs = (__int64)resample_pos;
        double frac = resample_pos - (double)i0abs;
        int rel0 = (int)(i0abs - stage_start_abs);   // window index of source frame i0abs
        if (rel0 + 1 < stage_frames) {
            int L0 = in_stage[rel0 * 2],     R0 = in_stage[rel0 * 2 + 1];
            int L1 = in_stage[(rel0+1) * 2], R1 = in_stage[(rel0+1) * 2 + 1];
            // clamp: (L1-L0)*frac + L0 can exceed int16 range on loud audio;
            // an un-clamped wrap to short sounds like harsh scratching.
            audio[i * 2]     = clamp_s16(L0 + (int)((L1 - L0) * frac));
            audio[i * 2 + 1] = clamp_s16(R0 + (int)((R1 - R0) * frac));
            resample_pos += RESAMPLE_RATIO;
        } else {
            audio[i * 2] = 0;
            audio[i * 2 + 1] = 0;
        }
    }

    // Drop frames strictly below the position actually reached. On underrun the
    // position froze, so only consumed frames are removed and we resume exactly
    // where data ran out.
    __int64 consumed = (__int64)resample_pos;
    if (consumed > stage_start_abs + stage_frames)
        consumed = stage_start_abs + stage_frames;
    __int64 drop64 = consumed - stage_start_abs;
    if (drop64 > 0) {
        int drop = (int)drop64;
        memmove(in_stage, in_stage + drop * 2, (stage_frames - drop) * 2 * sizeof(short));
        stage_start_abs = consumed;
        stage_frames -= drop;
    }

    return num_samples;
}

void XAudioInit(PMixer *mixer) {
    g_mixer = mixer;
    nextBuffer = 0;
    shuttingDown = false;
    resample_pos = 0.0;
    stage_start_abs = 0;
    stage_frames = 0;

    InitializeCriticalSection(&audioCriticalSection);
    audioCritSecInit = true;

    if (FAILED(XAudio2Create(&lpXAudio2, 0, XAUDIO2_DEFAULT_PROCESSOR))) {
        DebugBreak();
        return;
    }

    // The 360's device runs at 48 kHz; run XAudio2 at 48 kHz and resample in
    // software so its low-quality fixed-rate SRC (44.1k -> 48k) is bypassed.
    if (FAILED(lpXAudio2->CreateMasteringVoice(&lpMasterVoice, 2, 48000, 0, 0, NULL))) {
        XAudioShutdown();
        return;
    }

    memset(&wfx, 0, sizeof(WAVEFORMATEX));
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nSamplesPerSec = 48000;
    wfx.nChannels = 2;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = wfx.nChannels * wfx.wBitsPerSample / 8;
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
    wfx.cbSize = 0;

    if (FAILED(lpXAudio2->CreateSourceVoice(&lpSourceVoice, &wfx,
                 0, XAUDIO2_DEFAULT_FREQ_RATIO, &voice, NULL, NULL))) {
        XAudioShutdown();
        return;
    }

    // Pre-fill and submit all buffers so there's always audio in the pipeline.
    // This eliminates the startup gap and gives ~85ms of buffered audio.
    for (int i = 0; i < NUM_BUFFERS; i++) {
        EnterCriticalSection(&audioCriticalSection);
        int numSamples = NativeMix(xaudio_buffers[i], SAMPLES_PER_BUFFER);
        if (numSamples <= 0) {
            memset(xaudio_buffers[i], 0, SAMPLES_PER_BUFFER * BYTES_PER_SAMPLE);
            numSamples = SAMPLES_PER_BUFFER;
        }
        LeaveCriticalSection(&audioCriticalSection);

        XAUDIO2_BUFFER buf = {0};
        buf.AudioBytes = numSamples * BYTES_PER_SAMPLE;
        buf.pAudioData = (BYTE*)xaudio_buffers[i];
        lpSourceVoice->SubmitSourceBuffer(&buf);
    }

    lpSourceVoice->Start(0, 0);
}

void XAudioUpdate() {
    EnterCriticalSection(&audioCriticalSection);

    if (shuttingDown || !lpSourceVoice) {
        LeaveCriticalSection(&audioCriticalSection);
        return;
    }

    int idx = nextBuffer;
    nextBuffer = (nextBuffer + 1) % NUM_BUFFERS;

    int numSamples = NativeMix(xaudio_buffers[idx], SAMPLES_PER_BUFFER);
    if (numSamples <= 0) {
        memset(xaudio_buffers[idx], 0, SAMPLES_PER_BUFFER * BYTES_PER_SAMPLE);
        numSamples = SAMPLES_PER_BUFFER;
    }

    XAUDIO2_BUFFER buf = {0};
    buf.AudioBytes = numSamples * BYTES_PER_SAMPLE;
    buf.pAudioData = (BYTE*)xaudio_buffers[idx];
    lpSourceVoice->SubmitSourceBuffer(&buf);

    LeaveCriticalSection(&audioCriticalSection);
}

void XAudioShutdown() {
    // Signal shutdown and wait for any in-flight callback to finish.
    // The callback checks shuttingDown under the CS and returns early.
    EnterCriticalSection(&audioCriticalSection);
    shuttingDown = true;
    LeaveCriticalSection(&audioCriticalSection);
    // Any callback that was in progress has now seen the flag and released CS.

    if (lpSourceVoice) {
        lpSourceVoice->Stop(0);
        lpSourceVoice->FlushSourceBuffers();
        // No more callbacks will fire after FlushSourceBuffers returns.
    }

    EnterCriticalSection(&audioCriticalSection);
    if (lpSourceVoice) {
        lpSourceVoice->DestroyVoice();
        lpSourceVoice = NULL;
    }
    if (lpMasterVoice) {
        lpMasterVoice->DestroyVoice();
        lpMasterVoice = NULL;
    }
    LeaveCriticalSection(&audioCriticalSection);

    if (lpXAudio2) {
        lpXAudio2->Release();
        lpXAudio2 = NULL;
    }

    if (audioCritSecInit) {
        DeleteCriticalSection(&audioCriticalSection);
        audioCritSecInit = false;
    }

    g_mixer = NULL;
}
