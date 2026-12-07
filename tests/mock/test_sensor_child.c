/* The sensor process loop (slice 3): sensor_run over the scripted gpio_mock,
 * talking IPC lines through real pipes. Checks that each child reports
 * exactly what the single-process pipeline would store for its sensor, obeys
 * "range on/off", and stops on stdin EOF or a broken stdout. */
#include "harness.h"
#include "ipc.h"
#include "sensor.h"

#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define S_NS 1000000000ULL
#define ECHO_DELAY (400 * US)
#define WIDTH_50CM 2915000ULL /* 2.915 ms -> 50.0 cm at 343 m/s */

typedef struct {
    char *out; /* everything the child wrote */
    int   rc;
    int   hello, motion_start, motion_end, distance, hb, err, bad;
    event_record ev[64];
    int   n_ev;
} child_out;

/* Runs sensor_run with stdin = commands (then EOF if close_in), stdout = a pipe
 * read back afterwards. */
static void run_sensor(child_out *o, const sensor_opts *so, gpio_backend *b, const char *commands,
                       bool close_in)
{
    memset(o, 0, sizeof *o);
    int in[2], out[2];
    CHECK(pipe(in) == 0 && pipe(out) == 0);
    if (commands && write(in[1], commands, strlen(commands)) < 0)
        perror("write");
    if (close_in)
        close(in[1]);
    mono_clock clk = gpio_mock_clock(b);
    o->rc = sensor_run(so, b, &clk, in[0], out[1], NULL);
    close(out[1]);
    close(in[0]);
    if (!close_in)
        close(in[1]);
    size_t cap = 1 << 16, len = 0;
    o->out = malloc(cap);
    ssize_t r;
    while (o->out && (r = read(out[0], o->out + len, cap - 1 - len)) > 0) {
        len += (size_t)r;
        if (len == cap - 1) {
            cap *= 2;
            o->out = realloc(o->out, cap);
        }
    }
    close(out[0]);
    if (!o->out)
        return;
    o->out[len] = '\0';
    char *save, *copy = strdup(o->out);
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        ipc_msg m;
        switch (ipc_parse(line, &m)) {
        case IPC_HELLO: o->hello++; break;
        case IPC_HEARTBEAT: o->hb++; break;
        case IPC_ERR: o->err++; break;
        case IPC_EVENT:
            if (o->n_ev < 64)
                o->ev[o->n_ev++] = m.ev;
            o->motion_start += m.ev.kind == EV_MOTION_START;
            o->motion_end += m.ev.kind == EV_MOTION_END;
            o->distance += m.ev.kind == EV_DISTANCE;
            break;
        default: o->bad++; break;
        }
    }
    free(copy);
}

static void test_pir_child(void)
{
    gpio_backend *b = new_mock(20 * US);
    gpio_mock_push_edge(b, PIN_PIR, GPIO_EDGE_RISING, 200 * MS);
    gpio_mock_push_edge(b, PIN_PIR, GPIO_EDGE_FALLING, 1450 * MS);
    gpio_mock_set_echo(b, ECHO_DELAY, WIDTH_50CM); /* would answer, but no TRIG */
    sensor_opts so = {.kind = SENSOR_PIR, .mode = PIPE_IRQ, .duration_ns = 3 * S_NS};
    child_out o;
    run_sensor(&o, &so, b, NULL, false);
    CHECK(o.rc == SENSOR_EXIT_OK && o.bad == 0 && o.err == 0);
    CHECK(o.out && strncmp(o.out, "hello pir pid=", 14) == 0);
    CHECK(o.hello == 1 && o.motion_start == 1 && o.motion_end == 1 && o.distance == 0);
    CHECK(o.hb >= 2 && o.hb <= 4); /* every second of virtual time */
    CHECK(gpio_mock_write_count(b, PIN_TRIG) == 0);
    /* Same timestamps and latency the single-process pipeline would store. */
    CHECK(o.n_ev == 2 && o.ev[0].t_mono_ns == 200 * MS && o.ev[0].latency_ns == 20 * US);
    CHECK(o.ev[1].t_mono_ns == 1450 * MS);
    free(o.out);
    b->close(b);

    /* Same script through pipeline_run (single process): same events. */
    gpio_backend *b2 = new_mock(20 * US);
    gpio_mock_push_edge(b2, PIN_PIR, GPIO_EDGE_RISING, 200 * MS);
    gpio_mock_push_edge(b2, PIN_PIR, GPIO_EDGE_FALLING, 1450 * MS);
    pipeline_config cfg = {.mode = PIPE_IRQ, .range = RANGE_OFF, .duration_ns = 3 * S_NS};
    run_result r;
    run_cfg(&r, b2, &cfg, NULL);
    CHECK(r.rc == 0 && r.stats.events == 2);
    CHECK(r.csv && strstr(r.csv, "\n200000000,") && strstr(r.csv, ",motion_start,,,20000\n"));
    CHECK(r.csv && strstr(r.csv, "\n1450000000,") && strstr(r.csv, ",motion_end,"));
    finish(&r);
}

