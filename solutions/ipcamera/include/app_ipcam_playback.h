#ifndef APP_IPCAM_PLAYBACK_H
#define APP_IPCAM_PLAYBACK_H

#include "cJSON.h"

#define APP_BEEP_MAX_ID 7

int app_ipcam_Beep_Control(const cJSON *request, cJSON *reply);
int app_ipcam_Beep_Play(unsigned int id);
int app_ipcam_SquirrelDrive(void);
int app_ipcam_Beep_Preflight(unsigned int id, int master_override);

int app_ipcam_Playback_Start(void);
void app_ipcam_Playback_Stop(void);
int app_ipcam_Playback_Play(const char *filename);
void app_ipcam_Playback_Cancel(void);
int app_ipcam_Playback_Busy(void);
void app_ipcam_Playback_Control(const char *query, char *response, unsigned int size);

#endif
