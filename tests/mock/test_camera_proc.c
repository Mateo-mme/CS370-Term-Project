/* Mocked process: camera availability check and recording driven through the
 * real fork/exec/waitpid code, but against fake_rpicam instead of the camera.
 * Covers every failure the component must detect, the watchdog (SIGINT, then
 * SIGKILL), Ctrl-C forwarding, and 20 repeated recordings without leaking
 * file descriptors or child processes. */
#include "../test_util.h"
#include "camera_run.h"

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

static void base_config(cam_config *c)
{
    cam_config_default(c);
    c->vid_bin = fake;
    c->probe_bin = fake;
    c->dir = tmpdir;
    c->start_slack_ms = 300; /* short watchdog so the hang tests run fast */
    c->stop_grace_ms = 300;
}

static cam_status check_mode(const char *mode, cam_config *c, cam_result *r)
{
    setenv("FAKE_CAM_MODE", mode, 1);
    return cam_check_available(c, r);
}

static cam_status record_mode(const char *mode, unsigned ms, cam_config *c,
                              volatile sig_atomic_t *stop, cam_result *r)
{
    setenv("FAKE_CAM_MODE", mode, 1);
    return cam_record(c, ms, stop, r);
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

static void test_check(void)
{
    cam_config c;
    cam_result r;
    base_config(&c);

    CHECK(check_mode("", &c, &r) == CAM_OK);
    CHECK(strstr(r.detail, "ov5647") != NULL);

    CHECK(check_mode("nocam", &c, &r) == CAM_ERR_NO_CAMERA);
    CHECK(check_mode("probe_garbage", &c, &r) == CAM_ERR_PROBE);
    CHECK(check_mode("probe_fail", &c, &r) == CAM_ERR_PROBE);
    CHECK(strstr(r.detail, "ERROR") != NULL);

    c.camera = 1; /* the fake lists only camera 0 */
    CHECK(check_mode("", &c, &r) == CAM_ERR_NO_CAMERA);
    c.camera = 0;

    c.probe_bin = "/nonexistent/rpicam-hello";
    CHECK(check_mode("", &c, &r) == CAM_ERR_NO_UTILITY && r.err == ENOENT);
    c.probe_bin = "no-such-camera-utility-on-path";
    CHECK(check_mode("", &c, &r) == CAM_ERR_NO_UTILITY && r.err == ENOENT);

    char noexec[160];
    snprintf(noexec, sizeof noexec, "%s/not_executable", tmpdir);
    int fd = open(noexec, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    if (fd >= 0)
        close(fd);
    c.probe_bin = noexec;
    CHECK(check_mode("", &c, &r) == CAM_ERR_NO_UTILITY && r.err == EACCES);
    unlink(noexec);
}

static void test_record_ok(void)
{
    cam_config c;
    cam_result r;
    base_config(&c);
    CHECK(record_mode("ok", 100, &c, NULL, &r) == CAM_OK);
    CHECK(exists(r.path) && r.bytes == 1024);
    CHECK(strstr(r.path, "/cam_") != NULL && strstr(r.path, ".h264") != NULL);
    CHECK(strstr(r.path, ".part") == NULL);
    char part[600];
    snprintf(part, sizeof part, "%s.part", r.path);
    CHECK(!exists(part));
    CHECK(exists(r.log_path));
    CHECK(r.proc.exited && r.proc.exit_code == 0 && !r.proc.timed_out);
    CHECK(r.elapsed_ms >= 100 && r.elapsed_ms < 2000);
}

static void test_record_failures(void)
{
    cam_config c;
    cam_result r;
    base_config(&c);

    CHECK(record_mode("exit1", 100, &c, NULL, &r) == CAM_ERR_EXIT);
    CHECK(r.proc.exit_code == 1 && strstr(r.detail, "failed to start camera") != NULL);

    CHECK(record_mode("busy", 100, &c, NULL, &r) == CAM_ERR_EXIT);
    CHECK(r.proc.exit_code == 255 && strstr(r.detail, "busy") != NULL);

    CHECK(record_mode("crash", 100, &c, NULL, &r) == CAM_ERR_SIGNAL);
    CHECK(r.proc.signaled && r.proc.term_sig == SIGKILL && !r.proc.killed);

    CHECK(record_mode("empty", 50, &c, NULL, &r) == CAM_ERR_EMPTY);
    CHECK(r.path[0] == '\0'); /* empty .part removed */
    CHECK(exists(r.log_path));  /* log kept for diagnosis */

    CHECK(record_mode("garbage", 50, &c, NULL, &r) == CAM_ERR_INVALID);
    CHECK(exists(r.path) && strstr(r.path, ".part") != NULL); /* kept for inspection */

    /* Ignores -t, but stops on SIGINT from the watchdog. */
    CHECK(record_mode("hang", 100, &c, NULL, &r) == CAM_ERR_TIMEOUT);
    CHECK(r.proc.timed_out && !r.proc.killed && r.proc.exited);
    CHECK(r.elapsed_ms >= 400);

    /* Ignores SIGINT too: needs SIGKILL. */
    CHECK(record_mode("hang_hard", 100, &c, NULL, &r) == CAM_ERR_TIMEOUT);
    CHECK(r.proc.timed_out && r.proc.killed && r.proc.signaled && r.proc.term_sig == SIGKILL);
    CHECK(r.elapsed_ms >= 700 && r.elapsed_ms < 3000);

    c.vid_bin = "/nonexistent/rpicam-vid";
    CHECK(record_mode("ok", 100, &c, NULL, &r) == CAM_ERR_NO_UTILITY && r.err == ENOENT);
    CHECK(r.path[0] == '\0' && r.log_path[0] == '\0'); /* nothing left behind */
}

static void test_dir_failures(void)
{
    cam_config c;
    cam_result r;
    base_config(&c);
    char dir[160];
    snprintf(dir, sizeof dir, "%s/missing", tmpdir);
    c.dir = dir;
    CHECK(record_mode("ok", 50, &c, NULL, &r) == CAM_ERR_DIR_MISSING && r.err == ENOENT);
    c.make_dir = true;
    CHECK(record_mode("ok", 50, &c, NULL, &r) == CAM_OK && exists(r.path));
    unlink(r.path);
    unlink(r.log_path);
    rmdir(dir);

    if (geteuid() != 0) {
        snprintf(dir, sizeof dir, "%s/readonly", tmpdir);
        CHECK(mkdir(dir, 0555) == 0);
        c.dir = dir;
        c.make_dir = false;
        CHECK(record_mode("ok", 50, &c, NULL, &r) == CAM_ERR_DIR_UNWRITABLE && r.err == EACCES);
        rmdir(dir);
    }

    base_config(&c);
    CHECK(record_mode("ok", 0, &c, NULL, &r) == CAM_ERR_ARGS);
}

/* SIGUSR1 sets the stop flag in this test, as SIGINT does in crop_cam. */
static volatile sig_atomic_t stop_flag;

static void on_usr1(int sig)
{
    (void)sig;
    stop_flag = 1;
}

static void test_interrupt(void)
{
    cam_config c;
    cam_result r;
    base_config(&c);
    c.start_slack_ms = 10000; /* the stop flag, not the watchdog, must end it */

    stop_flag = 1;
    CHECK(record_mode("ok", 100, &c, &stop_flag, &r) == CAM_ERR_INTERRUPTED); /* before start */

    /* Stop while recording: the child must be told and the partial file kept. */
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
    CHECK(helper > 0);

    CHECK(record_mode("hang", 100, &c, &stop_flag, &r) == CAM_ERR_INTERRUPTED);
    CHECK(r.proc.interrupted && !r.proc.timed_out && !r.proc.killed);
    CHECK(r.elapsed_ms >= 150 && r.elapsed_ms < 2000);
    CHECK(exists(r.path) && strstr(r.path, ".part") != NULL && r.bytes == 1024);
    int st;
    while (helper > 0 && waitpid(helper, &st, 0) < 0 && errno == EINTR)
        ;
    sa.sa_handler = SIG_DFL;
    sigaction(SIGUSR1, &sa, NULL);
}

static void test_repeat(void)
{
    cam_config c;
    cam_result r;
    base_config(&c);
    char dir[160];
    snprintf(dir, sizeof dir, "%s/repeat", tmpdir);
    c.dir = dir;
    c.make_dir = true;

    int fds_before = count_fds();
    char paths[20][512], logs[20][512];
    int ok = 0;
    for (int i = 0; i < 20; i++) {
        if (record_mode("ok", 10, &c, NULL, &r) == CAM_OK) {
            memcpy(paths[ok], r.path, sizeof paths[ok]);
            memcpy(logs[ok], r.log_path, sizeof logs[ok]);
            ok++;
        }
    }
    CHECK(ok == 20);
    for (int i = 0; i < ok; i++)
        for (int j = i + 1; j < ok; j++)
            CHECK(strcmp(paths[i], paths[j]) != 0);
    CHECK(count_fds() == fds_before);

    int st;
    errno = 0;
    CHECK(waitpid(-1, &st, WNOHANG) == -1 && errno == ECHILD); /* no zombies, no children */

    for (int i = 0; i < ok; i++) {
        unlink(paths[i]);
        unlink(logs[i]);
    }
    rmdir(dir);
}

int main(int argc, char **argv)
{
    (void)argc;
    /* fake_rpicam is built next to this test: <dir>/fakes/fake_rpicam. */
    const char *slash = strrchr(argv[0], '/');
    int dlen = slash ? (int)(slash - argv[0]) : 1;
    snprintf(fake, sizeof fake, "%.*s/fakes/fake_rpicam", dlen, slash ? argv[0] : ".");
    if (access(fake, X_OK) != 0) {
        perror(fake);
        return 1;
    }
    snprintf(tmpdir, sizeof tmpdir, "/tmp/test_camera_proc_XXXXXX");
    if (!mkdtemp(tmpdir)) {
        perror("mkdtemp");
        return 1;
    }

    test_check();
    test_record_ok();
    test_record_failures();
    test_dir_failures();
    test_interrupt();
    test_repeat();

    if (!test_failures) {
        DIR *d = opendir(tmpdir);
        struct dirent *e;
        char p[600];
        while (d && (e = readdir(d))) {
            if (e->d_name[0] == '.')
                continue;
            snprintf(p, sizeof p, "%s/%s", tmpdir, e->d_name);
            unlink(p);
        }
        if (d)
            closedir(d);
        rmdir(tmpdir);
    } else {
        fprintf(stderr, "test_camera_proc: files kept in %s\n", tmpdir);
    }
    TEST_DONE("test_camera_proc");
}
