/* Stand-in for crop_sensor in the supervision tests (tests/mock/test_supervise.c).
 * Speaks the real IPC protocol (src/ipc.h). Behaviour per sensor from the
 * environment: FAKE_SENSOR_PIR / FAKE_SENSOR_HCSR04 =
 *   emit        hello; heartbeat every 100 ms; until stdin EOF.
 *               pir: motion_start at 300 ms, motion_end at 900 ms (once per process).
 *               hcsr04: a distance reading (50 cm, ok) every 100 ms while "range on".
 *   crash_once  like emit, but the first process (marker file
 *               $FAKE_SENSOR_DIR/<sensor>.crashed absent) exits 1 after 400 ms.
 *   crash       hello, then exit 1 after 100 ms (every time).
 *   hang        hello, then nothing at all (sleeps, ignores stdin).
 *   gpio_busy   "err gpio_unavailable ...", exit 3 (like a busy line).
 *   silent      no hello, no output; exits on stdin EOF.
 *   noecho      like emit, but every hcsr04 reading is a timeout (cm=-1 ok=0),
 *               as with an unplugged sensor.
 * Times are CLOCK_MONOTONIC, as in the real sensor. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static unsigned long long now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000000000ULL + (unsigned long long)t.tv_nsec;
}

static void say(const char *fmt, unsigned long long a, unsigned long long b)
{
    char line[256];
    int k = snprintf(line, sizeof line, fmt, a, b);
    if (k > 0 && write(STDOUT_FILENO, line, (size_t)k) < 0)
        _exit(0); /* parent gone */
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    const char *sensor = NULL;
    for (int i = 1; i < argc; i++)
        if (strncmp(argv[i], "--sensor=", 9) == 0)
            sensor = argv[i] + 9;
    if (!sensor)
        return 2;
    bool pir = strcmp(sensor, "pir") == 0;
    const char *mode = getenv(pir ? "FAKE_SENSOR_PIR" : "FAKE_SENSOR_HCSR04");
    if (!mode)
        mode = "emit";

    if (strcmp(mode, "gpio_busy") == 0) {
        const char *e = "err gpio_unavailable could not request the GPIO lines\n";
        if (write(STDOUT_FILENO, e, strlen(e)) < 0)
            return 3;
        return 3;
    }
    bool crash_now = strcmp(mode, "crash") == 0;
    if (strcmp(mode, "crash_once") == 0) {
        const char *dir = getenv("FAKE_SENSOR_DIR");
        char marker[512];
        snprintf(marker, sizeof marker, "%s/%s.crashed", dir ? dir : ".", sensor);
        int fd = open(marker, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd >= 0) { /* first process: crash later */
            close(fd);
            crash_now = true;
        }
    }
    bool silent = strcmp(mode, "silent") == 0;
    bool noecho = strcmp(mode, "noecho") == 0;
    if (!silent) {
        char line[128];
        int k = snprintf(line, sizeof line, "hello %s pid=%ld\n", sensor, (long)getpid());
        if (k > 0 && write(STDOUT_FILENO, line, (size_t)k) < 0)
            return 0;
    }

    unsigned long long t0 = now_ns();
    if (strcmp(mode, "hang") == 0) {
        for (;;)
            pause();
    }
    fcntl(STDIN_FILENO, F_SETFL, fcntl(STDIN_FILENO, F_GETFL) | O_NONBLOCK);
    bool range_on = false, started = false, ended = false;
    unsigned long long next_hb = t0, next_dist = t0;
    char in[256];
    size_t in_len = 0;
    for (;;) {
        unsigned long long t = now_ns(), ms = (t - t0) / 1000000ULL;
        if (crash_now && ms >= (strcmp(mode, "crash") == 0 ? 100 : 400))
            return 1;
        /* stdin: commands, EOF = parent gone */
        ssize_t r = read(STDIN_FILENO, in + in_len, sizeof in - 1 - in_len);
        if (r == 0)
            return 0;
        if (r > 0) {
            in_len += (size_t)r;
            in[in_len] = '\0';
            char *nl;
            while ((nl = strchr(in, '\n'))) {
                *nl = '\0';
                if (strcmp(in, "range on") == 0)
                    range_on = true;
                else if (strcmp(in, "range off") == 0)
                    range_on = false;
                size_t used = (size_t)(nl - in) + 1;
                memmove(in, nl + 1, in_len - used + 1);
                in_len -= used;
            }
            if (in_len == sizeof in - 1)
                in_len = 0;
        }
        if (!silent) {
            if (pir && !started && ms >= 300) {
                started = true;
                say("ev motion_start t=%llu lat=%llu\n", t, 1000);
            }
            if (pir && started && !ended && ms >= 900) {
                ended = true;
                say("ev motion_end t=%llu lat=%llu\n", t, 1000);
            }
            if (!pir && range_on && t >= next_dist) {
                next_dist = t + 100000000ULL;
                if (noecho)
                    say("ev distance t=%llu lat=%llu cm=-1.000000 ok=0\n", t, 0);
                else
                    say("ev distance t=%llu lat=%llu cm=50.000000 ok=1\n", t, 2000);
            }
            if (t >= next_hb) {
                next_hb = t + 100000000ULL;
                say("hb t=%llu events=%llu\n", t, 0);
            }
        }
        struct pollfd p = {.fd = STDIN_FILENO, .events = POLLIN};
        poll(&p, 1, 10);
    }
}
