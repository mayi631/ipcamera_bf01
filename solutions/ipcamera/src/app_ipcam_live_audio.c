#include "app_ipcam_live_audio.h"

#if defined(BF01_BOOT_CAPTURE) && defined(BF01_AUDIO_DUPLEX) && defined(AUDIO_SUPPORT)
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libswresample/swresample.h>
#include <libavutil/channel_layout.h>
#include "app_ipcam_audio.h"
#include "app_ipcam_boot_video.h"
#include "app_ipcam_microphone.h"

#define LIVE_INPUT_RATE 16000
#define LIVE_OUTPUT_RATE 8000
#define LIVE_FRAME_US (APP_AUDIO_PCM_SAMPLES * 1000000ULL / LIVE_INPUT_RATE)
#define LIVE_PACKET_US (BF01_PCMA_SAMPLES * 1000000ULL / LIVE_OUTPUT_RATE)

struct live_audio {
    SwrContext *resampler;
    int16_t pending[APP_AUDIO_PCM_SAMPLES + BF01_PCMA_SAMPLES];
    int count;
    uint64_t next_pts;
    uint64_t retry_after;
    uint64_t last_pcm;
    int64_t clock_offset;
    int capturing;
    int sent;
};

static unsigned char encode_alaw(int16_t sample)
{
    unsigned int magnitude = sample < 0 ? -1 - sample : sample;
    unsigned int segment = 0;
    for (unsigned int level = magnitude >> 8; level; level >>= 1)
        ++segment;
    unsigned int mantissa = magnitude >> (segment ? segment + 3 : 4);
    return ((segment << 4) | (mantissa & 15)) ^ (sample < 0 ? 0x55 : 0xd5);
}

static void stop_capture(struct live_audio *audio)
{
    if (audio->capturing) {
        app_ipcam_Audio_CaptureEnd();
        app_ipcam_Audio_CaptureUnInit();
        audio->capturing = 0;
    }
    swr_free(&audio->resampler);
    audio->count = 0;
    audio->sent = 0;
}

void app_live_audio_close(struct live_audio *audio)
{
    if (!audio)
        return;
    stop_capture(audio);
    free(audio);
}

struct live_audio *app_live_audio_open(uint64_t video_pts, uint64_t capture_pts)
{
    struct live_audio *audio = calloc(1, sizeof(*audio));
    if (!audio)
        return NULL;
    audio->clock_offset = capture_pts ? (int64_t)video_pts - (int64_t)capture_pts : 0;
    audio->next_pts = video_pts;
    return audio;
}

static int send_packet(struct live_audio *audio, struct bf01_rtsp_publish *publisher)
{
    unsigned char payload[BF01_PCMA_SAMPLES];
    if (audio->capturing && !app_ipcam_Microphone_LiveEnabled())
        stop_capture(audio);
    if (audio->capturing) {
        for (int index = 0; index < BF01_PCMA_SAMPLES; ++index)
            payload[index] = encode_alaw(audio->pending[index]);
        audio->count -= BF01_PCMA_SAMPLES;
        memmove(audio->pending, audio->pending + BF01_PCMA_SAMPLES, audio->count * sizeof(int16_t));
    } else {
        memset(payload, 0xd5, sizeof(payload));
    }
    int error = bf01_rtsp_publish_pcma(publisher, payload, sizeof(payload), audio->next_pts);
    if (error)
        return error;
    if (!audio->sent) {
        fprintf(stderr, "[live-audio] PCMA 8000 mono 64000 source=%s pts=%llu bytes=%zu\n",
            audio->capturing ? "mic" : "silence", (unsigned long long)audio->next_pts, sizeof(payload));
        audio->sent = 1;
    }
    audio->next_pts += LIVE_PACKET_US;
    return 0;
}

