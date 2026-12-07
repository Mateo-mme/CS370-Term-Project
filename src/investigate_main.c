/* crop_investigate: one investigation (integration slice 1).
 *   1. record a short clip            (cam_record, camera_run.c)
 *   2. extract frames from it         (frames_extract, frames_run.c)
 *   3. Sauvola features of each frame (fx_load_ppm + fx_compute, imgfeat.c)
 *   4. provisional bird rule          (cls_sauvola_rule, classify.c)
 * Started by crop_guard --investigate as a child process; can also be run by
 * hand. Prints "result.<key>=<value>" lines on stdout (parsed by
 * investigator.c) and progress on stderr.
 * Exit: 0 ok, 1 args, 2 camera, 3 frames, 4 features, 5 interrupted. */
#include "camera_run.h"
#include "classify.h"
#include "frames_run.h"
#include "imgfeat.h"

#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_FRAMES 64

enum { EXIT_ARGS = 1, EXIT_CAMERA, EXIT_FRAMES, EXIT_FEATURES, EXIT_INTERRUPTED };

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [options]\n"
            "  --clip-s=N        clip length in seconds (1-60, default 3)\n"
            "  --interval-ms=N   one frame per N ms of video (default 500)\n"
            "  --video-dir=DIR   recordings (default data/video)\n"
            "  --frames-dir=DIR  extracted frames (default data/frames)\n"
            "  --vid-bin=PATH    recorder (default rpicam-vid)\n"
            "  --ffmpeg-bin=PATH frame extractor (default ffmpeg)\n"
            "  --frames=keep|delete  after a successful classification, keep the\n"
            "                    extracted frames (default) or delete them (the\n"
            "                    video is always kept; frames can be re-extracted)\n",
            prog);
}

static bool parse_uint(const char *arg, const char *name, unsigned long max, unsigned long *out,
                       bool *bad)
{
    size_t len = strlen(name);
    if (strncmp(arg, name, len) != 0 || arg[len] != '=')
        return false;
    const char *v = arg + len + 1;
    char *end;
    errno = 0;
    *out = strtoul(v, &end, 10);
    if (!*v || *v == '-' || *end || errno || *out == 0 || *out > max)
        *bad = true;
    return true;
}

static double ms_since(const struct timespec *t0)
{
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (double)(t1.tv_sec - t0->tv_sec) * 1e3 + (double)(t1.tv_nsec - t0->tv_nsec) / 1e6;
}

/* Prints the result keys and returns code. */
static int finish(int code, const char *status, const cls_result *c, const char *rule,
                  const char *video, const char *frames_dir)
{
    printf("result.status=%s\n", status);
    if (c) {
        printf("result.verdict=%s\nresult.rule=%s\nresult.n_frames=%zu\nresult.n_fg=%zu\n"
               "result.mean_fg=%.6f\nresult.max_fg=%.6f\n",
               cls_verdict_str(c->verdict), rule, c->n, c->n_fg, c->mean_fg, c->max_fg);
    }
    if (video && *video)
        printf("result.video=%s\n", video);
    if (frames_dir && *frames_dir)
        printf("result.frames_dir=%s\n", frames_dir);
    fflush(stdout);
    return code;
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Collects up to MAX_FRAMES "<dir>/frame_*.ppm" paths, sorted. Returns the count. */
static size_t list_frames(const char *dir, char *paths[MAX_FRAMES])
{
    DIR *d = opendir(dir);
    if (!d)
        return 0;
    size_t n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < MAX_FRAMES) {
        size_t len = strlen(e->d_name);
        if (strncmp(e->d_name, "frame_", 6) != 0 || len < 5 ||
            strcmp(e->d_name + len - 4, ".ppm") != 0)
            continue;
        size_t need = strlen(dir) + 1 + len + 1;
        if (!(paths[n] = malloc(need)))
            break;
        snprintf(paths[n], need, "%s/%s", dir, e->d_name);
        n++;
    }
    closedir(d);
    qsort(paths, n, sizeof paths[0], cmp_str);
    return n;
}

