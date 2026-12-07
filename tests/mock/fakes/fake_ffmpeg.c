/* Test double for ffmpeg, used by test_frames_proc so the extraction process
 * paths can be tested without decoding real video. Behaviour comes from
 * FAKE_FFMPEG_MODE:
 *
 *   ok (default) - write FAKE_FFMPEG_FRAMES (default 3) frames using the
 *                  output pattern, refusing to overwrite (like -n)
 *   exit1        - print an ffmpeg-like error and exit 69
 *   zero         - exit 0 without writing any frame
 *   crash        - die from SIGKILL
 *   hang         - wait for SIGINT, then exit 255
 *   hang_hard    - ignore SIGINT (needs SIGKILL)
 *   badppm       - like ok, but every frame is an unreadable PPM
 *
 * It opens the input read-only and checks that the "-n" and "file:" safety
 * options are present. */
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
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
    nanosleep(&ts, NULL);
}

int main(int argc, char **argv)
{
    const char *mode = getenv("FAKE_FFMPEG_MODE");
    if (!mode || !*mode)
        mode = "ok";
    const char *in = NULL;
    int no_overwrite = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-i") == 0 && i + 1 < argc)
            in = argv[++i];
        else if (strcmp(argv[i], "-n") == 0)
            no_overwrite = 1;
    }
    const char *out = argc > 1 ? argv[argc - 1] : NULL;
    if (!in || !out || strncmp(in, "file:", 5) != 0 || strncmp(out, "file:", 5) != 0 ||
        !no_overwrite) {
        fputs("fake_ffmpeg: missing -i file:..., file: output or -n\n", stderr);
        return 2;
    }
    in += 5;
    out += 5;
    int fd = open(in, O_RDONLY);
    if (fd < 0) {
        perror(in);
        return 1;
    }
    close(fd);

    if (strcmp(mode, "exit1") == 0) {
        fprintf(stderr, "[in#0 @ 0x0] Error opening input: Invalid data found when processing "
                        "input\nError opening input file %s.\n", in);
        return 69;
    }
    if (strcmp(mode, "zero") == 0)
        return 0;
    if (strcmp(mode, "crash") == 0) {
        nap_ms(20);
        raise(SIGKILL);
        return 99;
    }
    if (strcmp(mode, "hang") == 0 || strcmp(mode, "hang_hard") == 0) {
        struct sigaction sa = {.sa_handler = strcmp(mode, "hang") == 0 ? on_int : SIG_IGN};
        sigemptyset(&sa.sa_mask);
        sigaction(SIGINT, &sa, NULL);
        while (!got_int)
            nap_ms(10);
        fputs("Exiting normally, received signal 2.\n", stderr);
        return 255;
    }

    const char *n_env = getenv("FAKE_FFMPEG_FRAMES");
    int n = n_env ? atoi(n_env) : 3;
    for (int i = 1; i <= n; i++) {
        char path[1024];
        snprintf(path, sizeof path, out, i); /* out is ".../frame_%06d.ppm" */
        int ofd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (ofd < 0) {
            perror(path);
            return 1;
        }
        static const char ppm[] = "P6\n2 1\n255\n\x10\x20\x30\x40\x50\x60";
        static const char bad[] = "P6\n2 1\n255\n\x10"; /* truncated pixel data */
        bool broken = strcmp(mode, "badppm") == 0;
        size_t len = broken ? sizeof bad - 1 : sizeof ppm - 1;
        ssize_t w = write(ofd, broken ? bad : ppm, len);
        close(ofd);
        if (w != (ssize_t)len)
            return 1;
    }
    return 0;
}
