/* Frame extraction, pure logic: status codes, configuration, the FFmpeg
 * argument vector, output naming, input checks and frame counting.
 *
 * Nothing here starts a process; frames_run.c combines this with proc.c.
 * Extraction is independent of bird detection: it only turns a recording
 * into still images on disk. */
#ifndef FRAMES_H
#define FRAMES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

typedef enum {
    FR_OK = 0,
    FR_ERR_ARGS,              /* bad interval/size/format */
    FR_ERR_INPUT_MISSING,     /* video path does not exist */
    FR_ERR_INPUT_EMPTY,       /* 0 bytes */
    FR_ERR_INPUT_UNREADABLE,  /* not a regular file, or open(O_RDONLY) fails */
    FR_ERR_NO_UTILITY,        /* ffmpeg not installed / not executable */
    FR_ERR_DIR_CREATE,        /* frames dir missing and cannot be created */
    FR_ERR_DIR_UNWRITABLE,    /* not a dir / no write permission / no space */
    FR_ERR_SPAWN,             /* fork/exec failed for another reason */
    FR_ERR_EXIT,              /* ffmpeg exited non-zero (e.g. invalid data) */
    FR_ERR_SIGNAL,            /* ffmpeg killed by a signal we did not send */
    FR_ERR_TIMEOUT,           /* ffmpeg outlived the watchdog */
    FR_ERR_INTERRUPTED,       /* stop requested (Ctrl-C) */
    FR_ERR_NO_FRAMES,         /* ffmpeg finished but produced 0 frame files */
    FR_ERR_SAVE               /* renaming the finished run directory failed */
} fr_status;

const char *fr_status_str(fr_status s);

typedef enum { FR_FMT_PPM, FR_FMT_JPG } fr_format;
typedef enum { FR_SAMPLE_INTERVAL, FR_SAMPLE_EVERY_N } fr_sample;

typedef struct {
    const char *ffmpeg_bin;   /* default "ffmpeg" */
    const char *dir;          /* default "data/frames" */
    bool        make_dir;     /* default true */
    fr_sample   sample;       /* default FR_SAMPLE_INTERVAL */
    unsigned    interval_ms;  /* default 1000 -> 1 frame per second of video */
    unsigned    every_n;      /* FR_SAMPLE_EVERY_N: keep frames 0, N, 2N, ... */
    unsigned    width;        /* scale to this width (height keeps aspect); 0 = keep; default 640 */
    unsigned    raw_fps;      /* frame rate assumed for raw .h264 input, default 30 */
    fr_format   format;       /* default FR_FMT_PPM */
    unsigned    timeout_s;    /* watchdog, default 300 */
} fr_config;

void fr_config_default(fr_config *c);

/* Extension of frame files for a format: "ppm" or "jpg". */
const char *fr_format_ext(fr_format f);

/* True if the path ends in .h264 or .264 (raw stream without timestamps). */
bool fr_is_raw_h264(const char *video);

/* Builds:
 *   ffmpeg -hide_banner -nostdin -loglevel error -n
 *          [-f h264 -framerate F]  -i file:<video>
 *          -vf fps=1000/<interval_ms>[,scale=W:-2]
 *             (every-n: -vf select=not(mod(n\,N))[,scale=W:-2] -fps_mode passthrough)
 *          -start_number 1  file:<run_dir>/frame_%06d.<ext>
 * Each path is one argv entry (no shell). The "file:" prefix stops FFmpeg from
 * treating names like "http:..." or "concat:..." as protocols; -n means never
 * overwrite. Only numbers from the config go into the filter string.
 * Returns argc, or -1 on bad arguments or if argv/bufs are too small. */
int fr_build_argv(const fr_config *c, const char *video, const char *run_dir,
                  char *argv[], size_t max_args, char *bufs, size_t bufs_len);

/* "cam_20261206T234802_000" from ".../cam_20261206T234802_000.h264".
 * Returns 0, or -1 if empty or it does not fit. */
int fr_video_stem(const char *video, char *out, size_t n);

/* "<dir>/<stem>_<YYYYmmddTHHMMSS>_<seq>": one directory per extraction run.
 * Returns 0, or -1 if it does not fit or seq > 999. */
int fr_run_dir_name(char *buf, size_t n, const char *dir, const char *stem,
                    const struct tm *t, unsigned seq);

/* Checks the video exists, is a regular file, is non-empty, and can be opened
 * read-only (it is closed again; the video is never opened for writing).
 * *bytes = size, *err = errno of the failing step. */
fr_status fr_check_input(const char *video, uint64_t *bytes, int *err);

/* Counts non-empty "frame_<digits>.<ext>" files in dir.
 * Returns the count, or -1 with errno set. */
long fr_count_frames(const char *dir, fr_format f);

#endif