int main(int argc, char **argv)
{
    unsigned long clip_s = 3, interval_ms = 500;
    const char *video_dir = "data/video", *frames_dir = "data/frames";
    const char *vid_bin = NULL, *ffmpeg_bin = NULL;
    bool delete_frames = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        bool bad = false;
        if (parse_uint(a, "--clip-s", 60, &clip_s, &bad) ||
            parse_uint(a, "--interval-ms", 60000, &interval_ms, &bad)) {
            if (bad) {
                fprintf(stderr, "crop_investigate: invalid value in %s\n", a);
                return finish(EXIT_ARGS, "args_error", NULL, NULL, NULL, NULL);
            }
        } else if (strncmp(a, "--video-dir=", 12) == 0 && a[12]) {
            video_dir = a + 12;
        } else if (strncmp(a, "--frames-dir=", 13) == 0 && a[13]) {
            frames_dir = a + 13;
        } else if (strncmp(a, "--vid-bin=", 10) == 0 && a[10]) {
            vid_bin = a + 10;
        } else if (strncmp(a, "--ffmpeg-bin=", 13) == 0 && a[13]) {
            ffmpeg_bin = a + 13;
        } else if (strcmp(a, "--frames=keep") == 0) {
            delete_frames = false;
        } else if (strcmp(a, "--frames=delete") == 0) {
            delete_frames = true;
        } else {
            usage(argv[0]);
            return finish(EXIT_ARGS, "args_error", NULL, NULL, NULL, NULL);
        }
    }

    /* No SA_RESTART: SIGINT/SIGTERM (from crop_guard's watchdog or shutdown)
     * stop the recording or extraction through their stop flag. */
    struct sigaction sa = {.sa_handler = on_signal};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    /* 1. Record. */
    cam_config cc;
    cam_config_default(&cc);
    cc.dir = video_dir;
    cc.make_dir = true;
    if (vid_bin)
        cc.vid_bin = vid_bin;
    cam_result cr;
    fprintf(stderr, "crop_investigate: recording %lu s into %s\n", clip_s, video_dir);
    cam_status cs = cam_record(&cc, (unsigned)clip_s * 1000u, &stop_requested, &cr);
    fprintf(stderr, "crop_investigate: record: %s (%s) after %.0f ms\n", cam_status_str(cs),
            cr.detail, ms_since(&t0));
    if (cs == CAM_ERR_INTERRUPTED || stop_requested)
        return finish(EXIT_INTERRUPTED, "interrupted", NULL, NULL, cr.path, NULL);
    if (cs != CAM_OK)
        return finish(EXIT_CAMERA, "camera_error", NULL, NULL, NULL, NULL);
    fprintf(stderr, "crop_investigate: saved %s bytes=%llu\n", cr.path,
            (unsigned long long)cr.bytes);

    /* 2. Frames. */
    fr_config fc;
    fr_config_default(&fc);
    fc.dir = frames_dir;
    fc.interval_ms = (unsigned)interval_ms;
    fc.timeout_s = 120;
    if (ffmpeg_bin)
        fc.ffmpeg_bin = ffmpeg_bin;
    fr_result fr;
    fr_status fs = frames_extract(&fc, cr.path, &stop_requested, &fr);
    fprintf(stderr, "crop_investigate: frames: %s, %ld frame(s) in %s (%s) after %.0f ms\n",
            fr_status_str(fs), fr.frames, fr.run_dir, fr.detail, ms_since(&t0));
    if (fs == FR_ERR_INTERRUPTED || stop_requested)
        return finish(EXIT_INTERRUPTED, "interrupted", NULL, NULL, cr.path, fr.run_dir);
    if (fs != FR_OK)
        return finish(EXIT_FRAMES, "frames_error", NULL, NULL, cr.path, fr.run_dir);

    /* 3. Features (Sauvola) of each frame. */
    char *paths[MAX_FRAMES];
    size_t n = list_frames(fr.run_dir, paths);
    double fg[MAX_FRAMES];
    size_t ok = 0;
    fx_params fp;
    fx_params_default(&fp);
    fp.mask = FX_MASK_SAUVOLA;
    for (size_t i = 0; i < n && !stop_requested; i++) {
        fx_image img;
        fx_features f;
        int err;
        fx_status s = fx_load_ppm(paths[i], &img, &err);
        if (s == FX_OK)
            s = fx_compute(&img, NULL, &fp, &f);
        fx_image_free(&img);
        if (s == FX_OK) {
            fg[ok++] = f.fg_frac;
            fprintf(stderr, "crop_investigate:   %s fg_frac=%.4f regions=%u\n", paths[i],
                    f.fg_frac, f.n_regions);
        } else {
            fprintf(stderr, "crop_investigate:   %s: %s\n", paths[i], fx_status_str(s));
        }
    }
    /* Frames are only deleted once they have been classified; after an error
     * they stay for diagnosis. Only the frame_*.ppm files listed above. */
    bool deleting = delete_frames && !stop_requested && ok > 0;
    size_t deleted = 0;
    for (size_t i = 0; i < n; i++) {
        if (deleting && unlink(paths[i]) == 0)
            deleted++;
        free(paths[i]);
    }
    bool dir_removed = false;
    if (deleting) {
        dir_removed = deleted == n && rmdir(fr.run_dir) == 0;
        fprintf(stderr, "crop_investigate: frames_deleted=%zu of %zu, dir %s\n", deleted, n,
                dir_removed ? "removed" : "kept");
    }
    if (stop_requested)
        return finish(EXIT_INTERRUPTED, "interrupted", NULL, NULL, cr.path, fr.run_dir);
    if (ok == 0)
        return finish(EXIT_FEATURES, "features_error", NULL, NULL, cr.path, fr.run_dir);

    /* 4. Provisional rule. */
    cls_params cp;
    cls_params_default(&cp);
    cls_result c;
    cls_sauvola_rule(fg, ok, &cp, &c);
    char rule[64];
    cls_rule_name(rule, sizeof rule, &cp);
    fprintf(stderr, "crop_investigate: verdict %s (%zu of %zu frames fg >= %g) after %.0f ms\n",
            cls_verdict_str(c.verdict), c.n_fg, c.n, cp.fg_min, ms_since(&t0));
    return finish(0, "ok", &c, rule, cr.path, dir_removed ? NULL : fr.run_dir);
}
