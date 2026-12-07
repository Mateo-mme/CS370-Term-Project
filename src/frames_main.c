/* crop_frames: extract still frames from recorded videos (Phase 8, slice 1).
 * Runs FFmpeg as a supervised child process; independent of bird detection.
 * Exit status: 0 if every video succeeded, otherwise the fr_status number of
 * the last failure. */
#include "frames_run.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [options] VIDEO [VIDEO...]\n"
            "  --interval-ms=N     one frame per N ms of video (default 1000)\n"
            "  --every-n=N         instead: keep every Nth decoded frame (0, N, 2N, ...)\n"
            "  --width=N           scale frames to N pixels wide, keeping aspect (default 640;\n"
            "                      0 = original size)\n"
            "  --format=ppm|jpg    frame format (default ppm: readable from C without libraries)\n"
            "  --dir=PATH          frames directory (default data/frames; created if missing)\n"
            "  --no-mkdir          fail instead of creating the frames directory\n"
            "  --raw-fps=N         frame rate of raw .h264 input (default 30, as crop_cam)\n"
            "  --timeout-s=N       stop ffmpeg after N s per video (default 300)\n"
            "  --ffmpeg-bin=PATH   extraction utility (default ffmpeg)\n",
            prog);
}

static bool parse_uint_opt(const char *arg, const char *name, unsigned *out, bool *bad)
{
    size_t len = strlen(name);
    if (strncmp(arg, name, len) != 0 || arg[len] != '=')
        return false;
    const char *val = arg + len + 1;
    char *end;
    errno = 0;
    unsigned long v = strtoul(val, &end, 10);
    if (*val == '\0' || *val == '-' || *end != '\0' || errno || v > 0xFFFFFFFFul)
        *bad = true;
    *out = (unsigned)v;
    return true;
}

int main(int argc, char **argv)
{
    fr_config cfg;
    fr_config_default(&cfg);
    int first_video = argc;
    unsigned every_n = 0;
    bool interval_given = false;

    for (int i = 1; i < argc; i++) {
        bool bad = false;
        const char *a = argv[i];
        if (strcmp(a, "--") == 0) {
            first_video = i + 1;
            break;
        }
        if (strncmp(a, "--", 2) != 0) {
            first_video = i;
            break;
        }
        if (strcmp(a, "--format=ppm") == 0)
            cfg.format = FR_FMT_PPM;
        else if (strcmp(a, "--format=jpg") == 0)
            cfg.format = FR_FMT_JPG;
        else if (strcmp(a, "--no-mkdir") == 0)
            cfg.make_dir = false;
        else if (strncmp(a, "--dir=", 6) == 0)
            cfg.dir = a + 6;
        else if (strncmp(a, "--ffmpeg-bin=", 13) == 0)
            cfg.ffmpeg_bin = a + 13;
        else if (parse_uint_opt(a, "--interval-ms", &cfg.interval_ms, &bad)) {
            interval_given = true;
        } else if (parse_uint_opt(a, "--every-n", &every_n, &bad) ||
                   parse_uint_opt(a, "--width", &cfg.width, &bad) ||
                   parse_uint_opt(a, "--raw-fps", &cfg.raw_fps, &bad) ||
                   parse_uint_opt(a, "--timeout-s", &cfg.timeout_s, &bad)) {
        } else {
            usage(argv[0]);
            return FR_ERR_ARGS;
        }
        if (bad) {
            fprintf(stderr, "crop_frames: invalid number in %s\n", a);
            return FR_ERR_ARGS;
        }
    }
    if (first_video >= argc) {
        usage(argv[0]);
        return FR_ERR_ARGS;
    }
    if (every_n && interval_given) {
        fprintf(stderr, "crop_frames: use either --interval-ms or --every-n, not both\n");
        return FR_ERR_ARGS;
    }
    if (every_n) {
        cfg.sample = FR_SAMPLE_EVERY_N;
        cfg.every_n = every_n;
    }
    if ((cfg.sample == FR_SAMPLE_INTERVAL && (cfg.interval_ms == 0 || cfg.interval_ms > 3600000)) ||
        cfg.raw_fps == 0 || cfg.timeout_s == 0 || (cfg.width != 0 && cfg.width < 16) ||
        cfg.width > 8192 || !*cfg.dir) {
        fprintf(stderr, "crop_frames: --interval-ms 1..3600000, --width 0 or 16..8192, "
                        "--raw-fps and --timeout-s > 0\n");
        return FR_ERR_ARGS;
    }

    struct sigaction sa = {.sa_handler = on_signal};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    unsigned ok = 0, failed = 0;
    long total = 0;
    fr_status last_fail = FR_OK;
    for (int i = first_video; i < argc && !stop_requested; i++) {
        fr_result r;
        fr_status s = frames_extract(&cfg, argv[i], &stop_requested, &r);
        if (s == FR_OK) {
            printf("crop_frames: %s: %ld frame(s) -> %s (elapsed %llu ms)\n", argv[i], r.frames,
                   r.run_dir, (unsigned long long)r.elapsed_ms);
            ok++;
            total += r.frames;
        } else {
            fprintf(stderr, "crop_frames: %s: %s: %s\n", argv[i], fr_status_str(s), r.detail);
            if (r.run_dir[0])
                fprintf(stderr, "crop_frames:   kept for inspection: %s\n", r.run_dir);
            failed++;
            last_fail = s;
        }
        fflush(stdout);
    }
    int count = argc - first_video;
    if (count > 1)
        printf("crop_frames: %u ok, %u failed, %ld frame(s) total%s\n", ok, failed, total,
               stop_requested ? " (stopped early)" : "");
    if (stop_requested && last_fail == FR_OK && (int)(ok + failed) < count)
        last_fail = FR_ERR_INTERRUPTED;
    return last_fail;
}
