/* Mocked process: frames_extract() through the real fork/exec/waitpid code,
 * but against fake_ffmpeg instead of FFmpeg. Covers every failure path, the
 * watchdog, Ctrl-C, no-overwrite across repeated runs, an unmodified input,
 * and no leaked file descriptors or child processes. */
#include "../test_util.h"
#include "frames_run.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char fake[512];
static char tmpdir[64];
static char video[128];

static void base_config(fr_config *c, const char *sub)
{
    static char dir[160];
    fr_config_default(c);
    c->ffmpeg_bin = fake;
    snprintf(dir, sizeof dir, "%s/%s", tmpdir, sub);
    c->dir = dir;
    c->timeout_s = 1; /* short watchdog for the hang tests */
}

static fr_status run(const char *mode, fr_config *c, const char *v,
                     volatile sig_atomic_t *stop, fr_result *r)
{
    setenv("FAKE_FFMPEG_MODE", mode, 1);
    return frames_extract(c, v, stop, r);
}

static bool exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static int count_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    if (!d)
        return -1;
    int n = 0;
    while (readdir(d))
        n++;
    closedir(d);
    return n;
}

static void test_ok(void)
{
    fr_config c;
    fr_result r;
    base_config(&c, "frames");
    CHECK(run("ok", &c, video, NULL, &r) == FR_OK);
    CHECK(r.frames == 3 && exists(r.run_dir) && strstr(r.run_dir, ".part") == NULL);
    CHECK(strstr(r.run_dir, "/clip_") != NULL);
    char p[700];
    snprintf(p, sizeof p, "%s/frame_000001.ppm", r.run_dir);
    CHECK(exists(p));
    CHECK(exists(r.log_path));
    CHECK(fr_count_frames(r.run_dir, FR_FMT_PPM) == 3);
}

static void test_error_paths(void)
{
    fr_config c;
    fr_result r;
    base_config(&c, "frames");
    char p[200];

    snprintf(p, sizeof p, "%s/missing.h264", tmpdir);
    CHECK(run("ok", &c, p, NULL, &r) == FR_ERR_INPUT_MISSING && r.err == ENOENT);

    snprintf(p, sizeof p, "%s/empty.h264", tmpdir);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    if (fd >= 0)
        close(fd);
    CHECK(run("ok", &c, p, NULL, &r) == FR_ERR_INPUT_EMPTY);

    CHECK(run("exit1", &c, video, NULL, &r) == FR_ERR_EXIT);
    CHECK(r.proc.exit_code == 69 && strstr(r.detail, "Invalid data") == NULL); /* last line */
    CHECK(strstr(r.detail, "Error opening input file") != NULL);
    CHECK(strstr(r.run_dir, ".part") != NULL && exists(r.run_dir)); /* kept */

    CHECK(run("zero", &c, video, NULL, &r) == FR_ERR_NO_FRAMES && r.frames == 0);

    CHECK(run("crash", &c, video, NULL, &r) == FR_ERR_SIGNAL);
    CHECK(r.proc.signaled && r.proc.term_sig == SIGKILL && !r.proc.killed);

    CHECK(run("hang", &c, video, NULL, &r) == FR_ERR_TIMEOUT);
    CHECK(r.proc.timed_out && !r.proc.killed);

    CHECK(run("hang_hard", &c, video, NULL, &r) == FR_ERR_TIMEOUT);
    CHECK(r.proc.timed_out && r.proc.killed && r.proc.term_sig == SIGKILL);

    c.ffmpeg_bin = "/nonexistent/ffmpeg";
    CHECK(run("ok", &c, video, NULL, &r) == FR_ERR_NO_UTILITY && r.err == ENOENT);
    CHECK(r.run_dir[0] == '\0'); /* nothing left behind */
}

static void test_dirs(void)
{
    fr_config c;
    fr_result r;
    base_config(&c, "missing/deeper");
    c.make_dir = false;
    CHECK(run("ok", &c, video, NULL, &r) == FR_ERR_DIR_CREATE && r.err == ENOENT);
    c.make_dir = true;
    CHECK(run("ok", &c, video, NULL, &r) == FR_OK); /* mkdir -p */

    c.dir = "/proc/crop_frames_test"; /* cannot be created */
    CHECK(run("ok", &c, video, NULL, &r) == FR_ERR_DIR_CREATE);

    char file[160];
    snprintf(file, sizeof file, "%s/clip.h264", tmpdir);
    c.dir = file; /* exists, but is a file */
    CHECK(run("ok", &c, video, NULL, &r) == FR_ERR_DIR_UNWRITABLE && r.err == ENOTDIR);

    if (geteuid() != 0) {
        base_config(&c, "readonly");
        CHECK(mkdir(c.dir, 0555) == 0);
        CHECK(run("ok", &c, video, NULL, &r) == FR_ERR_DIR_UNWRITABLE && r.err == EACCES);
        chmod(c.dir, 0755);
    }
}

