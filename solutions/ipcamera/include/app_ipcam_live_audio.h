#ifndef APP_IPCAM_LIVE_AUDIO_H
#define APP_IPCAM_LIVE_AUDIO_H

#include "bf01_rtsp_publish.h"

struct live_audio;
struct live_audio *app_live_audio_open(uint64_t video_pts, uint64_t capture_pts);
int app_live_audio_send(struct live_audio *audio, struct bf01_rtsp_publish *publisher, uint64_t video_pts);
void app_live_audio_close(struct live_audio *audio);

#endif
