#ifndef APP_IPCAM_STREAM_H
#define APP_IPCAM_STREAM_H

#include <strings.h>
#include "cJSON.h"

struct app_live_size {
    unsigned int width;
    unsigned int height;
};

static inline const struct app_live_size *app_ipcam_Stream_ProfileSize(const cJSON *profile)
{
    static const struct app_live_size qhd = {2560, 1440};
    static const struct app_live_size fhd = {1920, 1080};
    static const struct app_live_size hd = {1280, 720};
    if (!cJSON_IsString(profile))
        return NULL;
    const char *name = profile->valuestring;
    if (!strcasecmp(name, "QHD") || !strcasecmp(name, "2K"))
        return &qhd;
    if (!strcasecmp(name, "FHD") || !strcasecmp(name, "main") || !strcasecmp(name, "1080P"))
        return &fhd;
    if (!strcasecmp(name, "HD") || !strcasecmp(name, "sub") || !strcasecmp(name, "720P"))
        return &hd;
    return NULL;
}

int app_ipcam_Stream_Apply(const cJSON *request, cJSON *reply);
int app_ipcam_Stream_Resolution(const cJSON *value);
void app_ipcam_Stream_Status(cJSON *reply);
void app_ipcam_Stream_Stop(void);

#endif
