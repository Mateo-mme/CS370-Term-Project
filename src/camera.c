#include "camera.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

const char *cam_status_str(cam_status s)
{
    switch (s) {
    case CAM_OK:                 return "ok";
    case CAM_ERR_ARGS:           return "invalid arguments";
    case CAM_ERR_NO_UTILITY:     return "camera utility not installed or not executable";
    case CAM_ERR_NO_CAMERA:      return "no camera detected";
    case CAM_ERR_PROBE:          return "camera query failed";
    case CAM_ERR_DIR_MISSING:    return "output directory does not exist";
    case CAM_ERR_DIR_UNWRITABLE: return "output directory not writable";
    case CAM_ERR_NO_SPACE:       return "not enough free space";
    case CAM_ERR_CREATE:         return "output file cannot be created";
    case CAM_ERR_SPAWN:          return "could not start camera process";
    case CAM_ERR_EXIT:           return "camera process exited with an error";
    case CAM_ERR_SIGNAL:         return "camera process killed by a signal";
    case CAM_ERR_TIMEOUT:        return "camera process did not stop in time";
    case CAM_ERR_INTERRUPTED:    return "recording interrupted";
    case CAM_ERR_EMPTY:          return "recording produced no data";
    case CAM_ERR_INVALID:        return "recording is not a valid video";
    case CAM_ERR_SAVE:           return "recording could not be saved";
    }
    return "unknown status";
}

void cam_config_default(cam_config *c)
{
    *c = (cam_config){
        .vid_bin = "rpicam-vid",
        .probe_bin = "rpicam-hello",
        .camera = 0,
        .width = 1296,
        .height = 972,
        .fps = 30,
        .bitrate_bps = 4000000,
        .format = CAM_FMT_H264,
        .dir = "data/video",
        .make_dir = false,
        .start_slack_ms = 10000,
        .stop_grace_ms = 3000,
    };
}

/* Appends formatted strings to an argv whose strings live in one buffer. */
typedef struct {
    char **argv;
    size_t max, n;
    char *buf;
    size_t len, used;
    bool fail;
} argv_builder;

__attribute__((format(printf, 2, 3)))
static void addf(argv_builder *b, const char *fmt, ...)
{
    if (b->fail)
        return;
    if (b->n + 1 >= b->max) { /* keep room for the NULL terminator */
        b->fail = true;
        return;
    }
    size_t room = b->len - b->used;
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(b->buf + b->used, room, fmt, ap);
    va_end(ap);
    if (k < 0 || (size_t)k >= room) {
        b->fail = true;
        return;
    }
    b->argv[b->n++] = b->buf + b->used;
    b->used += (size_t)k + 1;
}

int cam_build_record_argv(const cam_config *c, unsigned duration_ms, const char *out_path,
                          char *argv[], size_t max_args, char *bufs, size_t bufs_len)
{
    if (!c || !c->vid_bin || !*c->vid_bin || !out_path || !*out_path || !argv ||
        max_args == 0 || !bufs || bufs_len == 0 || duration_ms == 0 ||
        duration_ms > CAM_MAX_DURATION_MS || c->width == 0 || c->height == 0 ||
        c->fps == 0 || c->bitrate_bps == 0 || c->camera < 0)
        return -1;

    argv_builder b = {.argv = argv, .max = max_args, .buf = bufs, .len = bufs_len};
    addf(&b, "%s", c->vid_bin);
    addf(&b, "-n");                      /* no preview window */
    addf(&b, "--camera");
    addf(&b, "%d", c->camera);
    addf(&b, "-t");                      /* rpicam stops itself after this many ms */
    addf(&b, "%u", duration_ms);
    addf(&b, "--width");
    addf(&b, "%u", c->width);
    addf(&b, "--height");
    addf(&b, "%u", c->height);
    addf(&b, "--framerate");
    addf(&b, "%u", c->fps);
    addf(&b, "--bitrate");
    addf(&b, "%u", c->bitrate_bps);
    if (c->format == CAM_FMT_MP4) {
        addf(&b, "--codec");
        addf(&b, "libav");
        addf(&b, "--libav-format");
        addf(&b, "mp4");
    } else {
        addf(&b, "--codec");
        addf(&b, "h264");
        addf(&b, "--inline");            /* repeat SPS/PPS so a cut-short file still decodes */
    }
    addf(&b, "-o");
    addf(&b, "%s", out_path);
    if (b.fail)
        return -1;
    argv[b.n] = NULL;
    return (int)b.n;
}

