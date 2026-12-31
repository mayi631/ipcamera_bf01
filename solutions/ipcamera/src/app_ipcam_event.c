#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mntent.h>
#include <openssl/rand.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "app_ipcam_event.h"
#include "app_ipcam_settings.h"
#include "app_ipcam_storage.h"

#define LIVE_FILE "/run/ipcamera-wifi/live-mode"
#define BOOT_CANCEL_FILE "/run/ipcamera-wifi/boot-media-cancelled"

static int config_directory(char *directory, size_t capacity, int create)
{
    FILE *mounts = setmntent("/proc/mounts", "r");
    if (!mounts)
        return errno;
    struct mntent entry;
    char buffer[4096];
    int cfg_found = 0, data_found = 0, cfg_readonly = 0, data_readonly = 0;
    while (getmntent_r(mounts, &entry, buffer, sizeof(buffer))) {
        if (!strcmp(entry.mnt_dir, "/mnt/cfg")) {
            cfg_found = 1;
            cfg_readonly = hasmntopt(&entry, "rw") == NULL;
        } else if (!strcmp(entry.mnt_dir, "/mnt/data")) {
            data_found = 1;
            data_readonly = hasmntopt(&entry, "rw") == NULL;
        }
    }
    int error = ferror(mounts) ? EIO : 0;
    endmntent(mounts);
    if (error)
        return error;
    if (!cfg_found && !data_found)
        return ENODEV;
    const char *selected = cfg_found ? "/mnt/cfg/ipcamera" : "/mnt/data/ipcamera-config";
    int length = snprintf(directory, capacity, "%s", selected);
    if (length < 0 || (size_t)length >= capacity)
        return ENAMETOOLONG;
    if (!create)
        return 0;
    if (cfg_found ? cfg_readonly : data_readonly)
        return EROFS;
    if (mkdir(directory, 0700) && errno != EEXIST)
        return errno;
    struct stat info;
    if (lstat(directory, &info))
        return errno;
    if (!S_ISDIR(info.st_mode) || info.st_uid != geteuid())
        return EACCES;
    if ((info.st_mode & 07777) == 0700)
        return 0;
    return chmod(directory, 0700) ? errno : 0;
}

int app_event_config_path(const char *name, char *path, size_t capacity)
{
    if (!name || !*name || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..") || !path || !capacity)
        return EINVAL;
    char directory[PATH_MAX];
    int error = config_directory(directory, sizeof(directory), 0);
    if (error)
        return error;
    int length = snprintf(path, capacity, "%s/%s", directory, name);
    return length < 0 || (size_t)length >= capacity ? ENAMETOOLONG : 0;
}

int app_event_config_prepare(void)
{
    char directory[PATH_MAX];
    return config_directory(directory, sizeof(directory), 1);
}

const char *app_event_text(const cJSON *object, const char *name)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, name);
    return cJSON_IsString(value) ? value->valuestring : "";
}

