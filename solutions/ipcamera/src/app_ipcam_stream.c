#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "app_ipcam_paramparse.h"
#include "app_ipcam_stream.h"
#include "app_ipcam_settings.h"
#include "app_ipcam_live_audio.h"
#include "bf01_rtsp_publish.h"
#include "cvi_mbuf.h"
#include "cvi_sys.h"
#include "app_ipcam_event.h"
#include "app_ipcam_capture.h"
#include "app_ipcam_venc.h"

static pthread_mutex_t stream_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_t stream_thread;
static int stream_joinable;
static int stream_running;
static int stream_stopping;
static int stream_error;
static unsigned int stream_generation;
static unsigned int stream_channel;
static unsigned int stream_target_channel;
static int stream_switching;
static uint64_t stream_frames;
static uint64_t stream_expiry;
static unsigned int stream_reconnects;
static char stream_id[129];
static char stream_url[1600];
static char stream_state[16] = "idle";

static uint64_t stream_clock(void)
{
    struct timespec timestamp;
    clock_gettime(CLOCK_MONOTONIC, &timestamp);
    return (uint64_t)timestamp.tv_sec * 1000 + timestamp.tv_nsec / 1000000;
}

static int stopping(void)
{
    pthread_mutex_lock(&stream_mutex);
    int result = stream_stopping || stream_switching;
    pthread_mutex_unlock(&stream_mutex);
    return result;
}

static APP_VENC_CHN_CFG_S *stream_encoder(unsigned int channel)
{
    APP_PARAM_VENC_CTX_S *venc = app_ipcam_Venc_Param_Get();
    if (!venc || channel >= VENC_CHN_MAX || (int)channel >= venc->s32VencChnCnt)
        return NULL;
    APP_VENC_CHN_CFG_S *encoder = app_ipcam_VencChnCfg_Get((VENC_CHN)channel);
    if (!encoder || !encoder->bEnable || !encoder->bStart || !(encoder->StreamTo & 1) ||
        (encoder->enType != PT_H264 && encoder->enType != PT_H265) || encoder->enGopMode == VENC_GOPMODE_BIPREDB)
        return NULL;
    return encoder;
}

static int stream_resolve_channel(const struct app_live_size *size, unsigned int *channel)
{
    APP_PARAM_RTSP_T *rtsp = app_ipcam_Rtsp_Param_Get();
    if (!rtsp || rtsp->session_cnt <= 0 || rtsp->session_cnt > RTSP_INSTANCE_NUM)
        return EINVAL;
    for (int session = 0; session < rtsp->session_cnt; ++session) {
        APP_VENC_CHN_CFG_S *encoder = stream_encoder(rtsp->VencChn[session]);
        if (encoder && encoder->u32Width == size->width && encoder->u32Height == size->height) {
            *channel = rtsp->VencChn[session];
            return 0;
        }
    }
    fprintf(stderr, "[live] no active encoder for %ux%u\n", size->width, size->height);
    return ENODEV;
}

