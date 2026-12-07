/* crop_cam: standalone camera-capture tool (Phase 7). Checks that the camera
 * is available and records videos with rpicam-vid as a supervised child
 * process. Independent of crop_guard, the GPIO sensors and bird detection.
 * Exit status: 0 on success, otherwise the cam_status number of the failure. */
#include "camera_run.h"
#include "mono_clock.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s --check | --record [options]\n"
            "  --check             query the camera (rpicam-hello --list-cameras) and exit\n"
            "  --record            check the camera, then record video\n"
            "  --duration-s=N      recording length in seconds (default 5, max 3600)\n"
            "  --dir=PATH          recordings directory (default data/video)\n"
            "  --mkdir             create the directory if it does not exist\n"
            "  --width=N --height=N --fps=N   (default 1296x972 at 30)\n"
            "  --bitrate=N         H.264 bitrate in bit/s (default 4000000)\n"
            "  --format=h264|mp4   raw H.264 stream (default) or MP4 container\n"
            "  --repeat=N          record N times (default 1)\n"
            "  --gap-ms=N          pause between repeated recordings (default 1000)\n"
            "  --verify            decode each recording with ffprobe and count frames\n"
            "  --camera=N          camera index (default 0)\n"
            "  --vid-bin=PATH      recorder (default rpicam-vid)\n"
            "  --probe-bin=PATH    camera query tool (default rpicam-hello)\n",
            prog);
}

/* Parses "--name=<unsigned>" into *out. Returns false if arg is not that option. */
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

static void report_failure(const char *action, cam_status s, const cam_result *r)
{
    fprintf(stderr, "crop_cam: %s: %s", action, cam_status_str(s));
    if (r->detail[0])
        fprintf(stderr, ": %s", r->detail);
    fputc('\n', stderr);
    struct stat st;
    if (r->path[0] && s != CAM_OK && stat(r->path, &st) == 0)
        fprintf(stderr, "crop_cam:   partial output kept: %s\n", r->path);
    if (r->log_path[0] && stat(r->log_path, &st) == 0)
        fprintf(stderr, "crop_cam:   recorder log: %s\n", r->log_path);
}

int main(int argc, char **argv)
{
    cam_config cfg;
    cam_config_default(&cfg);
    bool do_check = false, do_record = false, verify = false;
    unsigned duration_s = 5, repeat = 1, gap_ms = 1000, camera = 0;

    for (int i = 1; i < argc; i++) {
        bool bad = false;
        const char *a = argv[i];
        if (strcmp(a, "--check") == 0)
            do_check = true;
        else if (strcmp(a, "--record") == 0)
            do_record = true;
        else if (strcmp(a, "--verify") == 0)
            verify = true;
        else if (strcmp(a, "--mkdir") == 0)
            cfg.make_dir = true;
        else if (strcmp(a, "--format=h264") == 0)
            cfg.format = CAM_FMT_H264;
        else if (strcmp(a, "--format=mp4") == 0)
            cfg.format = CAM_FMT_MP4;
        else if (strncmp(a, "--dir=", 6) == 0)
            cfg.dir = a + 6;
        else if (strncmp(a, "--vid-bin=", 10) == 0)
            cfg.vid_bin = a + 10;
        else if (strncmp(a, "--probe-bin=", 12) == 0)
            cfg.probe_bin = a + 12;
        else if (parse_uint_opt(a, "--duration-s", &duration_s, &bad) ||
                 parse_uint_opt(a, "--width", &cfg.width, &bad) ||
                 parse_uint_opt(a, "--height", &cfg.height, &bad) ||
                 parse_uint_opt(a, "--fps", &cfg.fps, &bad) ||
                 parse_uint_opt(a, "--bitrate", &cfg.bitrate_bps, &bad) ||
                 parse_uint_opt(a, "--repeat", &repeat, &bad) ||
                 parse_uint_opt(a, "--gap-ms", &gap_ms, &bad) ||
                 parse_uint_opt(a, "--camera", &camera, &bad)) {
            if (bad) {
                fprintf(stderr, "crop_cam: invalid number in %s\n", a);
                return CAM_ERR_ARGS;
            }
        } else {
            usage(argv[0]);
            return CAM_ERR_ARGS;
        }
    }
    if (!do_check && !do_record) {
        usage(argv[0]);
        return CAM_ERR_ARGS;
    }
    if (do_record && (duration_s == 0 || duration_s > CAM_MAX_DURATION_MS / 1000 ||
                      repeat == 0 || cfg.width == 0 || cfg.height == 0 || cfg.fps == 0 ||
                      cfg.bitrate_bps == 0 || !*cfg.dir)) {
        fprintf(stderr, "crop_cam: --duration-s must be 1..%u; repeat, size, fps, bitrate > 0\n",
                CAM_MAX_DURATION_MS / 1000);
        return CAM_ERR_ARGS;
    }
    if (camera > 64) {
        fprintf(stderr, "crop_cam: --camera must be 0..64\n");
        return CAM_ERR_ARGS;
    }
    cfg.camera = (int)camera;

    /* No SA_RESTART: Ctrl-C must cut short the sleeps in proc_wait. */
    struct sigaction sa = {.sa_handler = on_signal};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    /* Step 1 for both actions: is the camera really there? */
    cam_result r;
    cam_status s = cam_check_available(&cfg, &r);
    if (s != CAM_OK) {
        report_failure("check", s, &r);
        return s;
    }
    printf("crop_cam: camera available: %s (query %llu ms)\n", r.detail,
           (unsigned long long)r.elapsed_ms);
    if (!do_record)
        return CAM_OK;

    mono_clock clk = mono_clock_real();
    unsigned ok = 0, failed = 0;
    cam_status last_fail = CAM_OK;
    for (unsigned i = 0; i < repeat && !stop_requested; i++) {
        if (i > 0 && gap_ms > 0)
            clk.sleep_until(clk.ctx, clk.now(clk.ctx) + (uint64_t)gap_ms * 1000000ULL);
        if (stop_requested)
            break;

        s = cam_record(&cfg, duration_s * 1000, &stop_requested, &r);
        if (s == CAM_OK && verify) {
            uint64_t frames;
            cam_result vr;
            cam_status vs = cam_verify_ffprobe(r.path, &frames, &vr);
            if (vs != CAM_OK) {
                report_failure("verify", vs, &vr);
                s = vs;
            } else {
                printf("crop_cam: saved %s bytes=%llu elapsed_ms=%llu frames=%llu\n", r.path,
                       (unsigned long long)r.bytes, (unsigned long long)r.elapsed_ms,
                       (unsigned long long)frames);
            }
        } else if (s == CAM_OK) {
            printf("crop_cam: saved %s bytes=%llu elapsed_ms=%llu (not decoded; use --verify)\n",
                   r.path, (unsigned long long)r.bytes, (unsigned long long)r.elapsed_ms);
        } else {
            report_failure("record", s, &r);
        }
        fflush(stdout);

        if (s == CAM_OK) {
            ok++;
        } else {
            failed++;
            last_fail = s;
        }
    }
    if (repeat > 1)
        printf("crop_cam: %u recording(s) ok, %u failed%s\n", ok, failed,
               stop_requested ? " (stopped early)" : "");
    if (stop_requested && last_fail == CAM_OK && ok < repeat)
        last_fail = CAM_ERR_INTERRUPTED;
    return last_fail;
}
