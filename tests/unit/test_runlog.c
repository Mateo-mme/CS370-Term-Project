/* Software-only: system log line format and append-only writes (runlog.c). */
#include "../test_util.h"
#include "runlog.h"

#include <string.h>

static const struct timespec T0 = {.tv_sec = 1796659200, .tv_nsec = 123456000}; /* 2026-12-07T16:00:00.123456Z */

static void test_format(void)
{
    runlog_line ln;
    runlog_begin(&ln, T0, "info", "investigation");
    runlog_u64(&ln, "event_id", 12);
    runlog_u64(&ln, "pir", 1);
    runlog_dbl(&ln, "distance_cm", 45.2, 1);
    runlog_str(&ln, "classification", "bird");
    runlog_str(&ln, "video", "event_12.h264");
    runlog_i64(&ln, "delta", -3);
    CHECK(strcmp(runlog_finish(&ln),
                 "2026-12-07T16:00:00.123456Z level=info event=investigation event_id=12 pir=1 "
                 "distance_cm=45.2 classification=bird video=event_12.h264 delta=-3\n") == 0);
}

static void test_quoting(void)
{
    runlog_line ln;
    runlog_begin(&ln, T0, "warn", "x");
    runlog_str(&ln, "a", "two words");
    runlog_str(&ln, "b", "");
    runlog_str(&ln, "c", "k=v");
    runlog_str(&ln, "d", "say \"hi\"\\");
    runlog_str(&ln, "e", "line1\nline2\t\x01");
    runlog_str(&ln, "f", NULL);
    runlog_str(&ln, "g", "data/video/cam,1.h264");
    const char *s = runlog_finish(&ln);
    CHECK(strstr(s, " a=\"two words\"") != NULL);
    CHECK(strstr(s, " b=\"\"") != NULL);
    CHECK(strstr(s, " c=\"k=v\"") != NULL);
    CHECK(strstr(s, " d=\"say \\\"hi\\\"\\\\\"") != NULL);
    CHECK(strstr(s, " e=\"line1\\nline2\\t\\x01\"") != NULL);
    CHECK(strstr(s, " f=\"\"") != NULL);
    CHECK(strstr(s, " g=data/video/cam,1.h264") != NULL); /* commas need no quoting */
    /* Exactly one newline, at the end. */
    CHECK(strchr(s, '\n') == s + strlen(s) - 1);
    CHECK(ln.level == 1);
}

static void test_truncation(void)
{
    runlog_line ln;
    runlog_begin(&ln, T0, "info", "big");
    char big[1500];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    for (int i = 0; i < 5; i++)
        runlog_str(&ln, "v", big);
    runlog_u64(&ln, "after", 1);
    const char *s = runlog_finish(&ln);
    size_t len = strlen(s);
    CHECK(len < RUNLOG_LINE_MAX);
    CHECK(len > 14 && strcmp(s + len - 13, " truncated=1\n") == 0);
    CHECK(strstr(s, "after=") == NULL);
    /* Fields are whole or absent: every v= value is 1499 x's. */
    int fields = 0;
    for (const char *p = s; (p = strstr(p, " v=")); p += 3) {
        fields++;
        CHECK(strspn(p + 3, "x") == 1499);
    }
    CHECK(fields == 2);
}

static void test_file(void)
{
    char path[128];
    CHECK(make_temp_file(path, sizeof path, "runlog") == 0);
    runlog l;
    CHECK(runlog_open(&l, path) == 0);
    runlog_line ln;
    runlog_begin(&ln, T0, "info", "startup");
    CHECK(runlog_commit(&l, &ln) == 0);
    runlog_close(&l);
    /* Reopen appends; nothing is truncated. */
    CHECK(runlog_open(&l, path) == 0);
    runlog_begin(&ln, T0, "info", "shutdown");
    CHECK(runlog_commit(&l, &ln) == 0);
    CHECK(l.lines == 1 && l.write_errors == 0);
    runlog_close(&l);
    char *s = read_file(path);
    CHECK(s && strcmp(s, "2026-12-07T16:00:00.123456Z level=info event=startup\n"
                         "2026-12-07T16:00:00.123456Z level=info event=shutdown\n") == 0);
    free(s);
    unlink(path);
    /* A closed log reports the failure. */
    runlog_begin(&ln, T0, "info", "x");
    CHECK(runlog_commit(&l, &ln) == -1 && l.write_errors == 1);
    CHECK(runlog_open(&l, "build/tests/no_such_dir/x.log") == -1);
}

int main(void)
{
    test_format();
    test_quoting();
    test_truncation();
    test_file();
    TEST_DONE("test_runlog");
}
