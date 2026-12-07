#include "frames_run.h"

#include "camera.h" /* cam_check_dir: pure directory checks, no camera I/O */
#include "mono_clock.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NS_PER_MS 1000000ULL
#define FR_MAX_ARGS 40
#define FR_MIN_FREE_BYTES (16u << 20) /* 16 MiB: ~17 PPM frames at 640x480 */
#define FR_STOP_GRACE_NS (3000ULL * NS_PER_MS)

__attribute__((format(printf, 2, 3)))
static void set_detail(fr_result *r, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->detail, sizeof r->detail, fmt, ap);
    va_end(ap);
}

static uint64_t now_ns(void)
{
    mono_clock clk = mono_clock_real();
    return clk.now(clk.ctx);
}

static bool is_missing_utility(int e)
{
    return e == ENOENT || e == EACCES || e == ENOTDIR || e == ENOEXEC || e == EPERM;
}

/* Last non-empty line of the last 4 KiB of a log file. */
static void log_last_line(const char *path, char *out, size_t n)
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
    while (k > 0 && (buf[k - 1] == '\n' || buf[k - 1] == '\r' || buf[k - 1] == ' '))
        k--;
    buf[k] = '\0';
    const char *line = strrchr(buf, '\n');
    line = line ? line + 1 : buf;
    size_t len = strlen(line);
    if (len >= n)
        len = n - 1;
    memcpy(out, line, len);
    out[len] = '\0';
}

/* Removes the log and the (empty) .part directory after a failed start. */
static void discard_run(const fr_result *r, const char *part)
{
    unlink(r->log_path);
    rmdir(part);
}

