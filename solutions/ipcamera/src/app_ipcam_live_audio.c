#include "app_ipcam_live_audio.h"

#if defined(BF01_BOOT_CAPTURE) && defined(BF01_AUDIO_DUPLEX) && defined(AUDIO_SUPPORT)
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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
    uint64_t last_pcm;
    int64_t clock_offset;
    int source;
};

static struct {
    pthread_mutex_t mutex;
    pthread_cond_t stop;
    enum { MIC_IDLE, MIC_STARTING, MIC_READY, MIC_STOPPING } state;
    uint64_t retry_after;
} mic = { .mutex = PTHREAD_MUTEX_INITIALIZER, .stop = PTHREAD_COND_INITIALIZER };

static uint64_t audio_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void log_capture_dma(const char *phase)
{
    FILE *status = fopen("/proc/audio_debug/i2s0", "r");
    if (!status)
        return;
    char line[160];
    while (fgets(line, sizeof(line), status)) {
        if (!strncmp(line, "i2s_int=", 8) || !strncmp(line, "dma_req=", 8))
            fprintf(stderr, "[live-audio] %s %s", phase, line);
    }
    fclose(status);
}

static void *mic_worker(void *unused)
{
    (void)unused;
    pthread_detach(pthread_self());
    uint64_t started = audio_ms();
    APP_PARAM_AUDIO_CFG_T *parameters = app_ipcam_Audio_Param_Get();
    int error = !app_ipcam_BootVideo_AudioReleased() || !parameters || parameters->bInit ?
        EBUSY : app_ipcam_Audio_CaptureInit();
    int initialized = !error;
    if (initialized)
        error = app_ipcam_Audio_CaptureBeginLive();
    fprintf(stderr, "[live-audio] MIC start rc=%d elapsed_ms=%llu released=%d\n", error,
        (unsigned long long)(audio_ms() - started), app_ipcam_BootVideo_AudioReleased());
    if (!error)
        log_capture_dma("start");
    pthread_mutex_lock(&mic.mutex);
    if (!error && mic.state == MIC_STARTING) {
        mic.state = MIC_READY;
        while (mic.state == MIC_READY)
            pthread_cond_wait(&mic.stop, &mic.mutex);
    }
    pthread_mutex_unlock(&mic.mutex);
    if (!error) {
        log_capture_dma("stop");
        app_ipcam_Audio_CaptureEnd();
    }
    if (initialized)
        app_ipcam_Audio_CaptureUnInit();
    pthread_mutex_lock(&mic.mutex);
    if (error)
        mic.retry_after = audio_ms() + 1000;
    mic.state = MIC_IDLE;
    pthread_mutex_unlock(&mic.mutex);
    return NULL;
}

static int mic_ready(void)
{
    pthread_mutex_lock(&mic.mutex);
    if (mic.state == MIC_IDLE && audio_ms() >= mic.retry_after && app_ipcam_BootVideo_AudioReleased()) {
        pthread_t worker;
        mic.state = MIC_STARTING;
        int error = pthread_create(&worker, NULL, mic_worker, NULL);
        if (error) {
            mic.state = MIC_IDLE;
            mic.retry_after = audio_ms() + 1000;
            fprintf(stderr, "[live-audio] MIC worker rc=%d\n", error);
        }
    }
    int ready = mic.state == MIC_READY;
    pthread_mutex_unlock(&mic.mutex);
    return ready;
}

static unsigned char encode_alaw(int16_t sample)
{
    unsigned int magnitude = sample < 0 ? -1 - sample : sample;
    unsigned int segment = 0;
    for (unsigned int level = magnitude >> 8; level; level >>= 1)
        ++segment;
    unsigned int mantissa = magnitude >> (segment ? segment + 3 : 4);
    return ((segment << 4) | (mantissa & 15)) ^ (sample < 0 ? 0x55 : 0xd5);
}

static void stop_capture(struct live_audio *audio, int retry)
{
    pthread_mutex_lock(&mic.mutex);
    if (mic.state == MIC_READY || mic.state == MIC_STARTING) {
        mic.state = MIC_STOPPING;
        mic.retry_after = retry ? audio_ms() + 1000 : 0;
        pthread_cond_signal(&mic.stop);
    }
    pthread_mutex_unlock(&mic.mutex);
    swr_free(&audio->resampler);
    audio->count = 0;
    audio->last_pcm = 0;
}

