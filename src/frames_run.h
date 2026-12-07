/* Frame extraction: public API. Runs FFmpeg as a supervised child process
 * (proc.c) to turn a recorded video into still images. Independent of bird
 * detection; the source video is only ever read. */
#ifndef FRAMES_RUN_H
#define FRAMES_RUN_H

#include "frames.h"
#include "proc.h"

typedef struct {
    char         run_dir[512];  /* final frames directory, or "<...>.part" if not published */
    char         log_path[512]; /* ffmpeg's stderr, inside run_dir */
    long         frames;        /* frame files produced */
    uint64_t     video_bytes;
    uint64_t     elapsed_ms;    /* ffmpeg spawn -> reaped */
    proc_outcome proc;
    int          err;           /* errno of the failing step, 0 if none */
    char         detail[256];
} fr_result;

/* 1. fr_check_input   2. frames directory check (created if make_dir)
 * 3. mkdir "<run_dir>.part" (EEXIST -> next sequence number; a run never
 *    writes into an existing directory)
 * 4. spawn ffmpeg, stdout+stderr -> "<run_dir>.part/ffmpeg.log"
 * 5. wait: past timeout_s send SIGINT, then SIGKILL; *stop is forwarded
 * 6. check the exit status, then count frames (0 -> FR_ERR_NO_FRAMES)
 * 7. rename "<run_dir>.part" -> "<run_dir>". A failed run stays ".part".
 * stop may be NULL. */
fr_status frames_extract(const fr_config *c, const char *video,
                         volatile sig_atomic_t *stop, fr_result *r);

#endif