fr_status frames_extract(const fr_config *c, const char *video,
                         volatile sig_atomic_t *stop, fr_result *r)
{
    *r = (fr_result){0};
    if (!c || !c->dir || !*c->dir || !c->ffmpeg_bin) {
        set_detail(r, "missing configuration");
        return FR_ERR_ARGS;
    }
    if (stop && *stop) {
        set_detail(r, "stop requested before extraction started");
        return FR_ERR_INTERRUPTED;
    }

    /* 1. Input: read-only checks. */
    int e;
    fr_status s = fr_check_input(video, &r->video_bytes, &e);
    if (s != FR_OK) {
        r->err = e;
        if (s == FR_ERR_INPUT_EMPTY)
            set_detail(r, "%s: 0 bytes", video ? video : "");
        else
            set_detail(r, "%s: %s", video ? video : "", strerror(e));
        return s;
    }

    /* 2. Frames directory. Distinguish "could not create" from "not writable". */
    struct stat st;
    bool existed = stat(c->dir, &st) == 0;
    cam_status ds = cam_check_dir(c->dir, c->make_dir, FR_MIN_FREE_BYTES, &e);
    if (ds != CAM_OK) {
        r->err = e;
        set_detail(r, "%s: %s", c->dir, strerror(e));
        if (ds == CAM_ERR_ARGS)
            return FR_ERR_ARGS;
        if (!existed && (ds == CAM_ERR_DIR_MISSING || ds == CAM_ERR_DIR_UNWRITABLE))
            return FR_ERR_DIR_CREATE;
        return FR_ERR_DIR_UNWRITABLE;
    }

    /* 3. A brand-new run directory: mkdir is atomic and fails on EEXIST. */
    char stem[200];
    if (fr_video_stem(video, stem, sizeof stem) != 0) {
        set_detail(r, "cannot derive a name from %s", video);
        return FR_ERR_ARGS;
    }
    struct timespec wall;
    struct tm tm;
    clock_gettime(CLOCK_REALTIME, &wall);
    localtime_r(&wall.tv_sec, &tm);
    char part[sizeof r->run_dir];
    bool made = false;
    for (unsigned seq = 0; seq <= 999 && !made; seq++) {
        if (fr_run_dir_name(r->run_dir, sizeof r->run_dir, c->dir, stem, &tm, seq) != 0) {
            set_detail(r, "output path too long");
            return FR_ERR_ARGS;
        }
        int k = snprintf(part, sizeof part, "%s.part", r->run_dir);
        if (k < 0 || (size_t)k >= sizeof part) {
            set_detail(r, "output path too long");
            return FR_ERR_ARGS;
        }
        if (stat(r->run_dir, &st) == 0)
            continue; /* a finished run already has this name */
        if (mkdir(part, 0755) == 0) {
            made = true;
        } else if (errno != EEXIST) {
            r->err = errno;
            set_detail(r, "%s: %s", part, strerror(errno));
            return FR_ERR_DIR_UNWRITABLE;
        }
    }
    if (!made) {
        r->err = EEXIST;
        set_detail(r, "no unused run directory name left for this second");
        return FR_ERR_DIR_UNWRITABLE;
    }
    int k = snprintf(r->log_path, sizeof r->log_path, "%s/ffmpeg.log", part);
    if (k < 0 || (size_t)k >= sizeof r->log_path) {
        rmdir(part);
        set_detail(r, "output path too long");
        return FR_ERR_ARGS;
    }
    int logfd = open(r->log_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (logfd < 0) {
        r->err = errno;
        set_detail(r, "%s: %s", r->log_path, strerror(errno));
        rmdir(part);
        return FR_ERR_DIR_UNWRITABLE;
    }

    char *argv[FR_MAX_ARGS], bufs[3072];
    if (fr_build_argv(c, video, part, argv, FR_MAX_ARGS, bufs, sizeof bufs) < 0) {
        close(logfd);
        discard_run(r, part);
        set_detail(r, "invalid extraction settings");
        r->run_dir[0] = r->log_path[0] = '\0';
        return FR_ERR_ARGS;
    }

    /* 4. Start ffmpeg. */
    uint64_t t0 = now_ns();
    pid_t pid;
    if (proc_spawn(argv, logfd, &pid, &e) != 0) {
        close(logfd);
        discard_run(r, part);
        r->run_dir[0] = r->log_path[0] = '\0';
        r->err = e;
        set_detail(r, "%s: %s", c->ffmpeg_bin, strerror(e));
        return is_missing_utility(e) ? FR_ERR_NO_UTILITY : FR_ERR_SPAWN;
    }
    close(logfd);

    /* 5. Wait, with a watchdog. */
    uint64_t deadline = t0 + (uint64_t)c->timeout_s * 1000ULL * NS_PER_MS;
    if (proc_wait(pid, deadline, FR_STOP_GRACE_NS, stop, &r->proc) != 0) {
        r->err = errno;
        set_detail(r, "waitpid: %s", strerror(errno));
        snprintf(r->run_dir, sizeof r->run_dir, "%s", part);
        return FR_ERR_SPAWN;
    }
    r->elapsed_ms = (now_ns() - t0) / NS_PER_MS;

    /* 6. How did it end, and what did it produce? */
    char final[sizeof r->run_dir];
    memcpy(final, r->run_dir, sizeof final);
    snprintf(r->run_dir, sizeof r->run_dir, "%s", part); /* not published yet */
    r->frames = fr_count_frames(part, c->format);
    if (r->frames < 0)
        r->frames = 0;
    char line[200];
    log_last_line(r->log_path, line, sizeof line);

    if (r->proc.interrupted) {
        set_detail(r, "stopped on request after %llu ms; %ld frame(s) kept in .part",
                   (unsigned long long)r->elapsed_ms, r->frames);
        return FR_ERR_INTERRUPTED;
    }
    if (r->proc.timed_out) {
        set_detail(r, "still running after %u s; sent SIGINT%s", c->timeout_s,
                   r->proc.killed ? " and SIGKILL" : "");
        return FR_ERR_TIMEOUT;
    }
    if (r->proc.signaled) {
        set_detail(r, "killed by signal %d (%s)", r->proc.term_sig, strsignal(r->proc.term_sig));
        return FR_ERR_SIGNAL;
    }
    if (!r->proc.exited || r->proc.exit_code != 0) {
        set_detail(r, "exit status %d: %s", r->proc.exit_code, line[0] ? line : "(no message)");
        return FR_ERR_EXIT;
    }
    if (r->frames == 0) {
        set_detail(r, "ffmpeg exited 0 but wrote no frames%s%s", line[0] ? ": " : "", line);
        return FR_ERR_NO_FRAMES;
    }

    /* 7. Publish the run under its final name. */
    if (rename(part, final) != 0) {
        r->err = errno;
        set_detail(r, "%s: %s", final, strerror(errno));
        return FR_ERR_SAVE;
    }
    memcpy(r->run_dir, final, sizeof r->run_dir);
    /* Shorter than the ".part/ffmpeg.log" path checked above, so it fits. */
    k = snprintf(r->log_path, sizeof r->log_path, "%s/ffmpeg.log", final);
    if (k < 0 || (size_t)k >= sizeof r->log_path)
        r->log_path[0] = '\0';
    set_detail(r, "%ld frame(s)", r->frames);
    return FR_OK;
}
