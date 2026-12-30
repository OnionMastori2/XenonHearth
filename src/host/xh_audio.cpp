/* XenonHearth: sound output. The machine hands over what the SCSP made for each frame; the voice
 * plays it. How much is waiting here is also the clock the machine runs to (xh_machine.cpp). */
#include "xh_host.h"
#include <xaudio2.h>
#include <string.h>

#define RING 16
#define MAX_FRAMES 1024

static IXAudio2 *s_xa;
static IXAudio2MasteringVoice *s_master;
static IXAudio2SourceVoice *s_voice;
static int16_t s_buf[RING][MAX_FRAMES * 2];
static int s_next;
static float s_ratio = 1.0f;

bool audio_init()
{
    HRESULT hr = XAudio2Create(&s_xa, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (FAILED(hr)) { xh_log("XAudio2Create %08x\n", (unsigned)hr); return false; }
    if (FAILED(hr = s_xa->CreateMasteringVoice(&s_master))) { xh_log("mastering voice %08x\n", (unsigned)hr); return false; }
    WAVEFORMATEX f;
    memset(&f, 0, sizeof f);
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = 2;
    f.nSamplesPerSec = 44100;
    f.wBitsPerSample = 16;
    f.nBlockAlign = 4;
    f.nAvgBytesPerSec = 44100 * 4;
    if (FAILED(hr = s_xa->CreateSourceVoice(&s_voice, &f, 0, 2.0f, NULL, NULL, NULL))) { xh_log("source voice %08x\n", (unsigned)hr); return false; }
    s_voice->Start(0, XAUDIO2_COMMIT_NOW);
    return true;
}

int audio_queued()
{
    XAUDIO2_VOICE_STATE st;
    if (!s_voice) return 0;
    s_voice->GetState(&st);
    return (int)st.BuffersQueued;
}

void audio_submit(const int16_t *stereo, int frames)
{
    if (!s_voice || frames <= 0) return;
    if (frames > MAX_FRAMES) frames = MAX_FRAMES;
    if (audio_queued() >= RING - 1) return;             /* the buffer that comes next is still playing */
    memcpy(s_buf[s_next], stereo, (size_t)frames * 4);
    XAUDIO2_BUFFER b;
    memset(&b, 0, sizeof b);
    b.AudioBytes = (UINT32)frames * 4;
    b.pAudioData = (const BYTE *)s_buf[s_next];
    s_voice->SubmitSourceBuffer(&b);
    s_next = (s_next + 1) % RING;
    /* After a short hiccup, refill the queue by playing 1 % slower: too little to hear. */
    const float want = audio_queued() <= 2 ? 0.99f : 1.0f;
    float r = s_ratio + (want - s_ratio) * 0.2f;
    if (want == 1.0f && r > 0.998f) r = 1.0f;
    if (r != s_ratio) s_voice->SetFrequencyRatio(s_ratio = r, XAUDIO2_COMMIT_NOW);
}

void audio_pause(bool on)
{
    if (!s_voice) return;
    if (on) s_voice->Stop(0, XAUDIO2_COMMIT_NOW); else s_voice->Start(0, XAUDIO2_COMMIT_NOW);
}

void audio_volume(int percent) { if (s_voice) s_voice->SetVolume((float)percent / 100.0f); }
