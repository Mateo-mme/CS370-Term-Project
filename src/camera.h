/* Camera capture, pure logic: status codes, configuration, the rpicam-vid
 * argument vector, recording filenames, parsing of "--list-cameras" output,
 * output-directory checks, and output-file validation.
 *
 * Nothing here starts a process; camera_run.c combines this with proc.c.
 * The component is standalone: it does not touch GPIO, the PIR, the HC-SR04
 * or the event pipeline. */
#ifndef CAMERA_H
#define CAMERA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

typedef enum {
    CAM_OK = 0,
    CAM_ERR_ARGS,           /* bad config or duration */
    CAM_ERR_NO_UTILITY,     /* rpicam-* not found / not executable (exec ENOENT/EACCES) */
    CAM_ERR_NO_CAMERA,      /* utility ran but reported no camera / index absent */
    CAM_ERR_PROBE,          /* list-cameras failed, timed out, or output unrecognised */
    CAM_ERR_DIR_MISSING,    /* recordings directory does not exist */
    CAM_ERR_DIR_UNWRITABLE, /* not a directory, or no write permission */
    CAM_ERR_NO_SPACE,       /* free space below the estimated recording size */
    CAM_ERR_CREATE,         /* the output (or its log) could not be created */
    CAM_ERR_SPAWN,          /* fork() or exec failed for another reason */
    CAM_ERR_EXIT,           /* child exited with a non-zero status */
    CAM_ERR_SIGNAL,         /* child killed by a signal we did not send */
    CAM_ERR_TIMEOUT,        /* child outlived the watchdog; SIGINT/SIGKILL sent */
    CAM_ERR_INTERRUPTED,    /* stop requested (Ctrl-C); child stopped, partial file kept */
    CAM_ERR_EMPTY,          /* output missing or 0 bytes */
    CAM_ERR_INVALID,        /* not H.264 / MP4 data, or ffprobe found no frames */
    CAM_ERR_SAVE            /* fsync/rename of the finished file failed */
} cam_status;

const char *cam_status_str(cam_status s);

typedef enum { CAM_FMT_H264, CAM_FMT_MP4 } cam_format;

typedef struct {
    const char *vid_bin;         /* default "rpicam-vid" */
    const char *probe_bin;       /* default "rpicam-hello" */
    int         camera;          /* camera index, default 0 */
    unsigned    width, height, fps;  /* default 1296x972 @ 30 */
    unsigned    bitrate_bps;     /* default 4 000 000 */
    cam_format  format;          /* default CAM_FMT_H264 */
    const char *dir;             /* default "data/video" */
    bool        make_dir;        /* create dir (and parents) if missing */
    unsigned    start_slack_ms;  /* watchdog slack beyond the duration, default 10 000 */
    unsigned    stop_grace_ms;   /* SIGINT -> SIGKILL grace, default 3 000 */
} cam_config;

#define CAM_MAX_DURATION_MS 3600000u /* one hour */

void cam_config_default(cam_config *c);

/* Fill argv (NULL-terminated; strings are copied into bufs) with the
 * rpicam-vid command line. Returns argc, or -1 on bad arguments or if argv or
 * bufs is too small. */
int cam_build_record_argv(const cam_config *c, unsigned duration_ms, const char *out_path,
                          char *argv[], size_t max_args, char *bufs, size_t bufs_len);

/* "<dir>/cam_YYYYmmddTHHMMSS_<seq>.h264|.mp4". Returns 0, or -1 if it does not fit. */
int cam_make_filename(char *buf, size_t n, const char *dir, const struct tm *t,
                      unsigned seq, cam_format f);

/* Parse "rpicam-hello --list-cameras" output. Returns 1 if the camera index is
 * listed, 0 if the utility reported no cameras or the index is absent, and -1
 * if the text is not recognisable list-cameras output. */
int cam_parse_list_cameras(const char *text, int camera);

/* Checks that dir exists (creating it and its parents if make_dir), is a
 * directory, is writable, and has at least need_bytes free. On failure *err
 * holds the errno of the failing step. */
cam_status cam_check_dir(const char *dir, bool make_dir, uint64_t need_bytes, int *err);

/* Checks that path exists, is non-empty, and starts like the expected format:
 * an H.264 Annex-B start code (00 00 00 01 or 00 00 01), or an MP4 'ftyp' box
 * at offset 4. This is a cheap sanity check, not a decode: use
 * cam_verify_ffprobe for that. *bytes = file size. */
cam_status cam_validate_file(const char *path, cam_format f, uint64_t *bytes, int *err);

#endif
