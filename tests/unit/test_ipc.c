/* IPC lines between the sensor processes and crop_guard (slice 3). */
#include "../test_util.h"
#include "ipc.h"

#include <string.h>

static void test_roundtrip(void)
{
    char line[IPC_LINE_MAX];
    ipc_msg m;

    CHECK(ipc_format_hello(line, sizeof line, "pir", 1234) > 0);
    CHECK(strcmp(line, "hello pir pid=1234\n") == 0);
    CHECK(ipc_parse(line, &m) == IPC_HELLO && strcmp(m.sensor, "pir") == 0 && m.pid == 1234);

    event_record r = {.kind = EV_MOTION_START, .t_mono_ns = 5177370194862ULL, .latency_ns = 27344};
    CHECK(ipc_format_event(line, sizeof line, &r) > 0);
    CHECK(strcmp(line, "ev motion_start t=5177370194862 lat=27344\n") == 0);
    CHECK(ipc_parse(line, &m) == IPC_EVENT);
    CHECK(m.ev.kind == EV_MOTION_START && m.ev.t_mono_ns == 5177370194862ULL &&
          m.ev.latency_ns == 27344);

    r = (event_record){.kind = EV_MOTION_END, .t_mono_ns = 7, .latency_ns = -1};
    CHECK(ipc_format_event(line, sizeof line, &r) > 0);
    CHECK(strcmp(line, "ev motion_end t=7 lat=-1\n") == 0);
    CHECK(ipc_parse(line, &m) == IPC_EVENT && m.ev.kind == EV_MOTION_END && m.ev.latency_ns == -1);

    r = (event_record){.kind = EV_DISTANCE, .t_mono_ns = 99, .latency_ns = 20677,
                       .distance_cm = 29.570201, .echo_ok = 1};
    CHECK(ipc_format_event(line, sizeof line, &r) > 0);
    CHECK(strcmp(line, "ev distance t=99 lat=20677 cm=29.570201 ok=1\n") == 0);
    CHECK(ipc_parse(line, &m) == IPC_EVENT && m.ev.kind == EV_DISTANCE);
    CHECK_NEAR(m.ev.distance_cm, 29.570201, 1e-9);
    CHECK(m.ev.echo_ok == 1 && m.ev.latency_ns == 20677);

    /* A timeout reading: negative distance, ok=0. */
    r = (event_record){.kind = EV_DISTANCE, .t_mono_ns = 1, .latency_ns = 0, .distance_cm = -1,
                       .echo_ok = 0};
    CHECK(ipc_format_event(line, sizeof line, &r) > 0);
    CHECK(ipc_parse(line, &m) == IPC_EVENT && m.ev.distance_cm == -1 && m.ev.echo_ok == 0);

    /* Threats are decided in the parent, never sent. */
    r.kind = EV_THREAT;
    CHECK(ipc_format_event(line, sizeof line, &r) == -1);

    CHECK(ipc_format_heartbeat(line, sizeof line, 42, 6) > 0);
    CHECK(strcmp(line, "hb t=42 events=6\n") == 0);
    CHECK(ipc_parse(line, &m) == IPC_HEARTBEAT && m.t_ns == 42 && m.events == 6);

    CHECK(ipc_format_err(line, sizeof line, "gpio_unavailable", "line\nbusy") > 0);
    CHECK(strcmp(line, "err gpio_unavailable line busy\n") == 0); /* stays one line */
    CHECK(ipc_parse(line, &m) == IPC_ERR && strcmp(m.reason, "gpio_unavailable") == 0 &&
          strcmp(m.text, "line busy") == 0);

    CHECK(ipc_format_range(line, sizeof line, true) > 0 && strcmp(line, "range on\n") == 0);
    CHECK(ipc_parse(line, &m) == IPC_RANGE && m.range_on);
    CHECK(ipc_format_range(line, sizeof line, false) > 0);
    CHECK(ipc_parse(line, &m) == IPC_RANGE && !m.range_on);

    /* Too small a buffer: refused, not truncated. */
    char tiny[8];
    CHECK(ipc_format_hello(tiny, sizeof tiny, "hcsr04", 1) == -1);
}

