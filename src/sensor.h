/* One sensor as its own process (slice 3, Mechanism E): the loop that
 * crop_sensor runs. It reuses pipeline_run (interrupt-driven by default) with
 * no storage; every event goes to out_fd as an IPC line (ipc.h).
 *
 *   SENSOR_PIR:    owns the PIR line only; reports motion_start/motion_end.
 *   SENSOR_HCSR04: owns TRIG/ECHO only; ranges while the parent has sent
 *                  "range on" (RANGE_EXTERNAL); reports distance readings.
 *
 * Both send "hello" first and a heartbeat every second, read commands from
 * in_fd (non-blocking) and stop when in_fd reaches EOF (the parent is gone),
 * when out_fd breaks (EPIPE), or when *stop is set. */
#ifndef SENSOR_H
#define SENSOR_H

#include "gpio_backend.h"
#include "mono_clock.h"
#include "pipeline.h"

#include <signal.h>
#include <stdint.h>

typedef enum { SENSOR_PIR, SENSOR_HCSR04 } sensor_kind;

/* Exit codes of crop_sensor. */
enum { SENSOR_EXIT_OK = 0, SENSOR_EXIT_ARGS = 2, SENSOR_EXIT_GPIO_UNAVAILABLE = 3,
       SENSOR_EXIT_GPIO_ERROR = 4 };

typedef struct {
    sensor_kind  kind;
    pipe_mode    mode;
    unsigned int pir_pin;           /* 0 = PIN_PIR */
    uint64_t     poll_interval_ns;
    uint64_t     debounce_ns;
    uint64_t     range_interval_ns;
    uint64_t     heartbeat_ns;      /* default 1 s */
    uint64_t     duration_ns;       /* 0 = until stopped (tests use a duration) */
} sensor_opts;

const char *sensor_name(sensor_kind k);

/* Runs the sensor until stopped. Returns a SENSOR_EXIT_* code. */
int sensor_run(const sensor_opts *o, gpio_backend *b, const mono_clock *clk, int in_fd,
               int out_fd, volatile sig_atomic_t *stop);

#endif
