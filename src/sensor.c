#include "sensor.h"

#include "ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

const char *sensor_name(sensor_kind k)
{
    return k == SENSOR_PIR ? "pir" : "hcsr04";
}

typedef struct {
    const sensor_opts *o;
    int                in_fd, out_fd;
    ipc_reader         in;
    bool               range_on;
    bool               quit;      /* EOF on stdin or broken stdout */
    volatile sig_atomic_t *ext_stop;
    volatile sig_atomic_t stop;   /* what pipeline_run watches */
    uint64_t           next_hb, events;
} sensor_ctx;

static void send_line(sensor_ctx *s, const char *line, int len)
{
    if (len <= 0 || s->quit)
        return;
    const char *p = line;
    size_t n = (size_t)len;
    while (n) {
        ssize_t w = write(s->out_fd, p, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            s->quit = true; /* EPIPE: the parent is gone */
            s->stop = 1;
            return;
        }
        p += w;
        n -= (size_t)w;
    }
}

static void on_event(void *ctx, const event_record *r)
{
    sensor_ctx *s = ctx;
    char line[IPC_LINE_MAX];
    s->events++;
    send_line(s, line, ipc_format_event(line, sizeof line, r));
}

static void read_commands(sensor_ctx *s)
{
    if (s->in_fd < 0)
        return;
    char buf[256];
    for (;;) {
        ssize_t r = read(s->in_fd, buf, sizeof buf);
        if (r > 0) {
            ipc_reader_feed(&s->in, buf, (size_t)r);
            continue;
        }
        if (r == 0) { /* parent closed our stdin: shut down */
            s->quit = true;
            s->stop = 1;
        } else if (errno == EINTR) {
            continue;
        }
        break; /* EAGAIN or EOF */
    }
    char line[IPC_LINE_MAX + 1];
    ipc_msg m;
    while (ipc_reader_next(&s->in, line, sizeof line))
        if (ipc_parse(line, &m) == IPC_RANGE)
            s->range_on = m.range_on;
}

static void on_tick(void *ctx, uint64_t now)
{
    sensor_ctx *s = ctx;
    read_commands(s);
    if (s->ext_stop && *s->ext_stop)
        s->stop = 1;
    if (now >= s->next_hb) {
        s->next_hb = now + s->o->heartbeat_ns;
        char line[IPC_LINE_MAX];
        send_line(s, line, ipc_format_heartbeat(line, sizeof line, now, s->events));
    }
}

static bool range_gate(void *ctx)
{
    return ((sensor_ctx *)ctx)->range_on;
}

int sensor_run(const sensor_opts *o_in, gpio_backend *b, const mono_clock *clk, int in_fd,
               int out_fd, volatile sig_atomic_t *stop)
{
    sensor_opts o = *o_in;
    if (!o.heartbeat_ns)
        o.heartbeat_ns = 1000000000ULL;
    static sensor_ctx s; /* static: the pipeline keeps pointers into it */
    s = (sensor_ctx){.o = &o, .in_fd = in_fd, .out_fd = out_fd, .ext_stop = stop};
    ipc_reader_init(&s.in);
    if (in_fd >= 0)
        fcntl(in_fd, F_SETFL, fcntl(in_fd, F_GETFL) | O_NONBLOCK);

    char line[IPC_LINE_MAX];
    send_line(&s, line, ipc_format_hello(line, sizeof line, sensor_name(o.kind), (long)getpid()));
    s.next_hb = clk->now(clk->ctx) + o.heartbeat_ns;

    pipeline_config cfg = {
        .mode = o.mode,
        .pir_pin = o.pir_pin,
        .poll_interval_ns = o.poll_interval_ns,
        .debounce_ns = o.debounce_ns,
        .duration_ns = o.duration_ns,
        .alert_cm = 0, /* fusion happens in crop_guard */
        .hooks = {.on_event = on_event, .on_tick = on_tick, .ctx = &s},
    };
    if (o.kind == SENSOR_PIR) {
        cfg.range = RANGE_OFF;
    } else {
        cfg.no_pir = true;
        cfg.range = RANGE_EXTERNAL;
        cfg.range_gate = range_gate;
        cfg.range_gate_ctx = &s;
        cfg.range_interval_ns = o.range_interval_ns;
        cfg.max_wait_ns = 10000000ULL; /* react to "range on" within ~10 ms */
    }
    pipeline_stats st;
    int rc = pipeline_run(&cfg, b, clk, NULL, &s.stop, &st);
    if (rc != 0) {
        send_line(&s, line, ipc_format_err(line, sizeof line, "gpio_error",
                                           "GPIO read/write/wait failed"));
        return SENSOR_EXIT_GPIO_ERROR;
    }
    return SENSOR_EXIT_OK;
}
