/* SDK playback worker for a single USB MPEG-TS or MP4 video. */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cstvout.h>
#include <cnc_media.h>

#include "play-usb-ts-end.h"
#include "play-usb-ts-output.h"
#include "usb-media-formats.h"

#define CNC_GFX_ON _IOW('F', 0x21, uint32_t)
#define WIDTH 1920u
#define HEIGHT 1080u
#define MEDIA_ROOT "/mnt/dsm232-media/"
static CNC_Media_Playparams_t params;

static volatile sig_atomic_t interrupted;
static int heartbeat_fd = -1;
static pthread_mutex_t hpd_lock = PTHREAD_MUTEX_INITIALIZER;
static CSTVOUT_HDMI_HPD_NOTIFYEVENT hpd_event;
static enum pcm48_capability sink_pcm48;
static pthread_mutex_t playback_lock = PTHREAD_MUTEX_INITIALIZER;
enum playback_result { PLAYING, END_OF_STREAM, PLAYBACK_ERROR };
static enum playback_result playback_result;

static void stop(int signal_number)
{
    (void)signal_number;
    interrupted = 1;
}

static void heartbeat(void)
{
    const char alive = '.';
    if (heartbeat_fd >= 0)
        write(heartbeat_fd, &alive, sizeof(alive));
}

static int wait_ms(unsigned int milliseconds)
{
    struct timespec remaining = { milliseconds / 1000,
                                  (milliseconds % 1000) * 1000000L };
    heartbeat();
    while (!interrupted) {
        if (!nanosleep(&remaining, &remaining))
            return 0;
        if (errno != EINTR)
            return -1;
    }
    return -1;
}

static int sdk_result(const char *operation, CSAPI_RESULT result)
{
    printf("%s=%d\n", operation, (int)result);
    return result == CSAPI_SUCCEED ? 0 : -1;
}

static void sink_changed(CSTVOUT_HDMI_HPD_NOTIFYEVENT *event)
{
    if (!event)
        return;
    enum pcm48_capability capability = PCM48_UNKNOWN;
    if (*event == CSTVOUT_HDMI_PLUG_IN) {
        unsigned int length = 0;
        const uint8_t *edid = CSTVOUT_GetHDMIEdidRawData(&length);
        capability = edid_pcm48_stereo(edid, length);
    }
    pthread_mutex_lock(&hpd_lock);
    hpd_event = *event;
    sink_pcm48 = capability;
    pthread_mutex_unlock(&hpd_lock);
    if (*event == CSTVOUT_HDMI_PLUG_IN && heartbeat_fd >= 0)
        write(heartbeat_fd, "H", 1);
    printf("sink_hpd_event=%u pcm48_stereo=%s\n", (unsigned int)*event,
           capability == PCM48_STEREO ? "yes" : capability == PCM48_ABSENT ? "no" : "unknown");
}

static int wait_for_sink(void)
{
    unsigned int elapsed = 0;

    while (!interrupted) {
        unsigned int edid_len = 0;
        const unsigned char *edid = CSTVOUT_GetHDMIEdidRawData(&edid_len);
        CSTVOUT_HDMI_HPD_NOTIFYEVENT event;

        pthread_mutex_lock(&hpd_lock);
        event = hpd_event;
        pthread_mutex_unlock(&hpd_lock);
        if (event == CSTVOUT_HDMI_PLUG_IN && edid && edid_len >= 128 &&
            edid_len % 128 == 0) {
            printf("sink_hpd=plugged edid_bytes=%u wait=%us\n", edid_len, elapsed);
            return 0;
        }
        if (elapsed >= 4) {
            fprintf(stderr, "No HDMI display yet, starting local playback with hotplug active\n");
            return 0;
        }
        ++elapsed;
        if (wait_ms(1000))
            break;
    }
    return -1;
}

static int hide_graphics(void)
{
    struct fb_fix_screeninfo fix;
    int fd = open("/dev/fb0", O_RDWR);
    int result = -1;

    if (fd < 0 || ioctl(fd, FBIOGET_FSCREENINFO, &fix)) {
        perror("/dev/fb0 identity");
    } else if (strncmp(fix.id, "cncfb", sizeof(fix.id))) {
        fprintf(stderr, "Expected the CNC framebuffer\n");
    } else if (ioctl(fd, CNC_GFX_ON, 0ul)) {
        perror("disable CNC graphics plane");
    } else {
        printf("graphics_plane_disabled\n");
        result = 0;
    }
    if (fd >= 0)
        close(fd);
    return result;
}


