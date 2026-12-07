/* crop_features: compute visual features of extracted frames (Phase 8, slice 2).
 * One CSV row per frame on stdout (or one row per region with --regions).
 * No classification. Exit status 0 if every frame succeeded, otherwise the
 * fx_status number of the last failure. */
#include "imgfeat.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_BG_FRAMES 20

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [options] FRAME.ppm [FRAME.ppm...]\n"
            "  --mask=otsu|sauvola|knn  foreground mask (default sauvola; knn if --bg-dir)\n"
            "  --bg-dir=DIR        build the KNN background model from DIR/frame_*.ppm\n"
            "                      (empty scene, same fixed camera; first %d frames)\n"
            "  --min-area=N        ignore regions smaller than N pixels (default 30)\n"
            "  --regions           print one row per region instead of one per frame\n",
            prog, MAX_BG_FRAMES);
}

static bool parse_uint_opt(const char *arg, const char *name, unsigned long *out, bool *bad)
{
    size_t len = strlen(name);
    if (strncmp(arg, name, len) != 0 || arg[len] != '=')
        return false;
    const char *val = arg + len + 1;
    char *end;
    errno = 0;
    *out = strtoul(val, &end, 10);
    if (*val == '\0' || *val == '-' || *end != '\0' || errno || *out > 0xFFFFFFFFul)
        *bad = true;
    return true;
}

/* Prints s as a CSV field, quoted if needed. */
static void csv_field(const char *s)
{
    if (!strpbrk(s, ",\"\n\r")) {
        fputs(s, stdout);
        return;
    }
    putchar('"');
    for (; *s; s++) {
        if (*s == '"')
            putchar('"');
        putchar(*s);
    }
    putchar('"');
}

static const char *mask_name(fx_mask_mode m)
{
    return m == FX_MASK_OTSU ? "otsu" : m == FX_MASK_KNN ? "knn" : "sauvola";
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Loads up to MAX_BG_FRAMES DIR/frame_*.ppm (sorted) into m. */
static fx_status build_background(const char *dir, fx_bgmodel *m)
{
    *m = (fx_bgmodel){0};
    DIR *d = opendir(dir);
    if (!d) {
        fprintf(stderr, "crop_features: --bg-dir %s: %s\n", dir, strerror(errno));
        return FX_ERR_OPEN;
    }
    char *names[MAX_BG_FRAMES];
    size_t n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < MAX_BG_FRAMES) {
        size_t len = strlen(e->d_name);
        if (strncmp(e->d_name, "frame_", 6) != 0 || len < 5 ||
            strcmp(e->d_name + len - 4, ".ppm") != 0)
            continue;
        size_t need = strlen(dir) + 1 + len + 1;
        names[n] = malloc(need);
        if (!names[n])
            break;
        snprintf(names[n], need, "%s/%s", dir, e->d_name);
        n++;
    }
    closedir(d);
    if (n == 0) {
        fprintf(stderr, "crop_features: --bg-dir %s: no frame_*.ppm files\n", dir);
        return FX_ERR_OPEN;
    }
    qsort(names, n, sizeof names[0], cmp_str);

    fx_status s = FX_OK;
    for (size_t i = 0; i < n && s == FX_OK; i++) {
        fx_image img;
        int err;
        s = fx_load_ppm(names[i], &img, &err);
        if (s == FX_OK && !m->samples)
            s = fx_bg_init(m, img.w, img.h, (uint32_t)n);
        if (s == FX_OK)
            s = fx_bg_add(m, &img);
        if (s != FX_OK)
            fprintf(stderr, "crop_features: background %s: %s%s%s\n", names[i], fx_status_str(s),
                    err ? ": " : "", err ? strerror(err) : "");
        fx_image_free(&img);
    }
    for (size_t i = 0; i < n; i++)
        free(names[i]);
    if (s != FX_OK)
        fx_bg_free(m);
    else
        fprintf(stderr, "crop_features: background model: %u frame(s) of %ux%u from %s\n",
                m->filled, m->w, m->h, dir);
    return s;
}

static double ms_since(const struct timespec *t0)
{
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (t1.tv_sec - t0->tv_sec) * 1e3 + (t1.tv_nsec - t0->tv_nsec) / 1e6;
}

static void print_frame_header(void)
{
    printf("path,status,w,h,mean_y,sd_y,min_y,p05_y,p50_y,p95_y,max_y,dark_frac,bright_frac,"
           "mean_r,mean_g,mean_b,mean_sat,colorful_frac");
    for (int k = 0; k < FX_HUE_BINS; k++)
        printf(",hue%02d", k * 30);
    printf(",edge_mean,edge_frac,mask,otsu_t,fg_frac,n_regions,"
           "r1_area,r1_aspect,r1_fill,r1_compactness,ms\n");
}

