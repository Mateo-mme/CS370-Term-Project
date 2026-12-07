#include "frames.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

const char *fr_status_str(fr_status s)
{
    switch (s) {
    case FR_OK:                   return "ok";
    case FR_ERR_ARGS:             return "invalid arguments";
    case FR_ERR_INPUT_MISSING:    return "input video does not exist";
    case FR_ERR_INPUT_EMPTY:      return "input video is empty";
    case FR_ERR_INPUT_UNREADABLE: return "input video is not readable";
    case FR_ERR_NO_UTILITY:       return "frame-extraction utility (ffmpeg) not available";
    case FR_ERR_DIR_CREATE:       return "frames directory cannot be created";
    case FR_ERR_DIR_UNWRITABLE:   return "frames directory not writable";
    case FR_ERR_SPAWN:            return "could not start ffmpeg";
    case FR_ERR_EXIT:             return "ffmpeg exited with an error";
    case FR_ERR_SIGNAL:           return "ffmpeg killed by a signal";
    case FR_ERR_TIMEOUT:          return "ffmpeg did not finish in time";
    case FR_ERR_INTERRUPTED:      return "extraction interrupted";
    case FR_ERR_NO_FRAMES:        return "no frames were produced";
    case FR_ERR_SAVE:             return "frames could not be saved";
    }
    return "unknown status";
}

void fr_config_default(fr_config *c)
{
    *c = (fr_config){
        .ffmpeg_bin = "ffmpeg",
        .dir = "data/frames",
        .make_dir = true,
        .sample = FR_SAMPLE_INTERVAL,
        .interval_ms = 1000,
        .every_n = 30,
        .width = 640,
        .raw_fps = 30,
        .format = FR_FMT_PPM,
        .timeout_s = 300,
    };
}

const char *fr_format_ext(fr_format f)
{
    return f == FR_FMT_JPG ? "jpg" : "ppm";
}

static bool ends_with_ci(const char *s, const char *suffix)
{
    size_t n = strlen(s), m = strlen(suffix);
    if (m > n)
        return false;
    for (size_t i = 0; i < m; i++) {
        char a = s[n - m + i], b = suffix[i];
        if (a >= 'A' && a <= 'Z')
            a = (char)(a - 'A' + 'a');
        if (a != b)
            return false;
    }
    return true;
}