static int media_result(const char *operation, Result_Type_e result)
{
    printf("%s=%d\n", operation, (int)result);
    return result == RESULT_OK ? 0 : -1;
}

static void on_media_event(CNC_VOID *handle, S_cncMediaCtlEventInfo_t *event)
{
    (void)handle;
    if (!event)
        return;
    pthread_mutex_lock(&playback_lock);
    if (event->e_eventType == E_CNC_MEDIACTL_EVENT_TYPE_ERROR_NOTIFICATION) {
        playback_result = PLAYBACK_ERROR;
    } else if (playback_result == PLAYING &&
               event->e_eventType == E_CNC_MEDIACTL_EVENT_TYPE_STATUS_NOTIFICATION &&
               (event->u_eventData.s_mediaCtlInfo.e_flag & E_CNC_MEDIACTL_PLAYBACK_STATUS) &&
               event->u_eventData.s_mediaCtlInfo.s_playbackStatus.e_playbackStatus ==
                   E_CNC_PLAYBACK_STATUS_END_OF_STREAM) {
        playback_result = END_OF_STREAM;
    }
    pthread_mutex_unlock(&playback_lock);
}

static uint64_t monotonic_ms(void)
{
    struct timespec clock;
    clock_gettime(CLOCK_MONOTONIC, &clock);
    return (uint64_t)clock.tv_sec * 1000 + clock.tv_nsec / 1000000;
}

struct output_tuning {
    bool geometry_reported;
    bool audio_checked;
    bool audio_enabled;
    bool audio_reported;
};

static void tune_active_output(CSTVOUT_HANDLE tvout, struct output_tuning *output)
{
    static CNC_Media_MediaInfo_t info;

    if (!output->audio_checked) {
        enum pcm48_capability capability;
        pthread_mutex_lock(&hpd_lock);
        capability = sink_pcm48;
        pthread_mutex_unlock(&hpd_lock);
        if (capability == PCM48_STEREO) {
            output->audio_checked = true;
            output->audio_enabled = !sdk_result("CSTVOUT_HDMI_Audio_Ena(on)",
                                                CSTVOUT_HDMI_Audio_Ena(tvout, HDMI_AUDIO_ENABLE));
        } else if (capability == PCM48_ABSENT) {
            output->audio_checked = true;
            fprintf(stderr, "HDMI sink did not advertise stereo 48 kHz LPCM\n");
        }
    }

    if (output->geometry_reported && output->audio_reported)
        return;
    if (CNC_Media_GetMediaInfo(&info) != RESULT_OK)
        return;

    if (!output->geometry_reported && info.vid_width > 0 && info.vid_height > 0) {
        output->geometry_reported = true;
        printf("active_video=%dx%d sar=%d:%d\n", info.vid_width, info.vid_height,
               info.s_sampleAspectRatio.s32_num, info.s_sampleAspectRatio.s32_den);
        CSTVOUT_MODE mode;
        if (media_is_16_9(info.vid_width, info.vid_height,
                          info.s_sampleAspectRatio.s32_num, info.s_sampleAspectRatio.s32_den) &&
            CSTVOUT_GetMode(tvout, &mode) == CSAPI_SUCCEED && mode == TVOUT_MODE_1080P60) {
            const CNC_Video_Window_t crop = {0, 0, 0, 0};
            CNC_Video_Window_t viewport = {0, 0, WIDTH, HEIGHT};

            media_result("CNC_AV_SetOutputPosition(1920x1080)",
                         CNC_AV_SetOutputPosition(CNC_AV_DEV0, &crop, &viewport));
        }
    }
    if (!output->audio_reported && info.aud_track_num > 0 && info.aud_sample_rate > 0) {
        output->audio_reported = true;
        printf("active_audio=%dHz channels=%d mute=%d\n", info.aud_sample_rate,
               info.aud_channels, (int)CNC_AV_GetMuteStatus(CNC_AV_DEV0));
    }
}