int cam_make_filename(char *buf, size_t n, const char *dir, const struct tm *t,
                      unsigned seq, cam_format f)
{
    if (!buf || n == 0 || !dir || !t || seq > 999)
        return -1;
    char stamp[32];
    if (strftime(stamp, sizeof stamp, "%Y%m%dT%H%M%S", t) == 0)
        return -1;
    int k = snprintf(buf, n, "%s/cam_%s_%03u.%s", dir, stamp, seq,
                     f == CAM_FMT_MP4 ? "mp4" : "h264");
    return (k < 0 || (size_t)k >= n) ? -1 : 0;
}

int cam_parse_list_cameras(const char *text, int camera)
{
    if (!text)
        return -1;
    if (strstr(text, "No cameras available"))
        return 0;
    if (!strstr(text, "Available cameras"))
        return -1;

    /* Camera lines look like "0 : ov5647 [2592x1944 10-bit GBRG] (...)".
     * Mode lines ("    Modes: ...", "  1296x972 [...]") do not match because
     * the number is not followed by " :". */
    for (const char *line = text; line && *line;) {
        const char *p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p >= '0' && *p <= '9') {
            char *end;
            long idx = strtol(p, &end, 10);
            while (*end == ' ' || *end == '\t')
                end++;
            if (*end == ':' && idx == camera)
                return 1;
        }
        line = strchr(line, '\n');
        if (line)
            line++;
    }
    return 0;
}

/* mkdir -p, one component at a time. Returns 0 or -1 with errno set. */
static int make_dirs(const char *dir)
{
    char tmp[4096];
    size_t len = strlen(dir);
    if (len == 0 || len >= sizeof tmp) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(tmp, dir, len + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
            return -1;
        *p = '/';
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

cam_status cam_check_dir(const char *dir, bool make_dir, uint64_t need_bytes, int *err)
{
    int dummy;
    if (!err)
        err = &dummy;
    *err = 0;
    if (!dir || !*dir) {
        *err = EINVAL;
        return CAM_ERR_ARGS;
    }

    struct stat st;
    if (stat(dir, &st) != 0) {
        if (errno != ENOENT) {
            *err = errno;
            return CAM_ERR_DIR_UNWRITABLE;
        }
        if (!make_dir) {
            *err = ENOENT;
            return CAM_ERR_DIR_MISSING;
        }
        if (make_dirs(dir) != 0 || stat(dir, &st) != 0) {
            *err = errno;
            return CAM_ERR_DIR_UNWRITABLE;
        }
    }
    if (!S_ISDIR(st.st_mode)) {
        *err = ENOTDIR;
        return CAM_ERR_DIR_UNWRITABLE;
    }
    if (access(dir, W_OK | X_OK) != 0) {
        *err = errno;
        return CAM_ERR_DIR_UNWRITABLE;
    }

    struct statvfs vfs;
    if (statvfs(dir, &vfs) != 0) {
        *err = errno;
        return CAM_ERR_DIR_UNWRITABLE;
    }
    uint64_t free_bytes = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
    if (free_bytes < need_bytes) {
        *err = ENOSPC;
        return CAM_ERR_NO_SPACE;
    }
    return CAM_OK;
}

cam_status cam_validate_file(const char *path, cam_format f, uint64_t *bytes, int *err)
{
    int dummy;
    uint64_t dummy_bytes;
    if (!err)
        err = &dummy;
    if (!bytes)
        bytes = &dummy_bytes;
    *err = 0;
    *bytes = 0;
    if (!path) {
        *err = EINVAL;
        return CAM_ERR_ARGS;
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        *err = errno;
        return CAM_ERR_EMPTY; /* the recording never created its file */
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        *err = errno;
        close(fd);
        return CAM_ERR_INVALID;
    }
    *bytes = (uint64_t)st.st_size;
    if (st.st_size == 0) {
        close(fd);
        return CAM_ERR_EMPTY;
    }

    unsigned char h[12] = {0};
    ssize_t n;
    do
        n = read(fd, h, sizeof h);
    while (n < 0 && errno == EINTR);
    int read_errno = errno;
    close(fd);
    if (n < 0) {
        *err = read_errno;
        return CAM_ERR_INVALID;
    }

    if (f == CAM_FMT_MP4) {
        if (n >= 8 && memcmp(h + 4, "ftyp", 4) == 0)
            return CAM_OK;
        return CAM_ERR_INVALID;
    }
    if (n >= 4 && h[0] == 0 && h[1] == 0 && h[2] == 0 && h[3] == 1)
        return CAM_OK;
    if (n >= 3 && h[0] == 0 && h[1] == 0 && h[2] == 1)
        return CAM_OK;
    return CAM_ERR_INVALID;
}