uint64_t app_event_realtime(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int app_event_read_json(const char *path, cJSON **value)
{
    *value = NULL;
    int descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (descriptor < 0)
        return errno;
    struct stat info;
    int error = fstat(descriptor, &info) ? errno : 0;
    if (!error && (!S_ISREG(info.st_mode) || info.st_size <= 0 || info.st_size > 65536))
        error = EINVAL;
    char *text = !error ? malloc((size_t)info.st_size + 1) : NULL;
    if (!error && !text)
        error = ENOMEM;
    size_t offset = 0;
    while (!error && offset < (size_t)info.st_size) {
        ssize_t count = read(descriptor, text + offset, (size_t)info.st_size - offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            error = count < 0 ? errno : EIO;
        else
            offset += (size_t)count;
    }
    close(descriptor);
    if (!error) {
        text[offset] = 0;
        *value = cJSON_ParseWithOpts(text, NULL, 1);
        if (!cJSON_IsObject(*value)) {
            cJSON_Delete(*value);
            *value = NULL;
            error = EPROTO;
        }
    }
    free(text);
    return error;
}

int app_event_write_json(const char *path, const cJSON *value)
{
    char temporary[PATH_MAX], parent[PATH_MAX];
    if (snprintf(temporary, sizeof(temporary), "%s.XXXXXX", path) >= (int)sizeof(temporary) ||
        snprintf(parent, sizeof(parent), "%s", path) >= (int)sizeof(parent))
        return ENAMETOOLONG;
    char *slash = strrchr(parent, '/');
    if (!slash)
        return EINVAL;
    *slash = 0;
    cJSON *stored = NULL;
    int unchanged = !app_event_read_json(path, &stored) && cJSON_Compare(stored, value, 1);
    cJSON_Delete(stored);
    if (unchanged)
        return 0;
    char *text = cJSON_PrintUnformatted(value);
    if (!text)
        return ENOMEM;
    int descriptor = mkostemp(temporary, O_CLOEXEC);
    int error = descriptor < 0 ? errno : 0;
    size_t offset = 0, length = strlen(text);
    while (!error && offset < length) {
        ssize_t count = write(descriptor, text + offset, length - offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            error = count < 0 ? errno : EIO;
        else
            offset += (size_t)count;
    }
    if (!error && fsync(descriptor))
        error = errno;
    if (descriptor >= 0 && close(descriptor) && !error)
        error = errno;
    if (!error && rename(temporary, path))
        error = errno;
    if (!error) {
        descriptor = open(*parent ? parent : "/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (descriptor < 0)
            error = errno;
        else {
            if (fsync(descriptor))
                error = errno;
            close(descriptor);
        }
    }
    if (error)
        unlink(temporary);
    cJSON_free(text);
    return error;
}

static int filter_percent(const cJSON *value)
{
    if (!cJSON_IsString(value))
        return 0;
    return !strcmp(value->valuestring, "low") ? 30 : !strcmp(value->valuestring, "medium") ? 60 :
        !strcmp(value->valuestring, "high") ? 80 : 0;
}

static int datetime_format(const cJSON *value)
{
    if (!cJSON_IsString(value))
        return -1;
    return !strcmp(value->valuestring, "yyyy-MM-dd HH:mm:ss") ? 0 :
        !strcmp(value->valuestring, "MM/dd/yyyy HH:mm:ss") ? 1 :
        !strcmp(value->valuestring, "dd-MM-yyyy HH:mm:ss") ? 2 : -1;
}

int app_event_policy_field(const char *name)
{
    return name && (!strcmp(name, "pir_record_dur") || !strcmp(name, "ai_detect_switch") ||
        !strcmp(name, "bird_detect_switch") || !strcmp(name, "squirrel_detect_switch") ||
        !strcmp(name, "squirrel_drive_switch") || !strcmp(name, "other_detect_switch") || !strcmp(name, "image_filter_level") ||
        !strcmp(name, "datetime_wm_switch") || !strcmp(name, "datetime_wm_format"));
}

int app_event_policy_load(struct app_event_policy *policy)
{
    *policy = (struct app_event_policy){
        .ai_enabled = 1, .bird_alarm = 1, .squirrel_alarm = 1, .squirrel_drive = 1, .record_seconds = 10,
        .datetime_enabled = -1, .datetime_format = -1
    };
    cJSON *saved = NULL;
    int error = app_settings_load(&saved);
    if (error)
        return error;
    policy->ai_configured = cJSON_GetObjectItemCaseSensitive(saved, "ai_detect_switch") != NULL;
    const struct { const char *name; int *destination; } switches[] = {
        {"ai_detect_switch", &policy->ai_enabled}, {"bird_detect_switch", &policy->bird_alarm},
        {"squirrel_detect_switch", &policy->squirrel_alarm}, {"squirrel_drive_switch", &policy->squirrel_drive},
        {"other_detect_switch", &policy->other_alarm}
    };
    for (size_t index = 0; index < sizeof(switches) / sizeof(switches[0]); index++) {
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(saved, switches[index].name);
        if (value && !cJSON_IsBool(value))
            error = EPROTO;
        else if (value)
            *switches[index].destination = cJSON_IsTrue(value);
    }
    const cJSON *duration = cJSON_GetObjectItemCaseSensitive(saved, "pir_record_dur");
    if (duration) {
        policy->record_configured = 1;
        policy->record_seconds = duration->valueint;
    }
    const cJSON *filter = cJSON_GetObjectItemCaseSensitive(saved, "image_filter_level");
    if (filter) {
        policy->confidence_percent = filter_percent(filter);
        if (!policy->confidence_percent)
            error = EPROTO;
    }
    const cJSON *enabled = cJSON_GetObjectItemCaseSensitive(saved, "datetime_wm_switch");
    if (enabled) {
        if (!cJSON_IsBool(enabled))
            error = EPROTO;
        else
            policy->datetime_enabled = cJSON_IsTrue(enabled);
    }
    const cJSON *format = cJSON_GetObjectItemCaseSensitive(saved, "datetime_wm_format");
    if (format) {
        policy->datetime_format = datetime_format(format);
        if (policy->datetime_format < 0)
            error = EPROTO;
    }
    cJSON_Delete(saved);
    return error;
}

int app_event_live(void)
{
    return access(LIVE_FILE, F_OK) == 0;
}

int app_event_boot_cancelled(void)
{
    return app_event_live() || access(BOOT_CANCEL_FILE, F_OK) == 0;
}

int app_event_set_live(int enabled)
{
    if (!enabled)
        return unlink(LIVE_FILE) && errno != ENOENT ? errno : 0;
    if (mkdir("/run/ipcamera-wifi", 0700) && errno != EEXIST)
        return errno;
    int cancelled = open(BOOT_CANCEL_FILE, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (cancelled < 0)
        return errno;
    close(cancelled);
    int descriptor = open(LIVE_FILE, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (descriptor < 0)
        return errno;
    close(descriptor);
    return 0;
}

int app_event_begin(cJSON **event)
{
    *event = NULL;
    struct app_event_policy policy;
    int error = app_event_policy_load(&policy);
    if (error)
        return error;
    cJSON *ai = NULL;
    error = app_event_read_json("/run/ipcamera-ai/result.json", &ai);
    if (error)
        return error;
    unsigned char random[8];
    char identity[17];
    if (RAND_bytes(random, sizeof(random)) != 1) {
        cJSON_Delete(ai);
        return EIO;
    }
    for (size_t index = 0; index < sizeof(random); index++)
        snprintf(identity + index * 2, 3, "%02x", random[index]);
    cJSON *value = cJSON_CreateObject();
    if (!value) {
        cJSON_Delete(ai);
        return ENOMEM;
    }
    cJSON_AddStringToObject(value, "eventId", identity);
    cJSON_AddItemToObject(value, "ai", ai);
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    cJSON_AddNumberToObject(value, "captureUptimeMs", (double)((uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000));
    char boot_id[64] = {0};
    FILE *input = fopen("/proc/sys/kernel/random/boot_id", "r");
    if (input) {
        if (!fgets(boot_id, sizeof(boot_id), input))
            boot_id[0] = 0;
        fclose(input);
    }
    boot_id[strcspn(boot_id, "\r\n")] = 0;
    cJSON_AddStringToObject(value, "bootId", boot_id);
    cJSON_AddNumberToObject(value, "eventTime", app_event_realtime() >= 1577836800000ULL ? (double)app_event_realtime() : 0);
    cJSON_AddBoolToObject(value, "birdAlarm", policy.bird_alarm);
    cJSON_AddBoolToObject(value, "squirrelAlarm", policy.squirrel_alarm);
    cJSON_AddBoolToObject(value, "otherAlarm", policy.other_alarm);
    *event = value;
    return 0;
}

int app_event_media(const char *directory, cJSON *event, const char *purpose, const char *path)
{
    if (app_event_live())
        return ECANCELED;
    struct stat info;
    if (stat(path, &info))
        return errno;
    if (!S_ISREG(info.st_mode) || !info.st_size)
        return EINVAL;
    char manifest[PATH_MAX];
    if (snprintf(manifest, sizeof(manifest), "%s/%s.upload.json", directory, purpose) >= (int)sizeof(manifest))
        return ENAMETOOLONG;
    cJSON *job = cJSON_Duplicate(event, 1);
    if (!job)
        return ENOMEM;
    cJSON_AddStringToObject(job, "purpose", purpose);
    cJSON_AddStringToObject(job, "path", path);
    cJSON_AddStringToObject(job, "fileType", !strcmp(purpose, "image") ? "jpg" : "mp4");
    cJSON_AddStringToObject(job, "state", "pending");
    cJSON_AddNumberToObject(job, "sourceSize", (double)info.st_size);
    int video = !strcmp(purpose, "cloud_video");
    int error = video ? app_ipcam_Storage_VideoPending(path, 1) : 0;
    if (!error) {
        error = app_event_write_json(manifest, job);
        if (error && video)
            app_ipcam_Storage_VideoPending(path, 0);
    }
    cJSON_Delete(job);
    if (!error) {
        int wake = open(APP_UPLOAD_WAKE, O_CREAT | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (wake >= 0)
            close(wake);
    }
    return error;
}

int app_event_images(const char *directory, cJSON *event, const char *paths[APP_BURST_IMAGES])
{
    cJSON *batch = cJSON_Duplicate(event, 1);
    cJSON *images = cJSON_AddArrayToObject(batch, "images");
    int error = images ? 0 : ENOMEM;
    for (int index = 0; !error && index < APP_BURST_IMAGES; index++) {
        struct stat info;
        if (stat(paths[index], &info)) {
            error = errno;
            break;
        }
        if (!S_ISREG(info.st_mode) || info.st_size <= 0) {
            error = EINVAL;
            break;
        }
        cJSON *image = cJSON_CreateObject();
        if (!image || !cJSON_AddItemToArray(images, image)) {
            cJSON_Delete(image);
            error = ENOMEM;
            break;
        }
        if (!cJSON_AddStringToObject(image, "path", paths[index]) ||
            !cJSON_AddNumberToObject(image, "sourceSize", (double)info.st_size))
            error = ENOMEM;
    }
    if (!error)
        error = app_event_media(directory, batch, "image", paths[0]);
    cJSON_Delete(batch);
    return error;
}

static pthread_mutex_t bird_mutex = PTHREAD_MUTEX_INITIALIZER;

static int bird_path(const cJSON *event, char path[64])
{
    const char *id = app_event_text(event, "eventId");
    if (strlen(id) != 16 || strspn(id, "0123456789abcdef") != 16)
        return EINVAL;
    snprintf(path, 64, "/run/ipcamera-ai/bird-%s.json", id);
    return 0;
}

static int bird_expired(const cJSON *event)
{
    const cJSON *deadline = cJSON_GetObjectItemCaseSensitive(event, "birdDeadlineMs");
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return !cJSON_IsNumber(deadline) || deadline->valuedouble <=
        (double)((uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

int app_event_bird_report(const cJSON *job, int confirmed)
{
    char path[64];
    int error = bird_path(job, path);
    if (error)
        return error;
    if (bird_expired(job))
        return 0;
    pthread_mutex_lock(&bird_mutex);
    cJSON *state = NULL;
    error = app_event_read_json(path, &state);
    if (error == ENOENT) {
        state = cJSON_CreateObject();
        const cJSON *deadline = cJSON_GetObjectItemCaseSensitive(job, "birdDeadlineMs");
        error = state && cJSON_AddNumberToObject(state, "birdDeadlineMs", deadline->valuedouble) ? 0 : ENOMEM;
    }
    if (!error && confirmed && !cJSON_HasObjectItem(state, "reported") &&
        !cJSON_AddTrueToObject(state, "reported"))
        error = ENOMEM;
    if (!error)
        error = app_event_write_json(path, state);
    cJSON_Delete(state);
    pthread_mutex_unlock(&bird_mutex);
    return error;
}

static int concrete_species(const char *species)
{
    static const char *const generic[] = {"bird", "not_bird", "unknown", "unidentified", "other", "none",
        "null", "n/a", "鸟", "鸟类", "非鸟", "未知", "未知鸟类", "无法识别"};
    size_t length = strlen(species);
    if (!length || length > 128 || species[0] == ' ' || species[length - 1] == ' ')
        return 0;
    int has_name = 0;
    for (size_t index = 0; index < length; index++) {
        unsigned char byte = species[index];
        if (byte < 32 || byte == 127)
            return 0;
        if ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || byte >= 128)
            has_name = 1;
    }
    for (size_t index = 0; index < sizeof(generic) / sizeof(generic[0]); index++)
        if (!strcasecmp(species, generic[index]))
            return 0;
    return has_name;
}

int app_event_bird_result(const cJSON *request)
{
    char path[64];
    const char *verdict = app_event_text(request, "verdict");
    const char *species = app_event_text(request, "species");
    int identified = !strcmp(verdict, "identified");
    if (bird_path(request, path) || app_event_boot_cancelled() ||
        (!identified && strcmp(verdict, "not_bird") && strcmp(verdict, "unknown")) ||
        (identified && !concrete_species(species)) ||
        (!identified && cJSON_HasObjectItem(request, "species")))
        return 1;
    pthread_mutex_lock(&bird_mutex);
    cJSON *state = NULL;
    int error = app_event_read_json(path, &state);
    int result = error == ENOENT ? 1 : error ? 2 : 0;
    if (!result && bird_expired(state))
        result = 1;
    if (!result && cJSON_HasObjectItem(state, "verdict")) {
        result = strcmp(app_event_text(state, "verdict"), verdict) || strcmp(app_event_text(state, "species"), species);
    } else if (!result && (!cJSON_AddStringToObject(state, "verdict", verdict) ||
        (identified && !cJSON_AddStringToObject(state, "species", species)) || app_event_write_json(path, state))) {
        result = 2;
    }
    cJSON_Delete(state);
    pthread_mutex_unlock(&bird_mutex);
    fprintf(stderr, "[bird] event=%s verdict=%s ack=%d\n", app_event_text(request, "eventId"), verdict, result);
    return result;
}

int app_event_bird_status(const cJSON *event)
{
    char path[64];
    if (bird_path(event, path))
        return EINVAL;
    cJSON *state = NULL;
    int error = app_event_read_json(path, &state);
    if (!error || error == ENOENT) {
        const char *verdict = app_event_text(state, "verdict");
        if (BF01_REQUIRE_CLOUD_SPECIES && *verdict && strcmp(verdict, "identified"))
            error = ENODATA;
        else if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(state, "reported")) &&
            (!BF01_REQUIRE_CLOUD_SPECIES || (*verdict && *app_event_text(state, "species"))))
            error = 0;
        else
            error = bird_expired(event) ? ETIMEDOUT : EAGAIN;
    }
    cJSON_Delete(state);
    return error;
}