static int watch_media(CSTVOUT_HANDLE tvout, struct output_tuning *output)
{
    struct media_progress progress = { .moved_at = monotonic_ms() };
    bool paused = false;

    while (!interrupted) {
        enum playback_result result;

        pthread_mutex_lock(&playback_lock);
        result = playback_result;
        pthread_mutex_unlock(&playback_lock);
        if (result == END_OF_STREAM) {
            printf("USB media playback reached end of stream\n");
            return 0;
        }

        CNC_Media_Player_Speed_e speed = PLAYER_SPEED_NORMAL;
        CNC_Media_Player_Status_e status = CNC_Media_GetPlayerStatus(&speed);
        if (result == PLAYBACK_ERROR || status == PLAYER_STATUS_ERROR) {
            fprintf(stderr, "SDK reported a playback error\n");
            return -1;
        }

        /* Keep all SDK calls on this thread. The supervisor owns this
         * volatile marker, including while the SDK opens a new file. */
        bool want_pause = access("/run/media.pause", F_OK) == 0;
        if (want_pause && !paused && status == PLAYER_STATUS_PLAY) {
            if (!media_result("CNC_Media_Pause", CNC_Media_Pause()))
                paused = true;
        } else if (!want_pause && paused) {
            if (!media_result("CNC_Media_Resume", CNC_Media_Resume()))
                paused = false;
        }
        if (paused) {
            progress.moved_at = monotonic_ms();
            progress.near_end = false;
            if (wait_ms(100))
                break;
            continue;
        }
        uint32_t current = CNC_Media_GetPlayCurMs();
        if (status == PLAYER_STATUS_PLAY && current > 0)
            tune_active_output(tvout, output);
        uint32_t duration = CNC_Media_GetPlayDurationMs();
        enum media_outcome outcome = media_progress_sample(
            &progress, monotonic_ms(), current, duration,
            status == PLAYER_STATUS_PLAY || status == PLAYER_STATUS_STOP);
        if (outcome == MEDIA_NEAR_END) {
            printf("USB media playback finished near its known end (%u/%u ms)\n",
                   current, duration);
            return 0;
        }
        if (outcome == MEDIA_STALLED) {
            fprintf(stderr, "USB media playback stalled at %u/%u ms\n", current, duration);
            return -1;
        }
        if (wait_ms(250))
            break;
    }
    return -1;
}

static int play_clip(CSTVOUT_HANDLE tvout, const char *input, struct output_tuning *tuning)
{
    int status = -1;
    bool started = false;

    heartbeat();
    if (media_result("CNC_Media_Open", CNC_Media_Open(CNC_AV_DEV0)))
        return -1;

    pthread_mutex_lock(&playback_lock);
    playback_result = PLAYING;
    pthread_mutex_unlock(&playback_lock);
    CNC_Media_RegisterEventCallBack(on_media_event);
    memset(&params, 0, sizeof(params));
    memcpy(params.filename, input, strlen(input) + 1);
    params.namesize = strlen(input);
    params.avdev = CNC_AV_DEV0;
    params.source_type = E_CNC_STREAM_SOURCE_TYPE_FILE;
    params.e_videoWindosFitType = E_VEDIO_WINDOW_FIT_TYPE_FULL_WINDOW;
    params.s32_videoWindowsSizeWidth = WIDTH;
    params.s32_videoWindowsSizeHigh = HEIGHT;

    tuning->geometry_reported = false;
    tuning->audio_reported = false;
    heartbeat();
    /* The SDK probes local FILE content for MPEG-TS or MOV/MP4. */
    if (!media_result("CNC_Media_Start", CNC_Media_Start(CNC_MEDIA_SOURCE_UNKNOWN, &params))) {
        started = true;
        status = watch_media(tvout, tuning);
    }

    heartbeat();
    CNC_Media_UnregisterEventCallBack();
    if (started && media_result("CNC_Media_Stop", CNC_Media_Stop(CNC_BOOL_FALSE)))
        status = -1;
    if (media_result("CNC_Media_Close", CNC_Media_Close()))
        status = -1;
    return status;
}