static void test_hcsr04_child_gated(void)
{
    /* "range on": readings every 100 ms; PIR edges are never looked at. */
    gpio_backend *b = new_mock(0);
    gpio_mock_set_echo(b, ECHO_DELAY, WIDTH_50CM);
    gpio_mock_push_edge(b, PIN_PIR, GPIO_EDGE_RISING, 100 * MS);
    sensor_opts so = {.kind = SENSOR_HCSR04, .mode = PIPE_IRQ, .range_interval_ns = 100 * MS,
                      .duration_ns = 1 * S_NS};
    child_out o;
    run_sensor(&o, &so, b, "range on\n", false);
    CHECK(o.rc == SENSOR_EXIT_OK && o.bad == 0);
    CHECK(o.out && strncmp(o.out, "hello hcsr04 pid=", 17) == 0);
    CHECK(o.motion_start == 0 && o.motion_end == 0);
    CHECK(o.distance >= 8 && o.distance <= 11);
    CHECK(o.n_ev > 0 && o.ev[0].echo_ok == 1);
    CHECK_NEAR(o.ev[0].distance_cm, 50.0, 0.1);
    free(o.out);
    b->close(b);

    /* No command: no ranging at all. */
    b = new_mock(0);
    gpio_mock_set_echo(b, ECHO_DELAY, WIDTH_50CM);
    run_sensor(&o, &so, b, NULL, false);
    CHECK(o.distance == 0 && gpio_mock_write_count(b, PIN_TRIG) == 0 && o.hello == 1);
    free(o.out);
    b->close(b);

    /* "range on" then "range off" in one read: the last one wins. */
    b = new_mock(0);
    gpio_mock_set_echo(b, ECHO_DELAY, WIDTH_50CM);
    run_sensor(&o, &so, b, "range on\nrange off\nnonsense\n", false);
    CHECK(o.distance == 0);
    free(o.out);
    b->close(b);
}

static void test_hcsr04_no_echo(void)
{
    /* Unplugged sensor: timeouts are reported (ok=0, negative cm), so the
     * parent's monitor can raise the hcsr04 fault. */
    gpio_backend *b = new_mock(0);
    sensor_opts so = {.kind = SENSOR_HCSR04, .mode = PIPE_IRQ, .range_interval_ns = 100 * MS,
                      .duration_ns = 1 * S_NS};
    child_out o;
    run_sensor(&o, &so, b, "range on\n", false);
    CHECK(o.distance >= 8);
    CHECK(o.n_ev > 0 && o.ev[0].echo_ok == 0 && o.ev[0].distance_cm < 0);
    free(o.out);
    b->close(b);
}

static void test_stops_on_eof(void)
{
    /* stdin closed (the parent is gone): stops at the first tick, long before
     * the 1-hour duration. */
    gpio_backend *b = new_mock(0);
    sensor_opts so = {.kind = SENSOR_PIR, .mode = PIPE_IRQ, .duration_ns = 3600 * S_NS};
    child_out o;
    run_sensor(&o, &so, b, NULL, true);
    CHECK(o.rc == SENSOR_EXIT_OK && o.hello == 1);
    CHECK(gpio_mock_now(b) < 1 * S_NS);
    free(o.out);
    b->close(b);

    /* Commands, then EOF: still handled before stopping. */
    b = new_mock(0);
    so.kind = SENSOR_HCSR04;
    run_sensor(&o, &so, b, "range on\n", true);
    CHECK(o.rc == SENSOR_EXIT_OK && gpio_mock_now(b) < 1 * S_NS);
    free(o.out);
    b->close(b);

    /* poll mode stops the same way. */
    b = new_mock(0);
    so = (sensor_opts){.kind = SENSOR_PIR, .mode = PIPE_POLL, .poll_interval_ns = 1 * MS,
                       .duration_ns = 3600 * S_NS};
    run_sensor(&o, &so, b, NULL, true);
    CHECK(o.rc == SENSOR_EXIT_OK && gpio_mock_now(b) < 1 * S_NS);
    free(o.out);
    b->close(b);
}

static void test_stops_on_broken_stdout(void)
{
    gpio_backend *b = new_mock(0);
    int in[2], out[2];
    CHECK(pipe(in) == 0 && pipe(out) == 0);
    close(out[0]); /* nobody reads: the first write fails with EPIPE */
    sensor_opts so = {.kind = SENSOR_PIR, .mode = PIPE_IRQ, .duration_ns = 3600 * S_NS};
    mono_clock clk = gpio_mock_clock(b);
    int rc = sensor_run(&so, b, &clk, in[0], out[1], NULL);
    CHECK(rc == SENSOR_EXIT_OK && gpio_mock_now(b) < 1 * S_NS);
    close(in[0]);
    close(in[1]);
    close(out[1]);
    b->close(b);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN); /* as crop_sensor does */
    test_pir_child();
    test_hcsr04_child_gated();
    test_hcsr04_no_echo();
    test_stops_on_eof();
    test_stops_on_broken_stdout();
    TEST_DONE("test_sensor_child");
}