static void print_frame_row(const char *path, fx_status s, const fx_features *f, double ms)
{
    csv_field(path);
    putchar(',');
    csv_field(s == FX_OK ? "ok" : fx_status_str(s)); /* messages may contain commas */
    if (s != FX_OK) {
        /* keep the column count: empty fields */
        for (int k = 0; k < 16 + FX_HUE_BINS + 11; k++)
            putchar(',');
        putchar('\n');
        return;
    }
    const fx_brightness *b = &f->bright;
    const fx_color *c = &f->color;
    printf(",%u,%u,%.2f,%.2f,%u,%u,%u,%u,%u,%.4f,%.4f,%.2f,%.2f,%.2f,%.4f,%.4f", f->w, f->h,
           b->mean, b->stddev, b->min, b->p05, b->p50, b->p95, b->max, b->dark_frac,
           b->bright_frac, c->mean_r, c->mean_g, c->mean_b, c->mean_sat, c->colorful_frac);
    for (int k = 0; k < FX_HUE_BINS; k++)
        printf(",%.4f", c->hue_frac[k]);
    printf(",%.2f,%.4f,%s,%d,%.4f,%u", f->edges.mean_mag, f->edges.edge_frac,
           mask_name(f->mask_mode), f->otsu_threshold, f->fg_frac, f->n_regions);
    if (f->n_kept) {
        const fx_region *r = &f->regions[0];
        printf(",%u,%.3f,%.3f,%.3f", r->area, r->aspect, r->fill, r->compactness);
    } else {
        printf(",,,,");
    }
    printf(",%.1f\n", ms);
}

static void print_region_rows(const char *path, const fx_features *f)
{
    for (uint32_t k = 0; k < f->n_kept; k++) {
        const fx_region *r = &f->regions[k];
        csv_field(path);
        printf(",%s,%u,%u,%u,%u,%u,%u,%u,%.1f,%.1f,%.3f,%.3f,%.3f,%.1f,%.4f\n",
               mask_name(f->mask_mode), k + 1, r->area, r->perimeter, r->x0, r->y0, r->x1,
               r->y1, r->cx, r->cy, r->fill, r->aspect, r->compactness, r->mean_y, r->mean_sat);
    }
}

int main(int argc, char **argv)
{
    fx_params p;
    fx_params_default(&p);
    const char *bg_dir = NULL;
    bool regions = false, mask_given = false;
    int first = argc;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        bool bad = false;
        unsigned long v;
        if (strcmp(a, "--") == 0) {
            first = i + 1;
            break;
        }
        if (strncmp(a, "--", 2) != 0) {
            first = i;
            break;
        }
        if (strcmp(a, "--mask=otsu") == 0) {
            p.mask = FX_MASK_OTSU;
            mask_given = true;
        } else if (strcmp(a, "--mask=sauvola") == 0) {
            p.mask = FX_MASK_SAUVOLA;
            mask_given = true;
        } else if (strcmp(a, "--mask=knn") == 0) {
            p.mask = FX_MASK_KNN;
            mask_given = true;
        } else if (strncmp(a, "--bg-dir=", 9) == 0) {
            bg_dir = a + 9;
        } else if (strcmp(a, "--regions") == 0) {
            regions = true;
        } else if (parse_uint_opt(a, "--min-area", &v, &bad)) {
            p.min_area = (uint32_t)v;
        } else {
            usage(argv[0]);
            return FX_ERR_ARGS;
        }
        if (bad) {
            fprintf(stderr, "crop_features: invalid number in %s\n", a);
            return FX_ERR_ARGS;
        }
    }
    if (first >= argc) {
        usage(argv[0]);
        return FX_ERR_ARGS;
    }
    if (bg_dir && !mask_given)
        p.mask = FX_MASK_KNN;
    if (p.mask == FX_MASK_KNN && !bg_dir) {
        fprintf(stderr, "crop_features: --mask=knn needs --bg-dir\n");
        return FX_ERR_ARGS;
    }

    fx_bgmodel bg = {0};
    if (bg_dir && p.mask == FX_MASK_KNN) {
        fx_status s = build_background(bg_dir, &bg);
        if (s != FX_OK)
            return s;
    }

    if (regions)
        printf("path,mask,rank,area,perimeter,x0,y0,x1,y1,cx,cy,fill,aspect,compactness,"
               "mean_y,mean_sat\n");
    else
        print_frame_header();

    fx_status last_fail = FX_OK;
    for (int i = first; i < argc; i++) {
        struct timespec t0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        fx_image img;
        fx_features f;
        int err;
        fx_status s = fx_load_ppm(argv[i], &img, &err);
        if (s == FX_OK)
            s = fx_compute(&img, bg_dir ? &bg : NULL, &p, &f);
        fx_image_free(&img);
        double ms = ms_since(&t0);
        if (s != FX_OK) {
            fprintf(stderr, "crop_features: %s: %s%s%s\n", argv[i], fx_status_str(s),
                    err ? ": " : "", err ? strerror(err) : "");
            last_fail = s;
        }
        if (regions) {
            if (s == FX_OK)
                print_region_rows(argv[i], &f);
        } else {
            print_frame_row(argv[i], s, &f, ms);
        }
    }
    fx_bg_free(&bg);
    return last_fail;
}
