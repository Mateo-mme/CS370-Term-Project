/* Test double for rpicam-hello / rpicam-vid, used by test_camera_proc so the
 * process-control code can be tested without a camera. Behaviour comes from
 * the FAKE_CAM_MODE environment variable:
 *
 *   --list-cameras: (default) real-looking list | nocam | probe_garbage | probe_fail
 *   recording:      ok (default) | exit1 | busy | crash | hang | hang_hard | empty | garbage
 *
 * Like rpicam-vid it honours "-t <ms>" and "-o <path>", and on SIGINT it
 * finishes the file and exits 0 (except in hang_hard, which ignores SIGINT). */
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t got_int;

static void on_int(int sig)
{
    (void)sig;
    got_int = 1;
}

static void nap_ms(long ms)
{
    struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL); /* EINTR (SIGINT) ends it early, like rpicam-vid */
}

static int write_out(const char *path, const void *data, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        perror(path);
        return 1;
    }
    ssize_t w = n ? write(fd, data, n) : 0;
    close(fd);
    return w == (ssize_t)n ? 0 : 1;
}

static int write_h264(const char *path)
{
    unsigned char buf[1024] = {0, 0, 0, 1, 0x27, 0x64, 0x00, 0x28};
    for (size_t i = 8; i < sizeof buf; i++)
        buf[i] = (unsigned char)(i * 37);
    return write_out(path, buf, sizeof buf);
}

int main(int argc, char **argv)
{
    const char *mode = getenv("FAKE_CAM_MODE");
    if (!mode)
        mode = "";
    const char *out = NULL;
    long t_ms = 5000;
    int list = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--list-cameras") == 0)
            list = 1;
        else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
            out = argv[++i];
        else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc)
            t_ms = atol(argv[++i]);
    }

    if (list) {
        if (strcmp(mode, "nocam") == 0) {
            puts("No cameras available!");
            return 0;
        }
        if (strcmp(mode, "probe_garbage") == 0) {
            puts("something unexpected");
            return 0;
        }
        if (strcmp(mode, "probe_fail") == 0) {
            fputs("ERROR: *** failed to initialise camera manager ***\n", stderr);
            return 1;
        }
        puts("Available cameras\n-----------------\n"
             "0 : ov5647 [2592x1944 10-bit GBRG] (/base/soc/i2c0mux/i2c@1/ov5647@36)\n"
             "    Modes: 'SGBRG10_CSI2P' : 640x480 [62.50 fps - (16, 0)/2560x1920 crop]");
        return 0;
    }

    if (!out) {
        fputs("ERROR: no output file\n", stderr);
        return 2;
    }
    fprintf(stderr, "fake_rpicam: mode=%s t=%ld out=%s\n", *mode ? mode : "ok", t_ms, out);

    if (strcmp(mode, "exit1") == 0) {
        fputs("ERROR: *** failed to start camera ***\n", stderr);
        return 1;
    }
    if (strcmp(mode, "busy") == 0) {
        fputs("ERROR: *** Failed to acquire camera /base/soc/i2c0mux/i2c@1/ov5647@36: "
              "Device or resource busy ***\n", stderr);
        return 255;
    }
    if (strcmp(mode, "crash") == 0) {
        nap_ms(20);
        raise(SIGKILL); /* abnormal death without a core dump */
        return 99;
    }
    if (strcmp(mode, "empty") == 0) {
        nap_ms(t_ms);
        return write_out(out, "", 0);
    }
    if (strcmp(mode, "garbage") == 0) {
        nap_ms(t_ms);
        return write_out(out, "definitely not a video\n", 23);
    }

    struct sigaction sa = {.sa_handler = on_int};
    sigemptyset(&sa.sa_mask);
    if (strcmp(mode, "hang_hard") == 0)
        sa.sa_handler = SIG_IGN;
    sigaction(SIGINT, &sa, NULL);

    if (strcmp(mode, "hang") == 0 || strcmp(mode, "hang_hard") == 0) {
        while (!got_int) /* ignores -t, waits to be told to stop */
            nap_ms(10);
        fputs("fake_rpicam: SIGINT, finishing file\n", stderr);
        return write_h264(out);
    }

    /* ok: write data, record for -t ms (or until SIGINT), exit 0. */
    int rc = write_h264(out);
    nap_ms(t_ms);
    return rc;
}
