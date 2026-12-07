#include "camera_run.h"

#include "mono_clock.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NS_PER_MS 1000000ULL
#define PROBE_TIMEOUT_NS (15000ULL * NS_PER_MS)
#define FFPROBE_TIMEOUT_NS (120000ULL * NS_PER_MS)
#define RECORD_MAX_ARGS 48

__attribute__((format(printf, 2, 3)))
static void set_detail(cam_result *r, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->detail, sizeof r->detail, fmt, ap);
    va_end(ap);
}

/* errno values from exec that mean "the utility is not there / not runnable". */
static bool is_missing_utility(int e)
{
    return e == ENOENT || e == EACCES || e == ENOTDIR || e == ENOEXEC || e == EPERM;
}

/* Copies the most useful line of text into out: the last line containing
 * "ERROR" if any (rpicam's failure lines), otherwise the last non-empty line. */
static void pick_line(const char *text, char *out, size_t n)
{
    const char *best = NULL, *best_end = NULL, *last = NULL, *last_end = NULL;
    for (const char *p = text; p && *p;) {
        const char *end = strchr(p, '\n');
        if (!end)
            end = p + strlen(p);
        const char *e = end;
        while (e > p && (e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
            e--;
        if (e > p) {
            last = p;
            last_end = e;
            /* bounded search for "ERROR" within this line */
            for (const char *q = p; q + 5 <= e; q++)
                if (memcmp(q, "ERROR", 5) == 0) {
                    best = p;
                    best_end = e;
                    break;
                }
        }
        p = *end ? end + 1 : NULL;
    }
    if (!best) {
        best = last;
        best_end = last_end;
    }
    if (!best || n == 0) {
        if (n)
            out[0] = '\0';
        return;
    }
    size_t len = (size_t)(best_end - best);
    if (len >= n)
        len = n - 1;
    memcpy(out, best, len);
    out[len] = '\0';
}

/* pick_line() over the last 4 KiB of a log file. */
static void log_pick_line(const char *path, char *out, size_t n)
{
    out[0] = '\0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    char buf[4096];
    off_t size = lseek(fd, 0, SEEK_END);
    off_t start = size > (off_t)(sizeof buf - 1) ? size - (off_t)(sizeof buf - 1) : 0;
    ssize_t k = -1;
    if (size >= 0 && lseek(fd, start, SEEK_SET) == start)
        k = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (k <= 0)
        return;
    buf[k] = '\0';
    pick_line(buf, out, n);
}

static uint64_t now_ns(void)
{
    mono_clock clk = mono_clock_real();
    return clk.now(clk.ctx);
}

cam_status cam_check_available(const cam_config *c, cam_result *r)
{
    *r = (cam_result){0};
    if (!c || !c->probe_bin || !*c->probe_bin || c->camera < 0) {
        set_detail(r, "no probe utility configured");
        return CAM_ERR_ARGS;
    }

    char bin[512], opt[] = "--list-cameras";
    int k = snprintf(bin, sizeof bin, "%s", c->probe_bin);
    if (k < 0 || (size_t)k >= sizeof bin) {
        set_detail(r, "probe utility path too long");
        return CAM_ERR_ARGS;
    }
    char *argv[] = {bin, opt, NULL};
    char out[8192];
    int e;
    uint64_t t0 = now_ns();
    if (proc_capture(argv, out, sizeof out, PROBE_TIMEOUT_NS, &r->proc, &e) != 0) {
        r->err = e;
        set_detail(r, "%s: %s", c->probe_bin, strerror(e));
        return is_missing_utility(e) ? CAM_ERR_NO_UTILITY : CAM_ERR_SPAWN;
    }
    r->elapsed_ms = (now_ns() - t0) / NS_PER_MS;

    if (r->proc.timed_out) {
        set_detail(r, "%s --list-cameras gave no answer within %llu s", c->probe_bin,
                   (unsigned long long)(PROBE_TIMEOUT_NS / 1000000000ULL));
        return CAM_ERR_PROBE;
    }

    int found = cam_parse_list_cameras(out, c->camera);
    if (found == 1) {
        if (!r->proc.exited || r->proc.exit_code != 0) {
            set_detail(r, "camera listed but %s exited abnormally (status %d)", c->probe_bin,
                       r->proc.exit_code);
            return CAM_ERR_PROBE;
        }
        /* Describe the camera: its "N : sensor [...]" line. */
        char key[24];
        snprintf(key, sizeof key, "%d :", c->camera);
        size_t klen = strlen(key);
        for (const char *p = out; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL) {
            if (strncmp(p, key, klen) == 0) {
                const char *end = strchr(p, '\n');
                size_t len = end ? (size_t)(end - p) : strlen(p);
                if (len >= sizeof r->detail)
                    len = sizeof r->detail - 1;
                memcpy(r->detail, p, len);
                r->detail[len] = '\0';
                break;
            }
        }
        return CAM_OK;
    }
    if (found == 0) {
        if (strstr(out, "No cameras available"))
            set_detail(r, "%s reports: No cameras available", c->probe_bin);
        else
            set_detail(r, "camera index %d not listed by %s", c->camera, c->probe_bin);
        return CAM_ERR_NO_CAMERA;
    }

    char line[200];
    pick_line(out, line, sizeof line);
    if (r->proc.signaled)
        set_detail(r, "%s killed by signal %d", c->probe_bin, r->proc.term_sig);
    else if (r->proc.exited && r->proc.exit_code != 0)
        set_detail(r, "%s exit status %d: %s", c->probe_bin, r->proc.exit_code, line);
    else
        set_detail(r, "unrecognised output from %s: %s", c->probe_bin, line);
    return CAM_ERR_PROBE;
}

/* fsync the file, rename it into place, fsync the directory so the new name
 * itself survives a power cut. Returns 0, or -1 with errno set. */
static int save_file(const char *part, const char *final, const char *dir)
{
    int fd = open(part, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (fsync(fd) != 0) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    close(fd);
    if (rename(part, final) != 0)
        return -1;
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0)
        return -1;
    int rc = fsync(dfd);
    int e = errno;
    close(dfd);
    errno = e;
    return rc;
}

cam_status cam_record(const cam_config *c, unsigned duration_ms,
                      volatile sig_atomic_t *stop, cam_result *r)
{
    *r = (cam_result){0};
    if (!c || !c->dir || !c->vid_bin || duration_ms == 0 ||
        duration_ms > CAM_MAX_DURATION_MS) {
        set_detail(r, "duration must be 1..%u ms", CAM_MAX_DURATION_MS);
        return CAM_ERR_ARGS;
    }
    if (stop && *stop) {
        set_detail(r, "stop requested before recording started");
        return CAM_ERR_INTERRUPTED;
    }

    /* 1. Output directory: at least twice the nominal size, plus 1 MiB. */
    uint64_t secs = (duration_ms + 999) / 1000;
    uint64_t need = (uint64_t)c->bitrate_bps / 8 * secs * 2 + (1u << 20);
    int e;
    cam_status s = cam_check_dir(c->dir, c->make_dir, need, &e);
    if (s != CAM_OK) {
        r->err = e;
        set_detail(r, "%s: %s", c->dir, strerror(e));
        return s;
    }

    /* 2. Unique name: timestamp + sequence; O_EXCL makes the claim atomic. */
    struct timespec wall;
    struct tm tm;
    clock_gettime(CLOCK_REALTIME, &wall);
    localtime_r(&wall.tv_sec, &tm);
    char part[sizeof r->path];
    int fd = -1;
    for (unsigned seq = 0; seq <= 999 && fd < 0; seq++) {
        if (cam_make_filename(r->path, sizeof r->path, c->dir, &tm, seq, c->format) != 0) {
            set_detail(r, "output path too long");
            return CAM_ERR_ARGS;
        }
        int k = snprintf(part, sizeof part, "%s.part", r->path);
        int kl = snprintf(r->log_path, sizeof r->log_path, "%s.log", r->path);
        if (k < 0 || (size_t)k >= sizeof part || kl < 0 || (size_t)kl >= sizeof r->log_path) {
            set_detail(r, "output path too long");
            return CAM_ERR_ARGS;
        }
        struct stat st;
        if (stat(r->path, &st) == 0)
            continue; /* an earlier recording already has this name */
        fd = open(part, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd < 0 && errno != EEXIST) {
            r->err = errno;
            set_detail(r, "%s: %s", part, strerror(errno));
            return CAM_ERR_CREATE;
        }
    }
    if (fd < 0) {
        r->err = EEXIST;
        set_detail(r, "no unused filename left for this second in %s", c->dir);
        return CAM_ERR_CREATE;
    }
    close(fd);

    int logfd = open(r->log_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (logfd < 0) {
        r->err = errno;
        set_detail(r, "%s: %s", r->log_path, strerror(errno));
        unlink(part);
        return CAM_ERR_CREATE;
    }

    char *argv[RECORD_MAX_ARGS], bufs[2048];
    if (cam_build_record_argv(c, duration_ms, part, argv, RECORD_MAX_ARGS, bufs,
                              sizeof bufs) < 0) {
        close(logfd);
        unlink(part);
        unlink(r->log_path);
        set_detail(r, "invalid recording settings");
        return CAM_ERR_ARGS;
    }

    /* 3. Start the recorder. */
    uint64_t t0 = now_ns();
    pid_t pid;
    if (proc_spawn(argv, logfd, &pid, &e) != 0) {
        close(logfd);
        unlink(part);
        unlink(r->log_path);
        r->path[0] = r->log_path[0] = '\0'; /* nothing left behind */
        r->err = e;
        set_detail(r, "%s: %s", c->vid_bin, strerror(e));
        return is_missing_utility(e) ? CAM_ERR_NO_UTILITY : CAM_ERR_SPAWN;
    }
    close(logfd);

    /* 4. Wait. rpicam-vid stops itself after -t; the deadline is the backstop. */
    uint64_t deadline = t0 + (uint64_t)duration_ms * NS_PER_MS +
                        (uint64_t)c->start_slack_ms * NS_PER_MS;
    if (proc_wait(pid, deadline, (uint64_t)c->stop_grace_ms * NS_PER_MS, stop, &r->proc) != 0) {
        r->err = errno;
        set_detail(r, "waitpid: %s", strerror(errno));
        snprintf(r->path, sizeof r->path, "%s", part);
        return CAM_ERR_SPAWN;
    }
    r->elapsed_ms = (now_ns() - t0) / NS_PER_MS;

    /* 5. How did it end, and what did it leave behind? */
    char final[sizeof r->path];
    memcpy(final, r->path, sizeof final);
    snprintf(r->path, sizeof r->path, "%s", part); /* not saved yet */

    int verr;
    cam_status v = cam_validate_file(part, c->format, &r->bytes, &verr);
    char line[160];
    log_pick_line(r->log_path, line, sizeof line);

    cam_status ps = CAM_OK;
    if (r->proc.interrupted) {
        ps = CAM_ERR_INTERRUPTED;
        set_detail(r, "stopped on request after %llu ms%s",
                   (unsigned long long)r->elapsed_ms,
                   r->proc.killed ? " (needed SIGKILL)" : "");
    } else if (r->proc.timed_out) {
        ps = CAM_ERR_TIMEOUT;
        set_detail(r, "still running %u ms after the %u ms recording; sent SIGINT%s; log: %s",
                   c->start_slack_ms, duration_ms, r->proc.killed ? " and SIGKILL" : "", line);
    } else if (r->proc.signaled) {
        ps = CAM_ERR_SIGNAL;
        set_detail(r, "%s killed by signal %d (%s); log: %s", c->vid_bin, r->proc.term_sig,
                   strsignal(r->proc.term_sig), line);
    } else if (!r->proc.exited || r->proc.exit_code != 0) {
        ps = CAM_ERR_EXIT;
        set_detail(r, "%s exit status %d; log: %s", c->vid_bin, r->proc.exit_code, line);
    }

    if (v == CAM_ERR_EMPTY && unlink(part) == 0)
        r->path[0] = '\0'; /* nothing worth keeping; the log stays for diagnosis */
    if (ps != CAM_OK)
        return ps;
    if (v != CAM_OK) {
        r->err = verr;
        if (v == CAM_ERR_EMPTY)
            set_detail(r, "%s exited 0 but wrote no data; log: %s", c->vid_bin, line);
        else
            set_detail(r, "%llu bytes, but the data is not %s",
                       (unsigned long long)r->bytes,
                       c->format == CAM_FMT_MP4 ? "an MP4 file" : "an H.264 stream");
        return v;
    }

    /* 6. Save: make the data durable, then give it its final name. */
    if (save_file(part, final, c->dir) != 0) {
        r->err = errno;
        set_detail(r, "%s: %s", final, strerror(errno));
        return CAM_ERR_SAVE;
    }
    memcpy(r->path, final, sizeof r->path);
    set_detail(r, "%u ms requested", duration_ms);
    return CAM_OK;
}

cam_status cam_verify_ffprobe(const char *path, uint64_t *frames, cam_result *r)
{
    *r = (cam_result){0};
    *frames = 0;
    char file[512];
    int k = snprintf(file, sizeof file, "%s", path ? path : "");
    if (!path || k <= 0 || (size_t)k >= sizeof file) {
        set_detail(r, "bad path");
        return CAM_ERR_ARGS;
    }
    snprintf(r->path, sizeof r->path, "%s", file);

    char a0[] = "ffprobe", a1[] = "-v", a2[] = "error", a3[] = "-count_frames",
         a4[] = "-select_streams", a5[] = "v:0", a6[] = "-show_entries",
         a7[] = "stream=nb_read_frames", a8[] = "-of", a9[] = "csv=p=0";
    char *argv[] = {a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, file, NULL};
    char out[2048];
    int e;
    uint64_t t0 = now_ns();
    if (proc_capture(argv, out, sizeof out, FFPROBE_TIMEOUT_NS, &r->proc, &e) != 0) {
        r->err = e;
        set_detail(r, "ffprobe: %s", strerror(e));
        return is_missing_utility(e) ? CAM_ERR_NO_UTILITY : CAM_ERR_SPAWN;
    }
    r->elapsed_ms = (now_ns() - t0) / NS_PER_MS;

    char line[200];
    pick_line(out, line, sizeof line);
    if (r->proc.timed_out) {
        set_detail(r, "ffprobe did not finish within %llu s",
                   (unsigned long long)(FFPROBE_TIMEOUT_NS / 1000000000ULL));
        return CAM_ERR_INVALID;
    }
    if (!r->proc.exited || r->proc.exit_code != 0) {
        set_detail(r, "ffprobe failed (status %d): %s", r->proc.exit_code, line);
        return CAM_ERR_INVALID;
    }

    /* Expect a line with just the frame count, e.g. "150" (maybe "150,"). */
    bool got = false;
    for (const char *p = out; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL) {
        if (*p < '0' || *p > '9')
            continue;
        char *end;
        unsigned long long v = strtoull(p, &end, 10);
        while (*end == ',' || *end == ' ' || *end == '\r')
            end++;
        if (*end == '\n' || *end == '\0') {
            *frames = v;
            got = true;
        }
    }
    if (!got) {
        set_detail(r, "ffprobe gave no frame count: %s", line);
        return CAM_ERR_INVALID;
    }
    if (*frames == 0) {
        set_detail(r, "ffprobe decoded 0 video frames");
        return CAM_ERR_INVALID;
    }
    set_detail(r, "%llu frames decoded", (unsigned long long)*frames);
    return CAM_OK;
}