void app_live_audio_close(struct live_audio *audio)
{
    if (!audio)
        return;
    stop_capture(audio, 0);
    free(audio);
}

struct live_audio *app_live_audio_open(uint64_t video_pts, uint64_t capture_pts)
{
    struct live_audio *audio = calloc(1, sizeof(*audio));
    if (!audio)
        return NULL;
    audio->clock_offset = capture_pts ? (int64_t)video_pts - (int64_t)capture_pts : 0;
    audio->next_pts = video_pts;
    if (app_ipcam_Microphone_LiveEnabled())
        mic_ready();
    return audio;
}

static int send_packet(struct live_audio *audio, struct bf01_rtsp_publish *publisher)
{
    unsigned char payload[BF01_PCMA_SAMPLES];
    if (audio->count >= BF01_PCMA_SAMPLES && !app_ipcam_Microphone_LiveEnabled())
        stop_capture(audio, 0);
    int have_pcm = audio->count >= BF01_PCMA_SAMPLES;
    if (have_pcm) {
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
    if (audio->source != (have_pcm ? 1 : -1)) {
        fprintf(stderr, "[live-audio] PCMA 8000 mono 64000 source=%s pts=%llu bytes=%zu\n",
            have_pcm ? "mic" : "silence", (unsigned long long)audio->next_pts, sizeof(payload));
        audio->source = have_pcm ? 1 : -1;
    }
    audio->next_pts += LIVE_PACKET_US;
    return 0;
}

static int start_resampler(struct live_audio *audio)
{
    audio->resampler = swr_alloc_set_opts(NULL, AV_CH_LAYOUT_MONO, AV_SAMPLE_FMT_S16, LIVE_OUTPUT_RATE,
        AV_CH_LAYOUT_MONO, AV_SAMPLE_FMT_S16, LIVE_INPUT_RATE, 0, NULL);
    if (!audio->resampler || swr_init(audio->resampler) < 0)
        return EIO;
    audio->last_pcm = audio_ms();
    return 0;
}

int app_live_audio_send(struct live_audio *audio, struct bf01_rtsp_publish *publisher, uint64_t video_pts)
{
    if (!audio)
        return 0;
    int enabled = app_ipcam_Microphone_LiveEnabled();
    if (!enabled)
        stop_capture(audio, 0);
    else if (!audio->resampler && mic_ready() && start_resampler(audio)) {
        fprintf(stderr, "[live-audio] resampler init failed\n");
        stop_capture(audio, 1);
    }
    if (video_pts > audio->next_pts + 300000) {
        audio->next_pts = video_pts;
        audio->count = 0;
    }
    for (int budget = 0; budget < 16 && audio->next_pts <= video_pts; ++budget) {
        if (audio->resampler && audio->count < BF01_PCMA_SAMPLES) {
            APP_AUDIO_PCM_FRAME pcm;
            int received = app_ipcam_Audio_CaptureRead(&pcm);
            uint64_t now = audio_ms();
            if (received < 0 || (!received && now - audio->last_pcm >= 1000)) {
                fprintf(stderr, "[live-audio] PCM interrupted rc=%d idle_ms=%llu; async restart\n",
                    received, (unsigned long long)(now - audio->last_pcm));
                stop_capture(audio, 1);
                continue;
            }
            if (!received) {
                if (audio->source == 1 && now - audio->last_pcm < 150)
                    break;
                int error = send_packet(audio, publisher);
                if (error)
                    return error;
                continue;
            }
            audio->last_pcm = now;
            int64_t captured = (int64_t)pcm.pts + audio->clock_offset;
            if (captured < 0 || (uint64_t)captured + 300000 < video_pts)
                continue;
            if ((uint64_t)captured > audio->next_pts + LIVE_FRAME_US) {
                if (!audio->source && (uint64_t)captured > video_pts) {
                    int error = send_packet(audio, publisher);
                    if (error)
                        return error;
                }
                audio->next_pts = (uint64_t)captured;
                audio->count = 0;
            }
            const uint8_t *input = (const uint8_t *)pcm.samples;
            uint8_t *output = (uint8_t *)(audio->pending + audio->count);
            int converted = swr_convert(audio->resampler, &output, APP_AUDIO_PCM_SAMPLES, &input, pcm.count);
            if (converted < 0) {
                fprintf(stderr, "[live-audio] resampler rc=%d\n", converted);
                stop_capture(audio, 1);
                continue;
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