static int start_capture(struct live_audio *audio, uint64_t video_pts)
{
    if (!app_ipcam_BootVideo_AudioReleased())
        return EBUSY;
    if (app_ipcam_Audio_Param_Get()->bInit)
        return EBUSY;
    audio->resampler = swr_alloc_set_opts(NULL, AV_CH_LAYOUT_MONO, AV_SAMPLE_FMT_S16, LIVE_OUTPUT_RATE,
        AV_CH_LAYOUT_MONO, AV_SAMPLE_FMT_S16, LIVE_INPUT_RATE, 0, NULL);
    if (!audio->resampler || swr_init(audio->resampler) < 0)
        return EIO;
    int error = app_ipcam_Audio_CaptureInit();
    if (error)
        return error;
    error = app_ipcam_Audio_CaptureBeginLive();
    if (error) {
        app_ipcam_Audio_CaptureUnInit();
        return error;
    }
    audio->last_pcm = video_pts;
    audio->capturing = 1;
    audio->sent = 0;
    return 0;
}

int app_live_audio_send(struct live_audio *audio, struct bf01_rtsp_publish *publisher, uint64_t video_pts)
{
    if (!audio)
        return 0;
    int enabled = app_ipcam_Microphone_LiveEnabled();
    if (audio->capturing && !enabled)
        stop_capture(audio);
    if (enabled && !audio->capturing && video_pts >= audio->retry_after) {
        int error = start_capture(audio, video_pts);
        if (error) {
            swr_free(&audio->resampler);
            fprintf(stderr, "[live-audio] MIC unavailable rc=%d audio_released=%d capture_init=%d; retry in 2s\n",
                error, app_ipcam_BootVideo_AudioReleased(), app_ipcam_Audio_Param_Get()->bInit);
            audio->retry_after = video_pts + 2000000;
        }
    }
    if (video_pts > audio->next_pts + 300000) {
        audio->next_pts = video_pts;
        audio->count = 0;
    }
    for (int budget = 0; budget < 16 && audio->next_pts <= video_pts; ++budget) {
        if (audio->capturing && audio->count < BF01_PCMA_SAMPLES) {
            APP_AUDIO_PCM_FRAME pcm;
            int received = app_ipcam_Audio_CaptureRead(&pcm);
            if (!received && video_pts - audio->last_pcm < 1000000)
                break;
            if (received <= 0 || pcm.count != APP_AUDIO_PCM_SAMPLES) {
                fprintf(stderr, "[live-audio] PCM interrupted rc=%d; restarting capture\n", received);
                stop_capture(audio);
                audio->retry_after = video_pts + 1000000;
                break;
            }
            audio->last_pcm = video_pts;
            int64_t captured = (int64_t)pcm.pts + audio->clock_offset;
            if (captured < 0 || (uint64_t)captured + 300000 < video_pts)
                continue;
            if ((uint64_t)captured > audio->next_pts + LIVE_FRAME_US) {
                audio->next_pts = (uint64_t)captured;
                audio->count = 0;
            }
            const uint8_t *input = (const uint8_t *)pcm.samples;
            uint8_t *output = (uint8_t *)(audio->pending + audio->count);
            int converted = swr_convert(audio->resampler, &output, APP_AUDIO_PCM_SAMPLES, &input, pcm.count);
            if (converted < 0) {
                stop_capture(audio);
                audio->retry_after = video_pts + 1000000;
                break;
            }
            audio->count += converted;
            if (audio->count < BF01_PCMA_SAMPLES || audio->next_pts > video_pts)
                continue;
        }
        int error = send_packet(audio, publisher);
        if (error)
            return error;
    }
    return 0;
}
#else
struct live_audio *app_live_audio_open(uint64_t video_pts, uint64_t capture_pts)
{
    (void)video_pts;
    (void)capture_pts;
    return NULL;
}
void app_live_audio_close(struct live_audio *audio) { (void)audio; }
int app_live_audio_send(struct live_audio *audio, struct bf01_rtsp_publish *publisher, uint64_t video_pts)
{
    (void)audio;
    (void)publisher;
    (void)video_pts;
    return 0;
}
#endif
