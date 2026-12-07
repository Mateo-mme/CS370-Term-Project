/* crop_sensor: one sensor as its own process, started and supervised by
 * crop_guard (slice 3, Mechanism E). Not meant to be run by hand, but it can
 * be: it prints IPC lines (ipc.h) on stdout and reads "range on|off" on stdin.
 *
 *   crop_sensor --sensor=pir|hcsr04 [--mode=irq|poll] [--pir-pin=N]
 *               [--range-ms=N] [--poll-us=N] [--debounce-ms=N] [--chip=PATH] */
#include "gpio_backend.h"
#include "hcsr04.h"
#include "ipc.h"
#include "mono_clock.h"
#include "sensor.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static bool num_opt(const char *arg, const char *name, uint64_t *out, bool *bad)
{
    size_t len = strlen(name);
    if (strncmp(arg, name, len) != 0 || arg[len] != '=')
        return false;
    char *end;
    errno = 0;
    unsigned long long v = strtoull(arg + len + 1, &end, 10);
    if (!arg[len + 1] || arg[len + 1] == '-' || *end || errno)
        *bad = true;
    *out = v;
    return true;
}

int main(int argc, char **argv)
{
    sensor_opts o = {.mode = PIPE_IRQ, .poll_interval_ns = 1000000, .range_interval_ns = 100000000};
    const char *chip = "/dev/gpiochip0";
    bool have_kind = false;
    uint64_t pir_pin = PIN_PIR, range_ms = 100, poll_us = 1000, debounce_ms = 0;
    for (int i = 1; i < argc; i++) {
        bool bad = false;
        if (strcmp(argv[i], "--sensor=pir") == 0)
            o.kind = SENSOR_PIR, have_kind = true;
        else if (strcmp(argv[i], "--sensor=hcsr04") == 0)
            o.kind = SENSOR_HCSR04, have_kind = true;
        else if (strcmp(argv[i], "--mode=irq") == 0)
            o.mode = PIPE_IRQ;
        else if (strcmp(argv[i], "--mode=poll") == 0)
            o.mode = PIPE_POLL;
        else if (strncmp(argv[i], "--chip=", 7) == 0 && argv[i][7])
            chip = argv[i] + 7;
        else if (num_opt(argv[i], "--pir-pin", &pir_pin, &bad) ||
                 num_opt(argv[i], "--range-ms", &range_ms, &bad) ||
                 num_opt(argv[i], "--poll-us", &poll_us, &bad) ||
                 num_opt(argv[i], "--debounce-ms", &debounce_ms, &bad)) {
            if (bad) {
                fprintf(stderr, "crop_sensor: invalid number in %s\n", argv[i]);
                return SENSOR_EXIT_ARGS;
            }
        } else {
            fprintf(stderr, "crop_sensor: unknown option %s\n", argv[i]);
            return SENSOR_EXIT_ARGS;
        }
    }
    if (!have_kind || pir_pin == 0 || pir_pin > 53 || poll_us == 0 ||
        range_ms * 1000000 < HCSR04_MIN_INTERVAL_NS) {
        fprintf(stderr, "usage: crop_sensor --sensor=pir|hcsr04 [--mode=irq|poll] [--pir-pin=N] "
                        "[--range-ms>=60] [--poll-us>0] [--debounce-ms=N] [--chip=PATH]\n");
        return SENSOR_EXIT_ARGS;
    }
    o.pir_pin = (unsigned)pir_pin;
    o.range_interval_ns = range_ms * 1000000;
    o.poll_interval_ns = poll_us * 1000;
    o.debounce_ns = debounce_ms * 1000000;

    /* A broken stdout must be an error return (EPIPE), not a silent death;
     * SIGINT/SIGTERM stop the loop (no SA_RESTART, so waits are interrupted). */
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa = {.sa_handler = on_signal};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    bool edges = o.mode == PIPE_IRQ;
    gpio_backend *b;
    if (o.kind == SENSOR_PIR) {
        const unsigned int in[] = {o.pir_pin};
        b = gpio_libgpiod_open_lines(chip, in, 1, NULL, 0, edges);
    } else {
        const unsigned int in[] = {PIN_ECHO}, out[] = {PIN_TRIG};
        b = gpio_libgpiod_open_lines(chip, in, 1, out, 1, edges);
    }
    if (!b) {
        char line[IPC_LINE_MAX];
        int k = ipc_format_err(line, sizeof line, "gpio_unavailable",
                               "could not request the GPIO lines");
        if (k > 0 && write(STDOUT_FILENO, line, (size_t)k) < 0)
            perror("crop_sensor: stdout");
        return SENSOR_EXIT_GPIO_UNAVAILABLE;
    }
    mono_clock clk = mono_clock_real();
    int rc = sensor_run(&o, b, &clk, STDIN_FILENO, STDOUT_FILENO, &stop_requested);
    b->close(b);
    return rc;
}