static void test_bad_lines(void)
{
    ipc_msg m;
    const char *bad[] = {
        "",
        "hello",
        "hello pir",
        "hello pir pid=0",
        "hello pir pid=x",
        "ev",
        "ev motion_start",
        "ev motion_start t=5",
        "ev motion_start t=-5 lat=1",
        "ev motion_start t=5x lat=1",
        "ev distance t=1 lat=1",
        "ev distance t=1 lat=1 cm=2",
        "ev distance t=1 lat=1 cm=2 ok=2",
        "ev distance t=1 lat=1 cm=abc ok=1",
        "ev threat t=1 lat=1",
        "ev jump t=1 lat=1",
        "hb",
        "hb t=1",
        "err",
        "range",
        "range maybe",
        "RANGE on",
        "hello pir xpid=5",
        "bogus 1 2 3",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        if (ipc_parse(bad[i], &m) != IPC_BAD) {
            fprintf(stderr, "accepted bad line: '%s'\n", bad[i]);
            test_failures++;
        }
    }
    char longline[IPC_LINE_MAX + 50];
    memset(longline, 'a', sizeof longline - 1);
    longline[sizeof longline - 1] = '\0';
    memcpy(longline, "hb t=1 events=1 ", 16);
    CHECK(ipc_parse(longline, &m) == IPC_BAD);
    /* CR LF is accepted. */
    CHECK(ipc_parse("range on\r\n", &m) == IPC_RANGE && m.range_on);
}

static void test_reader(void)
{
    ipc_reader r;
    char out[IPC_LINE_MAX + 1];
    ipc_reader_init(&r);
    CHECK(!ipc_reader_next(&r, out, sizeof out));

    /* Lines split across reads, several per read. */
    ipc_reader_feed(&r, "hb t=1 ev", 9);
    CHECK(!ipc_reader_next(&r, out, sizeof out));
    ipc_reader_feed(&r, "ents=0\nhb t=2 events=0\nhel", 26);
    CHECK(ipc_reader_next(&r, out, sizeof out) && strcmp(out, "hb t=1 events=0") == 0);
    CHECK(ipc_reader_next(&r, out, sizeof out) && strcmp(out, "hb t=2 events=0") == 0);
    CHECK(!ipc_reader_next(&r, out, sizeof out));
    ipc_reader_feed(&r, "lo pir pid=3\n", 13);
    CHECK(ipc_reader_next(&r, out, sizeof out) && strcmp(out, "hello pir pid=3") == 0);
    CHECK(r.len == 0 && r.dropped == 0);

    /* An over-long line is dropped whole; the next line is intact. */
    char junk[IPC_LINE_MAX + 100];
    memset(junk, 'x', sizeof junk);
    ipc_reader_feed(&r, junk, sizeof junk);
    ipc_reader_feed(&r, "yyy\nhb t=3 events=0\n", 20);
    CHECK(r.dropped == 1);
    CHECK(ipc_reader_next(&r, out, sizeof out) && strcmp(out, "hb t=3 events=0") == 0);
    CHECK(!ipc_reader_next(&r, out, sizeof out));

    /* A line of exactly IPC_LINE_MAX characters is kept. */
    char exact[IPC_LINE_MAX + 1];
    memset(exact, 'e', IPC_LINE_MAX);
    exact[IPC_LINE_MAX] = '\n';
    ipc_reader_feed(&r, exact, sizeof exact);
    CHECK(ipc_reader_next(&r, out, sizeof out) && strlen(out) == IPC_LINE_MAX);
    CHECK(r.dropped == 1);

    /* The caller never takes lines: the buffer fills, the newest partial line
     * is dropped, complete lines are kept. */
    ipc_reader_init(&r);
    char many[200 * 16];
    size_t n = 0;
    for (int i = 0; i < 200; i++)
        n += (size_t)snprintf(many + n, sizeof many - n, "hb t=%03d events\n", i);
    ipc_reader_feed(&r, many, n);
    CHECK(r.len <= sizeof r.buf);
    CHECK(r.dropped >= 1);
    int got = 0;
    while (ipc_reader_next(&r, out, sizeof out)) {
        CHECK(strncmp(out, "hb t=", 5) == 0 && strlen(out) == 15);
        got++;
    }
    CHECK(got >= 60);
}

int main(void)
{
    test_roundtrip();
    test_bad_lines();
    test_reader();
    TEST_DONE("test_ipc");
}
