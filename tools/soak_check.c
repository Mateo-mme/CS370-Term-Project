/* crop_soakcheck: checks one soak run directory (slice 4; see docs/soak.md).
 *
 *   crop_soakcheck --dir=data/soak/NAME [--min-duration-s=1200]
 *                  [--heartbeat-s=N] [--resource-s=N] [--horizon-h=48]
 *
 * Reads system.log, events.csv, resources.csv and investigations.csv in the
 * directory, prints one PASS/WARN/FAIL/INFO line per check, and exits 0 if no
 * check failed, 1 otherwise (2 = usage). */
#include "soakcheck.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *slurp(const char *dir, const char *name)
{
    char path[1024];
    if ((size_t)snprintf(path, sizeof path, "%s/%s", dir, name) >= sizeof path)
        return NULL;
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    char *buf = NULL;
    size_t len = 0, cap = 0, r;
    char chunk[65536];
    while ((r = fread(chunk, 1, sizeof chunk, f)) > 0) {
        if (len + r + 1 > cap) {
            cap = (len + r + 1) * 2;
            char *nb = realloc(buf, cap);
            if (!nb) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = nb;
        }
        memcpy(buf + len, chunk, r);
        len += r;
    }
    fclose(f);
    if (!buf)
        buf = calloc(1, 1);
    else
        buf[len] = '\0';
    return buf;
}

static bool num(const char *a, const char *name, double *out, bool *bad)
{
    size_t l = strlen(name);
    if (strncmp(a, name, l) != 0 || a[l] != '=')
        return false;
    char *e;
    errno = 0;
    *out = strtod(a + l + 1, &e);
    if (!a[l + 1] || *e || errno || *out < 0)
        *bad = true;
    return true;
}

int main(int argc, char **argv)
{
    sc_params p;
    sc_params_default(&p);
    const char *dir = NULL;
    for (int i = 1; i < argc; i++) {
        bool bad = false;
        double v;
        if (strncmp(argv[i], "--dir=", 6) == 0 && argv[i][6]) {
            dir = argv[i] + 6;
        } else if (num(argv[i], "--min-duration-s", &v, &bad)) {
            p.min_duration_s = (uint64_t)v;
        } else if (num(argv[i], "--heartbeat-s", &v, &bad)) {
            p.heartbeat_s = (uint64_t)v;
        } else if (num(argv[i], "--resource-s", &v, &bad)) {
            p.resource_s = (uint64_t)v;
        } else if (num(argv[i], "--horizon-h", &v, &bad)) {
            p.horizon_h = v;
        } else {
            bad = true;
        }
        if (bad) {
            fprintf(stderr,
                    "usage: %s --dir=RUN_DIR [--min-duration-s=1200] [--heartbeat-s=N] "
                    "[--resource-s=N] [--horizon-h=48]\n",
                    argv[0]);
            return 2;
        }
    }
    if (!dir) {
        fprintf(stderr, "%s: --dir is required\n", argv[0]);
        return 2;
    }
    char *log = slurp(dir, "system.log");
    char *ev = slurp(dir, "events.csv");
    char *res = slurp(dir, "resources.csv");
    char *inv = slurp(dir, "investigations.csv");
    sc_report r;
    sc_run(&p, log, ev, res, inv, &r);
    printf("soak check: %s\n", dir);
    for (size_t i = 0; i < r.n; i++)
        printf("%-4s  %-15s %s\n", sc_level_name(r.c[i].level), r.c[i].name, r.c[i].detail);
    printf("result: %s (%u fail, %u warn)\n", r.fails ? "FAIL" : "PASS", r.fails, r.warns);
    free(log);
    free(ev);
    free(res);
    free(inv);
    return r.fails ? 1 : 0;
}