int main(int argc, char **argv)
{
    struct sigaction act;
    CSTVOUT_HANDLE tvout = NULL;
    CSTVOUT_MODE mode;
    struct stat info;
    const char *input;
    struct output_tuning tuning = {false, false, false, false};
    int code = 1, notify = 0, tvout_enabled = 0, av = 0;

    bool idle = argc == 3 && !strcmp(argv[1], "--idle");
    if (argc != 3 || (!idle && (strncmp(argv[1], MEDIA_ROOT, sizeof(MEDIA_ROOT) - 1) ||
        !usb_media_supported(argv[1])))) {
        fprintf(stderr, "Usage: %s %sFILE.ts|FILE.mp4 HEARTBEAT_FD\n", argv[0], MEDIA_ROOT);
        return 2;
    }
    char *end;
    errno = 0;
    long descriptor = strtol(argv[2], &end, 10);
    if (errno || *end || descriptor <= STDERR_FILENO || descriptor > INT32_MAX ||
        fcntl((int)descriptor, F_SETFD, FD_CLOEXEC)) {
        fprintf(stderr, "Playback is missing its supervisor channel\n");
        return 2;
    }
    heartbeat_fd = (int)descriptor;
    input = argv[1];
    if (!idle && (strlen(input) >= sizeof(params.filename) || lstat(input, &info) ||
        !S_ISREG(info.st_mode) || info.st_size == 0)) {
        fprintf(stderr, "USB media file is unavailable\n");
        return 2;
    }
    if (access("/dev/cnc_hdmi", F_OK) == 0) {
        fprintf(stderr, "HDMI transmitter is owned by the kernel\n");
        return 2;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    memset(&act, 0, sizeof(act));
    sigemptyset(&act.sa_mask);
    act.sa_handler = stop;
    if (sigaction(SIGINT, &act, NULL) || sigaction(SIGTERM, &act, NULL)) {
        perror("sigaction");
        return 1;
    }
    heartbeat();
    if (media_result("CNC_AV_Init", CNC_AV_Init(CNC_BOOL_FALSE)))
        goto cleanup;
    av = 1;
    tvout = CSTVOUT_Open(TVOUT_CHANNEL0);
    if (!tvout) {
        fprintf(stderr, "CSTVOUT_Open failed\n");
        goto cleanup;
    }
    if (sdk_result("CSTVOUT_HDMIPLUG_SetNotify(on)",
                   CSTVOUT_HDMIPLUG_SetNotify(tvout, sink_changed, CSTVOUT_HDMI_HPD_ON)))
        goto cleanup;
    notify = 1;
    if (sdk_result("CSTVOUT_SetMode(1080p60)", CSTVOUT_SetMode(tvout, TVOUT_MODE_1080P60)) ||
        sdk_result("CSTVOUT_GetMode", CSTVOUT_GetMode(tvout, &mode)))
        goto cleanup;
    printf("requested=1080p60 reported_mode=%d\n", (int)mode);
    if (mode != TVOUT_MODE_1080P60) {
        fprintf(stderr, "SDK did not report 1080p60\n");
        goto cleanup;
    }
    tvout_enabled = 1;
    if (sdk_result("CSTVOUT_Enable", CSTVOUT_Enable(tvout)))
        goto cleanup;
    if (wait_for_sink()) {
        code = 3;
        goto cleanup;
    }

    if (hide_graphics())
        goto cleanup;
    /* The parent can now put an overlay on the initialized HDMI output. */
    write(heartbeat_fd, "R", 1);
    if (idle) {
        while (!wait_ms(250))
            ;
        code = 0;
        goto cleanup;
    }
    if (media_result("CNC_Media_Init", CNC_Media_Init()))
        goto cleanup;

    while (!interrupted) {
        if (play_clip(tvout, input, &tuning))
            break;
        printf("Replaying selected track with the HDMI transmitter active\n");
        if (wait_ms(250))
            break;
    }
    if (interrupted)
        code = 0;
cleanup:
    if (notify && sdk_result("CSTVOUT_HDMIPLUG_SetNotify(off)",
                             CSTVOUT_HDMIPLUG_SetNotify(tvout, sink_changed, CSTVOUT_HDMI_HPD_OFF)))
        code = 1;
    if (tuning.audio_enabled)
        sdk_result("CSTVOUT_HDMI_Audio_Ena(off)", CSTVOUT_HDMI_Audio_Ena(tvout, HDMI_AUDIO_DISABLE));
    if (tvout_enabled && sdk_result("CSTVOUT_Disable", CSTVOUT_Disable(tvout)))
        code = 1;
    if (tvout && sdk_result("CSTVOUT_Close", CSTVOUT_Close(tvout)))
        code = 1;
    if (av && media_result("CNC_AV_CloseHandles", CNC_AV_CloseHandles()))
        code = 1;
    if (heartbeat_fd >= 0)
        close(heartbeat_fd);
    return code;
}