static int stream_session(void)
{
    APP_VENC_CHN_CFG_S *encoder = stream_encoder(stream_channel);
    if (!encoder)
        return ENODEV;
    CVI_MBUF_HANDLE *reader = NULL;
    CVI_MEDIA_FRAME_INFO_T frame = {0};
    struct bf01_rtsp_publish *publisher = NULL;
    int error = 0;
    reader = app_ipcam_Mbuf_CreateReader(encoder->VencChn, 1);
    frame.frameBuf = malloc(CVI_MBUF_STREAM_MAX_SIZE);
    if (!reader || !frame.frameBuf)
        error = ENOMEM;
    else if (CVI_VENC_RequestIDR(encoder->VencChn, CVI_TRUE) != CVI_SUCCESS)
        error = EIO;
    uint64_t progress = stream_clock();
    int first_frame_sent = 0;
    uint64_t previous_pts = 0;
    uint32_t previous_index = 0;
    uint64_t recovery_started = 0;
    unsigned int recovery_discarded = 0;
    const int codec = !error && encoder->enType == PT_H265 ? 265 : 264;
    struct live_audio *audio = NULL;
    while (!error && !stopping()) {
        uint64_t now = stream_clock();
        if (stream_expiry && app_event_realtime() >= stream_expiry) {
            error = ESTALE;
            break;
        }
        if (now - progress > (publisher ? 5000 : 10000)) {
            fprintf(stderr, "[live] phase=%s errno=%d stalled_ms=%llu discarded=%u\n",
                recovery_started ? "resync" : (publisher ? "read-frame" : "first-frame"),
                ETIMEDOUT, (unsigned long long)(now - progress), recovery_discarded);
            error = ETIMEDOUT;
            break;
        }
        frame.frameBufLen = CVI_MBUF_STREAM_MAX_SIZE;
        int received = app_ipcam_Mbuf_ReadFrame(reader, 0, &frame, 100);
        if (received <= 0) {
            if (received < 0)
                usleep(10000);
            continue;
        }
        if (frame.frameParam.frameType == CVI_MEDIA_AFRAME_A)
            continue;
        if (!frame.frameParam.frameLen || frame.frameParam.frameLen > CVI_MBUF_STREAM_MAX_SIZE) {
            error = EIO;
            break;
        }
        CVI_U64 current_pts = 0;
        if (CVI_SYS_GetCurPTS(&current_pts) == CVI_SUCCESS &&
            current_pts > frame.frameParam.framePts && current_pts - frame.frameParam.framePts > 500000) {
            if (!recovery_started) {
                recovery_started = stream_clock();
                int request = CVI_VENC_RequestIDR(encoder->VencChn, CVI_TRUE);
                fprintf(stderr, "[live] stale frame age_ms=%llu index=%u request_rc=%d\n",
                    (unsigned long long)((current_pts - frame.frameParam.framePts) / 1000),
                    frame.frameParam.frameIndex, request);
            }
            recovery_discarded++;
            continue;
        }
        uint32_t frame_index = frame.frameParam.frameIndex;
        if (publisher && (recovery_started || frame_index != (uint32_t)(previous_index + 1u))) {
            int idr = bf01_rtsp_publish_is_idr(codec, frame.frameBuf, frame.frameParam.frameLen);
            if (!recovery_started) {
                recovery_started = stream_clock();
                int request = idr ? CVI_SUCCESS : CVI_VENC_RequestIDR(encoder->VencChn, CVI_TRUE);
                fprintf(stderr, "[live] sequence gap expected=%u received=%u idr=%d request_rc=%d\n",
                    (uint32_t)(previous_index + 1u), frame_index, idr, request);
            }
            if (!idr) {
                recovery_discarded++;
                continue;
            }
        }
        if (!publisher) {
            if (frame.frameParam.frameType != CVI_MEDIA_VFRAME_I ||
                !bf01_rtsp_publish_is_idr(codec, frame.frameBuf, frame.frameParam.frameLen))
                continue;
            audio = app_live_audio_open(frame.frameParam.framePts, current_pts);
            if (!audio)
                fprintf(stderr, "[live-audio] encoder unavailable; video only\n");
            error = bf01_rtsp_publish_open(&publisher, stream_url,
                codec, encoder->u32Width, encoder->u32Height, frame.frameBuf, frame.frameParam.frameLen,
                frame.frameParam.framePts, audio != NULL);
            if (error == EPROTO && audio) {
                fprintf(stderr, "[live-audio] RTSP negotiation failed; retrying video only\n");
                app_live_audio_close(audio);
                audio = NULL;
                error = bf01_rtsp_publish_open(&publisher, stream_url,
                    codec, encoder->u32Width, encoder->u32Height, frame.frameBuf, frame.frameParam.frameLen,
                    frame.frameParam.framePts, 0);
            }
            if (error == ENODATA && stream_clock() - progress <= 10000) {
                app_live_audio_close(audio);
                audio = NULL;
                error = 0;
                CVI_VENC_RequestIDR(encoder->VencChn, CVI_TRUE);
                continue;
            }
            if (error)
                break;
        }
        if (previous_pts && frame.frameParam.framePts <= previous_pts) {
            error = EPROTO;
            break;
        }
        previous_pts = frame.frameParam.framePts;
        error = bf01_rtsp_publish_frame(publisher, frame.frameBuf, frame.frameParam.frameLen, previous_pts);
        if (error)
            break;
        if (!first_frame_sent) {
            int readiness = open("/run/ipcamera-wifi/live-first-frame", O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (readiness >= 0)
                close(readiness);
            first_frame_sent = 1;
        }
        progress = stream_clock();
        previous_index = frame_index;
        if (recovery_started) {
            fprintf(stderr, "[live] resynced on IDR index=%u discarded=%u elapsed_ms=%llu\n",
                frame_index, recovery_discarded, (unsigned long long)(progress - recovery_started));
            recovery_started = 0;
            recovery_discarded = 0;
        }
        pthread_mutex_lock(&stream_mutex);
        stream_frames++;
        if (!stream_stopping && !stream_switching && strcmp(stream_state, "pushing")) {
            strcpy(stream_state, "pushing");
            stream_error = 0;
            stream_generation++;
            fprintf(stderr, "[live] publishing streamId=%s channel=%u size=%ux%u first_pts=%llu\n",
                stream_id, stream_channel, encoder->u32Width, encoder->u32Height, (unsigned long long)previous_pts);
        }
        pthread_mutex_unlock(&stream_mutex);
        if (!stopping())
            error = app_live_audio_send(audio, publisher, previous_pts);
    }
    app_live_audio_close(audio);
    if (error)
        bf01_rtsp_publish_abort(publisher);
    else
        bf01_rtsp_publish_close(publisher);
    if (reader)
        app_ipcam_Mbuf_DestoryReader(reader);
    free(frame.frameBuf);
    return error;
}

static int stream_retryable(int error)
{
    return error == ETIMEDOUT || error == ECONNRESET || error == EPIPE ||
        error == ECONNREFUSED || error == ENETDOWN || error == ENETRESET ||
        error == ENETUNREACH || error == EHOSTUNREACH || error == EAGAIN;
}

static void *stream_worker(void *context)
{
    (void)context;
    int error = 0;
    unsigned int delay = 500;
    pthread_mutex_lock(&stream_mutex);
    while (!stream_stopping) {
        if (stream_switching) {
            stream_channel = stream_target_channel;
            stream_switching = 0;
            stream_frames = 0;
            stream_error = 0;
            delay = 500;
        }
        uint64_t previous_frames = stream_frames;
        pthread_mutex_unlock(&stream_mutex);
        error = stream_session();
        pthread_mutex_lock(&stream_mutex);
        if (stream_switching)
            continue;
        if (stream_stopping || !stream_retryable(error) || !stream_expiry)
            break;
        if (app_event_realtime() >= stream_expiry) {
            error = ESTALE;
            break;
        }
        if (stream_frames != previous_frames)
            delay = 500;
        stream_error = error;
        strcpy(stream_state, "starting");
        stream_reconnects++;
        stream_generation++;
        fprintf(stderr, "[live] reconnect streamId=%s attempt=%u errno=%d frames=%llu backoff_ms=%u\n",
            stream_id, stream_reconnects, error, (unsigned long long)stream_frames, delay);
        pthread_mutex_unlock(&stream_mutex);
        uint64_t deadline = stream_clock() + delay;
        while (!stopping() && stream_clock() < deadline && app_event_realtime() < stream_expiry)
            usleep(100000);
        pthread_mutex_lock(&stream_mutex);
        if (app_event_realtime() >= stream_expiry) {
            error = ESTALE;
            break;
        }
        delay = delay < 2500 ? delay * 2 : 5000;
    }
    stream_error = stream_stopping ? 0 : error;
    strcpy(stream_state, stream_stopping ? "idle" : "fail");
    stream_generation++;
    stream_running = 0;
    fprintf(stderr, "[live] finished streamId=%s state=%s errno=%d frames=%llu\n",
        stream_id, stream_state, stream_error, (unsigned long long)stream_frames);
    pthread_mutex_unlock(&stream_mutex);
    return NULL;
}

void app_ipcam_Stream_Status(cJSON *reply)
{
    pthread_mutex_lock(&stream_mutex);
    cJSON *status = cJSON_CreateObject();
    cJSON_AddStringToObject(status, "streamId", stream_id);
    cJSON_AddStringToObject(status, "state", stream_state);
    cJSON_AddNumberToObject(status, "generation", stream_generation);
    cJSON_AddNumberToObject(status, "errno", stream_error);
    cJSON_AddNumberToObject(status, "frames", (double)stream_frames);
    APP_VENC_CHN_CFG_S *encoder = stream_running ? stream_encoder(stream_channel) : NULL;
    if (encoder) {
        cJSON_AddNumberToObject(status, "channel", stream_channel);
        cJSON_AddNumberToObject(status, "width", encoder->u32Width);
        cJSON_AddNumberToObject(status, "height", encoder->u32Height);
    }
    cJSON_AddNumberToObject(status, "reconnects", stream_reconnects);
    cJSON_AddItemToObject(reply, "stream", status);
    pthread_mutex_unlock(&stream_mutex);
}

int app_ipcam_Stream_Resolution(const cJSON *value)
{
    const struct app_live_size *size = app_ipcam_Stream_ProfileSize(value);
    if (!size)
        return EINVAL;
    unsigned int channel;
    int error = stream_resolve_channel(size, &channel);
    if (error)
        return error;
    pthread_mutex_lock(&stream_mutex);
    if (stream_running && !stream_stopping && channel != stream_target_channel) {
        fprintf(stderr, "[live] video_resolution=%s channel=%u->%u\n",
            value->valuestring, stream_target_channel, channel);
        stream_target_channel = channel;
        stream_switching = 1;
        strcpy(stream_state, "starting");
        stream_generation++;
    }
    pthread_mutex_unlock(&stream_mutex);
    return 0;
}

int app_ipcam_Stream_Apply(const cJSON *request, cJSON *reply)
{
    const cJSON *action = cJSON_GetObjectItemCaseSensitive(request, "action");
    const cJSON *identity = cJSON_GetObjectItemCaseSensitive(request, "streamId");
    const cJSON *url = cJSON_GetObjectItemCaseSensitive(request, "pushUrl");
    const cJSON *protocol = cJSON_GetObjectItemCaseSensitive(request, "pushProtocol");
    const cJSON *profile = cJSON_GetObjectItemCaseSensitive(request, "profile");
    const cJSON *expiry = cJSON_GetObjectItemCaseSensitive(request, "expireTime");
    unsigned int requested_channel = 0;
    if (!cJSON_IsString(action) || !cJSON_IsString(identity) || !*identity->valuestring ||
        strlen(identity->valuestring) >= sizeof(stream_id))
        return EINVAL;
    if (!strcmp(action->valuestring, "start")) {
        const struct app_live_size *size = app_ipcam_Stream_ProfileSize(profile);
        if (!cJSON_IsString(url) || strncmp(url->valuestring, "rtsp://", 7) ||
            strlen(url->valuestring) >= sizeof(stream_url) || !size ||
            !cJSON_IsString(protocol) || strcmp(protocol->valuestring, "RTSP"))
            return ENOTSUP;
        if (!cJSON_IsNumber(expiry) ||
            !(expiry->valuedouble >= 1000000000000.0 && expiry->valuedouble <= 9999999999999.0) ||
            expiry->valuedouble <= (double)app_event_realtime())
            return ESTALE;
        if (!strcasecmp(profile->valuestring, "main")) {
            cJSON *settings = NULL;
            int load_error = app_settings_load(&settings);
            if (load_error && load_error != ENOENT)
                fprintf(stderr, "[live] settings errno=%d, using default main profile\n", load_error);
            const cJSON *resolution = cJSON_GetObjectItemCaseSensitive(settings, "video_resolution");
            if (resolution)
                size = app_ipcam_Stream_ProfileSize(resolution);
            cJSON_Delete(settings);
            if (!size)
                return EINVAL;
        }
        int mode_error = stream_resolve_channel(size, &requested_channel);
        if (mode_error)
            return mode_error;
        pthread_mutex_lock(&stream_mutex);
        int same_session = stream_running && !stream_stopping && stream_target_channel == requested_channel &&
            !strcmp(stream_id, identity->valuestring) && !strcmp(stream_url, url->valuestring);
        int pushing = !strcmp(stream_state, "pushing");
        pthread_mutex_unlock(&stream_mutex);
        if (same_session && app_event_live()) {
            app_ipcam_Stream_Status(reply);
            return pushing ? 0 : EINPROGRESS;
        }
        mode_error = app_event_set_live(1);
        if (!mode_error)
            mode_error = app_ipcam_Capture_Quiesce();
        if (!mode_error)
            mode_error = app_ipcam_Jpeg_Quiesce();
        if (mode_error)
            return mode_error;
    } else if (strcmp(action->valuestring, "stop"))
        return ENOTSUP;
    pthread_mutex_lock(&stream_mutex);
    if (stream_joinable && !stream_running) {
        pthread_join(stream_thread, NULL);
        stream_joinable = 0;
    }
    int error = 0;
    if (!strcmp(action->valuestring, "stop")) {
        if (*stream_id && strcmp(stream_id, identity->valuestring))
            error = EINVAL;
        else if (stream_running) {
            stream_stopping = 1;
            strcpy(stream_state, "stopping");
            error = EINPROGRESS;
        } else if (strcmp(stream_state, "idle")) {
            strcpy(stream_state, "idle");
            stream_generation++;
        }
        if (!error && app_event_live())
            error = app_ipcam_Capture_Quiesce();
        if (!error && app_event_live())
            error = app_ipcam_Jpeg_Quiesce();
        if (!error)
            error = app_event_set_live(0);
    } else if (stream_running) {
        if (stream_target_channel != requested_channel || strcmp(stream_id, identity->valuestring) ||
            strcmp(stream_url, url->valuestring)) {
            if (!stream_stopping && stream_channel != requested_channel)
                fprintf(stderr, "[live] switch profile=%s channel=%u->%u\n",
                    profile->valuestring, stream_channel, requested_channel);
            stream_stopping = 1;
            strcpy(stream_state, "stopping");
            error = EINPROGRESS;
        } else
            error = !strcmp(stream_state, "pushing") ? 0 : EINPROGRESS;
    } else if (stream_channel == requested_channel && !strcmp(stream_id, identity->valuestring) &&
        !strcmp(stream_url, url->valuestring) &&
        !strcmp(stream_state, "fail") && !stream_retryable(stream_error)) {
        error = stream_error ? stream_error : EIO;
    } else {
        stream_channel = requested_channel;
        stream_target_channel = requested_channel;
        stream_switching = 0;
        strcpy(stream_id, identity->valuestring);
        strcpy(stream_url, url->valuestring);
        strcpy(stream_state, "starting");
        stream_error = 0;
        stream_stopping = 0;
        stream_frames = 0;
        stream_reconnects = 0;
        stream_expiry = (uint64_t)expiry->valuedouble;
        stream_generation++;
        stream_running = 1;
        error = pthread_create(&stream_thread, NULL, stream_worker, NULL);
        if (!error) {
            stream_joinable = 1;
            error = EINPROGRESS;
        } else {
            stream_running = 0;
            stream_error = error;
            strcpy(stream_state, "fail");
        }
    }
    pthread_mutex_unlock(&stream_mutex);
    app_ipcam_Stream_Status(reply);
    return error;
}

void app_ipcam_Stream_Stop(void)
{
    pthread_mutex_lock(&stream_mutex);
    stream_stopping = 1;
    int joinable = stream_joinable;
    pthread_t worker = stream_thread;
    pthread_mutex_unlock(&stream_mutex);
    if (joinable)
        pthread_join(worker, NULL);
    pthread_mutex_lock(&stream_mutex);
    stream_joinable = 0;
    pthread_mutex_unlock(&stream_mutex);
}
