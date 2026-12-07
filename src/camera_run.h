/* Camera capture: public API. Runs the Raspberry Pi OS camera utilities
 * (rpicam-hello, rpicam-vid; libcamera's own API is C++ only) as supervised
 * child processes via proc.c. Standalone: no GPIO, PIR, HC-SR04 or pipeline. */
#ifndef CAMERA_RUN_H
#define CAMERA_RUN_H

#include "camera.h"
#include "proc.h"

typedef struct {
    char         path[512];     /* final video path, or the .part file if not saved */
    char         log_path[512]; /* the child's captured stdout/stderr */
    uint64_t     bytes;
    uint64_t     elapsed_ms;    /* spawn -> reaped */
    proc_outcome proc;
    int          err;           /* errno of the failing step, 0 if none */
    char         detail[256];   /* human-readable reason or camera description */
} cam_result;

/* Runs "<probe_bin> --list-cameras" (15 s timeout) and requires the configured
 * camera index in its output. The executable merely existing is NOT success:
 * the utility must actually enumerate the camera through libcamera. */
cam_status cam_check_available(const cam_config *c, cam_result *r);

/* Records duration_ms of video:
 *   1. checks the directory (exists/creatable, writable, enough space);
 *   2. picks a unique name and creates "<name>.part" with O_CREAT|O_EXCL;
 *   3. spawns "rpicam-vid -t <duration_ms> ... -o <name>.part", output to "<name>.log";
 *   4. waits; past duration + start_slack it sends SIGINT, then SIGKILL;
 *   5. checks the exit status and validates the file;
 *   6. fsyncs it, renames .part -> final, and fsyncs the directory.
 * If *stop becomes non-zero, the child is stopped and CAM_ERR_INTERRUPTED is
 * returned with the partial file kept as .part. stop may be NULL. */
cam_status cam_record(const cam_config *c, unsigned duration_ms,
                      volatile sig_atomic_t *stop, cam_result *r);

/* Deeper validation if ffprobe (FFmpeg) is installed: decodes the file with
 *   ffprobe -v error -count_frames -select_streams v:0
 *           -show_entries stream=nb_read_frames -of csv=p=0 <path>
 * and stores the decoded frame count in *frames. Returns CAM_ERR_NO_UTILITY if
 * ffprobe is missing, CAM_ERR_INVALID if it reports an error or 0 frames. */
cam_status cam_verify_ffprobe(const char *path, uint64_t *frames, cam_result *r);

#endif