static volatile sig_atomic_t stop_flag;

static void on_usr1(int sig)
{
    (void)sig;
    stop_flag = 1;
}

static void test_interrupt(void)
{
    fr_config c;
    fr_result r;
    base_config(&c, "frames");
    c.timeout_s = 30;
    stop_flag = 0;
    struct sigaction sa = {.sa_handler = on_usr1};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, NULL);
    pid_t helper = fork();
    if (helper == 0) {
        struct timespec ts = {.tv_sec = 0, .tv_nsec = 200000000L};
        nanosleep(&ts, NULL);
        kill(getppid(), SIGUSR1);
        _exit(0);
    }
    CHECK(run("hang", &c, video, &stop_flag, &r) == FR_ERR_INTERRUPTED);
    CHECK(r.proc.interrupted && !r.proc.timed_out && r.elapsed_ms < 3000);
    int st;
    while (helper > 0 && waitpid(helper, &st, 0) < 0 && errno == EINTR)
        ;
    sa.sa_handler = SIG_DFL;
    sigaction(SIGUSR1, &sa, NULL);
}

/* Read a whole small file into buf; returns length or -1. */
static long slurp(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    ssize_t n = read(fd, buf, cap);
    close(fd);
    return n;
}

static void test_no_overwrite_and_leaks(void)
{
    fr_config c;
    fr_result r;
    base_config(&c, "repeat");

    char before[64], after[64];
    long nb = slurp(video, before, sizeof before);
    struct stat vst0, vst1;
    CHECK(stat(video, &vst0) == 0);

    /* First run; remember its frame's mtime and size. */
    CHECK(run("ok", &c, video, NULL, &r) == FR_OK);
    char first_dir[512], first_frame[700];
    memcpy(first_dir, r.run_dir, sizeof first_dir);
    snprintf(first_frame, sizeof first_frame, "%s/frame_000001.ppm", first_dir);
    struct stat f0, f1;
    CHECK(stat(first_frame, &f0) == 0);

    int fds_before = count_fds();
    char dirs[10][512];
    int ok = 0;
    for (int i = 0; i < 10; i++)
        if (run("ok", &c, video, NULL, &r) == FR_OK)
            memcpy(dirs[ok++], r.run_dir, sizeof dirs[0]);
    CHECK(ok == 10);
    for (int i = 0; i < ok; i++) {
        CHECK(strcmp(dirs[i], first_dir) != 0);
        for (int j = i + 1; j < ok; j++)
            CHECK(strcmp(dirs[i], dirs[j]) != 0);
    }
    CHECK(count_fds() == fds_before);
    int st;
    errno = 0;
    CHECK(waitpid(-1, &st, WNOHANG) == -1 && errno == ECHILD);

    CHECK(stat(first_frame, &f1) == 0);
    CHECK(f0.st_mtim.tv_sec == f1.st_mtim.tv_sec && f0.st_mtim.tv_nsec == f1.st_mtim.tv_nsec &&
          f0.st_size == f1.st_size);

    /* The source video is byte-identical and was never modified. */
    long na = slurp(video, after, sizeof after);
    CHECK(nb > 0 && na == nb && memcmp(before, after, (size_t)nb) == 0);
    CHECK(stat(video, &vst1) == 0 && vst0.st_mtim.tv_sec == vst1.st_mtim.tv_sec &&
          vst0.st_mtim.tv_nsec == vst1.st_mtim.tv_nsec);
}

static void remove_tree(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    char p[1024];
    while (d && (e = readdir(d))) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode))
            remove_tree(p);
        else
            unlink(p);
    }
    if (d)
        closedir(d);
    rmdir(dir);
}

int main(int argc, char **argv)
{
    (void)argc;
    const char *slash = strrchr(argv[0], '/');
    int dlen = slash ? (int)(slash - argv[0]) : 1;
    snprintf(fake, sizeof fake, "%.*s/fakes/fake_ffmpeg", dlen, slash ? argv[0] : ".");
    if (access(fake, X_OK) != 0) {
        perror(fake);
        return 1;
    }
    snprintf(tmpdir, sizeof tmpdir, "/tmp/test_frames_proc_XXXXXX");
    if (!mkdtemp(tmpdir)) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(video, sizeof video, "%s/clip.h264", tmpdir);
    int fd = open(video, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    static const char data[] = "\0\0\0\1fake h264 payload";
    if (fd < 0 || write(fd, data, sizeof data - 1) != (ssize_t)(sizeof data - 1)) {
        perror(video);
        return 1;
    }
    close(fd);

    test_ok();
    test_error_paths();
    test_dirs();
    test_interrupt();
    test_no_overwrite_and_leaks();

    if (!test_failures)
        remove_tree(tmpdir);
    else
        fprintf(stderr, "test_frames_proc: files kept in %s\n", tmpdir);
    TEST_DONE("test_frames_proc");
}
