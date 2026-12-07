/* Test double for crop_investigate, used by test_investigation so the
 * integration (sensors -> decision -> child process -> unified row) can be
 * tested without a camera. Behaviour comes from FAKE_INV_MODE:
 *
 *   bird (default) - print a full "bird" result, exit 0
 *   nobird         - print a full "no_bird" result, exit 0
 *   slow           - like bird, after FAKE_INV_MS (default 300) ms
 *   camera_fail    - print result.status=camera_error, exit 2
 *   silent         - print nothing, exit 0
 *   crash          - die from SIGKILL
 *   hang           - wait for SIGINT, then print status=interrupted, exit 5
 *   hang_hard      - ignore SIGINT (needs SIGKILL)
 *
 * It echoes its arguments to stderr, so the test can check --clip-s. */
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
    nanosleep(&ts, NULL);
}

static int result(const char *verdict, long n_fg)
{
    printf("result.status=ok\nresult.verdict=%s\nresult.rule=sauvola_fg>=0.04@50%%\n"
           "result.n_frames=6\nresult.n_fg=%ld\nresult.mean_fg=0.050000\n"
           "result.max_fg=0.080000\nresult.video=data/video/fake.h264\n"
           "result.frames_dir=data/frames/fake\n",
           verdict, n_fg);
    return 0;
}

int main(int argc, char **argv)
{
    const char *mode = getenv("FAKE_INV_MODE");
    if (!mode || !*mode)
        mode = "bird";
    fprintf(stderr, "fake_investigate: mode=%s args:", mode);
    for (int i = 1; i < argc; i++)
        fprintf(stderr, " %s", argv[i]);
    fputc('\n', stderr);

    if (strcmp(mode, "bird") == 0)
        return result("bird", 4);
    if (strcmp(mode, "nobird") == 0)
        return result("no_bird", 0);
    if (strcmp(mode, "slow") == 0) {
        const char *ms = getenv("FAKE_INV_MS");
        nap_ms(ms ? atol(ms) : 300);
        return result("bird", 4);
    }
    if (strcmp(mode, "camera_fail") == 0) {
        printf("result.status=camera_error\n");
        return 2;
    }
    if (strcmp(mode, "silent") == 0)
        return 0;
    if (strcmp(mode, "crash") == 0) {
        fflush(NULL);
        raise(SIGKILL);
    }
    if (strcmp(mode, "hang") == 0) {
        struct sigaction sa = {.sa_handler = on_int};
        sigemptyset(&sa.sa_mask);
        sigaction(SIGINT, &sa, NULL);
        while (!got_int)
            nap_ms(10);
        printf("result.status=interrupted\n");
        return 5;
    }
    if (strcmp(mode, "hang_hard") == 0) {
        signal(SIGINT, SIG_IGN);
        for (;;)
            nap_ms(1000);
    }
    fprintf(stderr, "fake_investigate: unknown mode %s\n", mode);
    return 1;
}