bool fr_is_raw_h264(const char *video)
{
    return video && (ends_with_ci(video, ".h264") || ends_with_ci(video, ".264"));
}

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
    if (b->n + 1 >= b->max) {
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

int fr_build_argv(const fr_config *c, const char *video, const char *run_dir,
                  char *argv[], size_t max_args, char *bufs, size_t bufs_len)
{
    if (!c || !c->ffmpeg_bin || !*c->ffmpeg_bin || !video || !*video || !run_dir ||
        !*run_dir || !argv || max_args == 0 || !bufs || bufs_len == 0 || c->raw_fps == 0 ||
        c->width > 8192 || (c->width != 0 && c->width < 16) ||
        (c->sample == FR_SAMPLE_INTERVAL && (c->interval_ms == 0 || c->interval_ms > 3600000)) ||
        (c->sample == FR_SAMPLE_EVERY_N && c->every_n == 0))
        return -1;

    char scale[32] = "";
    if (c->width)
        snprintf(scale, sizeof scale, ",scale=%u:-2", c->width); /* -2: even height, keep aspect */

    argv_builder b = {.argv = argv, .max = max_args, .buf = bufs, .len = bufs_len};
    addf(&b, "%s", c->ffmpeg_bin);
    addf(&b, "-hide_banner");
    addf(&b, "-nostdin");
    addf(&b, "-loglevel");
    addf(&b, "error");
    addf(&b, "-n"); /* never overwrite an output file */
    if (fr_is_raw_h264(video)) {
        /* Raw H.264 carries no timestamps; without this FFmpeg assumes 25 fps. */
        addf(&b, "-f");
        addf(&b, "h264");
        addf(&b, "-framerate");
        addf(&b, "%u", c->raw_fps);
    }
    addf(&b, "-i");
    addf(&b, "file:%s", video);
    addf(&b, "-vf");
    if (c->sample == FR_SAMPLE_EVERY_N) {
        addf(&b, "select=not(mod(n\\,%u))%s", c->every_n, scale);
        addf(&b, "-fps_mode");
        addf(&b, "passthrough");
    } else {
        addf(&b, "fps=1000/%u%s", c->interval_ms, scale);
    }
    addf(&b, "-start_number");
    addf(&b, "1");
    addf(&b, "file:%s/frame_%%06d.%s", run_dir, fr_format_ext(c->format));
    if (b.fail)
        return -1;
    argv[b.n] = NULL;
    return (int)b.n;
}

int fr_video_stem(const char *video, char *out, size_t n)
{
    if (!video || !out || n == 0)
        return -1;
    const char *base = strrchr(video, '/');
    base = base ? base + 1 : video;
    const char *dot = strrchr(base, '.');
    size_t len = (dot && dot != base) ? (size_t)(dot - base) : strlen(base);
    if (len == 0 || len >= n)
        return -1;
    memcpy(out, base, len);
    out[len] = '\0';
    return 0;
}

int fr_run_dir_name(char *buf, size_t n, const char *dir, const char *stem,
                    const struct tm *t, unsigned seq)
{
    if (!buf || n == 0 || !dir || !*dir || !stem || !*stem || !t || seq > 999)
        return -1;
    char stamp[32];
    if (strftime(stamp, sizeof stamp, "%Y%m%dT%H%M%S", t) == 0)
        return -1;
    int k = snprintf(buf, n, "%s/%s_%s_%03u", dir, stem, stamp, seq);
    return (k < 0 || (size_t)k >= n) ? -1 : 0;
}

fr_status fr_check_input(const char *video, uint64_t *bytes, int *err)
{
    int dummy;
    uint64_t dummy_bytes;
    if (!err)
        err = &dummy;
    if (!bytes)
        bytes = &dummy_bytes;
    *err = 0;
    *bytes = 0;
    if (!video || !*video) {
        *err = EINVAL;
        return FR_ERR_ARGS;
    }
    struct stat st;
    if (stat(video, &st) != 0) {
        *err = errno;
        return errno == ENOENT ? FR_ERR_INPUT_MISSING : FR_ERR_INPUT_UNREADABLE;
    }
    if (!S_ISREG(st.st_mode)) {
        *err = S_ISDIR(st.st_mode) ? EISDIR : EINVAL;
        return FR_ERR_INPUT_UNREADABLE;
    }
    *bytes = (uint64_t)st.st_size;
    if (st.st_size == 0)
        return FR_ERR_INPUT_EMPTY;
    int fd = open(video, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        *err = errno;
        return FR_ERR_INPUT_UNREADABLE;
    }
    close(fd);
    return FR_OK;
}

long fr_count_frames(const char *dir, fr_format f)
{
    DIR *d = opendir(dir);
    if (!d)
        return -1;
    const char *ext = fr_format_ext(f);
    size_t ext_len = strlen(ext);
    long count = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *name = e->d_name;
        if (strncmp(name, "frame_", 6) != 0)
            continue;
        const char *p = name + 6;
        if (*p < '0' || *p > '9')
            continue;
        while (*p >= '0' && *p <= '9')
            p++;
        if (*p != '.' || strcmp(p + 1, ext) != 0 || strlen(p + 1) != ext_len)
            continue;
        char path[1024];
        int k = snprintf(path, sizeof path, "%s/%s", dir, name);
        struct stat st;
        if (k > 0 && (size_t)k < sizeof path && stat(path, &st) == 0 && S_ISREG(st.st_mode) &&
            st.st_size > 0)
            count++;
    }
    int e2 = errno;
    closedir(d);
    errno = e2;
    return count;
}
