/* Software-only: visual features on synthetic images whose answers are known
 * exactly. No camera, no real frames; PPM files are written under mkdtemp().
 * _GNU_SOURCE is only for mallinfo2(), used to check that no memory is left
 * allocated after many loads/computes, including every error path. */
#define _GNU_SOURCE
#include "../test_util.h"
#include "imgfeat.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char tmpdir[64];

static fx_image img_new(uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b)
{
    fx_image im = {w, h, malloc((size_t)w * h * 3)};
    for (size_t i = 0; i < (size_t)w * h; i++) {
        im.rgb[3 * i] = r;
        im.rgb[3 * i + 1] = g;
        im.rgb[3 * i + 2] = b;
    }
    return im;
}

static void put(fx_image *im, uint32_t x, uint32_t y, uint8_t v)
{
    uint8_t *p = im->rgb + 3 * ((size_t)y * im->w + x);
    p[0] = p[1] = p[2] = v;
}

static void rect(fx_image *im, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint8_t v)
{
    for (uint32_t y = y0; y < y0 + h; y++)
        for (uint32_t x = x0; x < x0 + w; x++)
            put(im, x, y, v);
}

static void rect_rgb(fx_image *im, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint8_t r,
                     uint8_t g, uint8_t b)
{
    for (uint32_t y = y0; y < y0 + h; y++)
        for (uint32_t x = x0; x < x0 + w; x++) {
            uint8_t *p = im->rgb + 3 * ((size_t)y * im->w + x);
            p[0] = r;
            p[1] = g;
            p[2] = b;
        }
}

static void write_bytes(const char *name, const void *data, size_t n, char *path, size_t cap)
{
    snprintf(path, cap, "%s/%s", tmpdir, name);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    if (fd < 0)
        return;
    CHECK(write(fd, data, n) == (ssize_t)n);
    close(fd);
}

static fx_params params(fx_mask_mode m)
{
    fx_params p;
    fx_params_default(&p);
    p.mask = m;
    return p;
}

/* ---------- loader ---------- */

static void test_loader(void)
{
    char path[160];
    fx_image im;
    int err;

    static const char good[] = "P6\n# a comment\n3 2\n255\n"
                               "\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c"
                               "\x0d\x0e\x0f\x10\x11\x12";
    write_bytes("good.ppm", good, sizeof good - 1, path, sizeof path);
    CHECK(fx_load_ppm(path, &im, &err) == FX_OK);
    CHECK(im.w == 3 && im.h == 2 && im.rgb && im.rgb[0] == 1 && im.rgb[17] == 0x12);
    fx_image_free(&im);
    CHECK(im.rgb == NULL);

    struct { const char *name, *data; fx_status want; } bad[] = {
        {"p3.ppm", "P3\n1 1\n255\n0 0 0\n", FX_ERR_FORMAT},
        {"p16.ppm", "P6\n1 1\n65535\n\0\0\0\0\0\0", FX_ERR_FORMAT},
        {"text.ppm", "this is not an image\n", FX_ERR_FORMAT},
        {"jpeg.ppm", "\xff\xd8\xff\xe0\0\x10JFIF", FX_ERR_FORMAT},
        {"noterm.ppm", "P6\n1 1\n255", FX_ERR_FORMAT},
        {"zero.ppm", "P6\n0 0\n255\n", FX_ERR_SIZE},
        {"huge.ppm", "P6\n5000 10\n255\n", FX_ERR_SIZE},
        {"trunc.ppm", "P6\n4 4\n255\n\1\2\3", FX_ERR_TRUNCATED},
        {"empty.ppm", "", FX_ERR_FORMAT},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        size_t len = strlen(bad[i].data); /* header is enough to reject each case */
        write_bytes(bad[i].name, bad[i].data, len, path, sizeof path);
        im.rgb = (uint8_t *)1; /* must be reset */
        fx_status s = fx_load_ppm(path, &im, &err);
        CHECK(s == bad[i].want);
        CHECK(im.rgb == NULL);
        if (s != bad[i].want)
            fprintf(stderr, "  %s: got %s\n", bad[i].name, fx_status_str(s));
    }

    snprintf(path, sizeof path, "%s/missing.ppm", tmpdir);
    CHECK(fx_load_ppm(path, &im, &err) == FX_ERR_OPEN && err == ENOENT && im.rgb == NULL);
    CHECK(fx_load_ppm(tmpdir, &im, &err) == FX_ERR_OPEN && err == EISDIR && im.rgb == NULL);
    if (geteuid() != 0) {
        snprintf(path, sizeof path, "%s/good.ppm", tmpdir);
        chmod(path, 0000);
        CHECK(fx_load_ppm(path, &im, &err) == FX_ERR_OPEN && err == EACCES && im.rgb == NULL);
        chmod(path, 0644);
    }
    CHECK(fx_load_ppm("", &im, &err) == FX_ERR_ARGS);
}

/* ---------- brightness, colour, edges ---------- */

static void test_brightness(void)
{
    fx_features f;
    fx_params p = params(FX_MASK_OTSU);
    /* Luma of grey v is ((77+150+29)*v)>>8 = v exactly. */
    fx_image im = img_new(10, 10, 128, 128, 128);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK_NEAR(f.bright.mean, 128.0, 1e-12);
    CHECK(f.bright.stddev == 0);
    CHECK(f.bright.min == 128 && f.bright.p05 == 128 && f.bright.p50 == 128 &&
          f.bright.p95 == 128 && f.bright.max == 128);
    CHECK(f.bright.dark_frac == 0 && f.bright.bright_frac == 0);
    fx_image_free(&im);

    im = img_new(10, 10, 0, 0, 0);
    rect(&im, 5, 0, 5, 10, 255);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK_NEAR(f.bright.mean, 127.5, 1e-9);
    CHECK_NEAR(f.bright.stddev, 127.5, 1e-9);
    CHECK(f.bright.min == 0 && f.bright.max == 255);
    CHECK(f.bright.p05 == 0 && f.bright.p50 == 0 && f.bright.p95 == 255);
    CHECK_NEAR(f.bright.dark_frac, 0.5, 1e-12);
    CHECK_NEAR(f.bright.bright_frac, 0.5, 1e-12);
    fx_image_free(&im);
}

static void test_color(void)
{
    fx_features f;
    fx_params p = params(FX_MASK_OTSU);
    fx_image im = img_new(8, 8, 255, 0, 0);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK_NEAR(f.color.mean_r, 255, 1e-9);
    CHECK_NEAR(f.color.mean_sat, 1.0, 1e-12);
    CHECK_NEAR(f.color.colorful_frac, 1.0, 1e-12);
    CHECK_NEAR(f.color.hue_frac[0], 1.0, 1e-12);
    fx_image_free(&im);

    im = img_new(8, 8, 0, 200, 0);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK_NEAR(f.color.hue_frac[4], 1.0, 1e-12);
    fx_image_free(&im);

    im = img_new(8, 8, 0, 0, 200);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK_NEAR(f.color.hue_frac[8], 1.0, 1e-12);
    fx_image_free(&im);

    im = img_new(8, 8, 90, 90, 90);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.color.mean_sat == 0 && f.color.colorful_frac == 0);
    for (int k = 0; k < FX_HUE_BINS; k++)
        CHECK(f.color.hue_frac[k] == 0);
    fx_image_free(&im);

    /* Dark but saturated (V < 0.1) is not "colourful". */
    im = img_new(8, 8, 20, 0, 0);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.color.colorful_frac == 0 && f.color.mean_sat == 1.0);
    fx_image_free(&im);
}

static void test_edges(void)
{
    fx_features f;
    fx_params p = params(FX_MASK_OTSU);
    fx_image im = img_new(20, 10, 77, 77, 77);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.edges.mean_mag == 0 && f.edges.edge_frac == 0);
    fx_image_free(&im);

    /* Vertical step 0|255 between x=9 and x=10: interior columns 9 and 10 have
     * |gx| = 4*255 = 1020; 2 of 18 interior columns are edges. */
    im = img_new(20, 10, 0, 0, 0);
    rect(&im, 10, 0, 10, 10, 255);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK_NEAR(f.edges.edge_frac, 2.0 / 18.0, 1e-12);
    CHECK_NEAR(f.edges.mean_mag, 2.0 * 1020.0 / 18.0, 1e-9);
    fx_image_free(&im);
}

/* ---------- regions ---------- */

static void test_rectangle(void)
{
    fx_features f;
    fx_params p = params(FX_MASK_OTSU);
    fx_image im = img_new(100, 60, 255, 255, 255);
    rect(&im, 30, 20, 20, 10, 0);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.otsu_threshold >= 0);
    CHECK_NEAR(f.fg_frac, 200.0 / 6000.0, 1e-12);
    CHECK(f.n_regions == 1 && f.n_kept == 1);
    const fx_region *r = &f.regions[0];
    CHECK(r->area == 200);
    CHECK(r->x0 == 30 && r->y0 == 20 && r->x1 == 49 && r->y1 == 29);
    CHECK_NEAR(r->cx, 39.5, 1e-9);
    CHECK_NEAR(r->cy, 24.5, 1e-9);
    CHECK_NEAR(r->fill, 1.0, 1e-12);
    CHECK_NEAR(r->aspect, 2.0, 1e-12);
    CHECK(r->perimeter == 56); /* 2*20 + 2*10 - 4 boundary pixels */
    CHECK_NEAR(r->compactness, 4.0 * 3.14159265358979 * 200.0 / (56.0 * 56.0), 1e-9);
    CHECK_NEAR(r->mean_y, 0.0, 1e-12);
    fx_image_free(&im);
}

static void test_region_ordering_and_connectivity(void)
{
    fx_features f;
    fx_params p = params(FX_MASK_OTSU);
    p.min_area = 10;

    fx_image im = img_new(60, 40, 255, 255, 255);
    rect(&im, 5, 5, 5, 5, 0);    /* 25 px */
    rect(&im, 30, 10, 10, 10, 0); /* 100 px */
    rect(&im, 50, 30, 2, 1, 0);  /* 2 px speck: below min_area */
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.n_regions == 2 && f.n_kept == 2);
    CHECK(f.regions[0].area == 100 && f.regions[1].area == 25);
    CHECK(f.regions[0].x0 == 30 && f.regions[1].x0 == 5);
    fx_image_free(&im);

    /* Two 6x6 squares touching only at a corner: one 8-connected region. */
    im = img_new(40, 40, 255, 255, 255);
    rect(&im, 10, 10, 6, 6, 0);
    rect(&im, 16, 16, 6, 6, 0);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.n_regions == 1 && f.regions[0].area == 72);
    fx_image_free(&im);

    /* More regions than FX_MAX_REGIONS: n_regions counts all, the 8 largest kept. */
    im = img_new(120, 20, 255, 255, 255);
    for (uint32_t i = 0; i < 10; i++)
        rect(&im, 2 + i * 11, 2, 4, 3 + i, 0); /* areas 12, 16, ..., 48 */
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.n_regions == 10 && f.n_kept == FX_MAX_REGIONS);
    CHECK(f.regions[0].area == 48 && f.regions[FX_MAX_REGIONS - 1].area == 20);
    for (uint32_t k = 1; k < f.n_kept; k++)
        CHECK(f.regions[k - 1].area >= f.regions[k].area);
    fx_image_free(&im);
}

/* Sum of the r1 hue x saturation histogram plus its grey pixels. */
static uint64_t r1_hs_total(const fx_features *f)
{
    uint64_t t = f->r1_grey;
    for (int h = 0; h < FX_HS_HUE_BINS; h++)
        for (int s = 0; s < FX_HS_SAT_BINS; s++)
            t += f->r1_hs[h][s];
    return t;
}

/* SYNTHETIC images: the joint hue x saturation histogram of the largest
 * region (input for the classifier's skin gate). Bins are 10 deg x 0.1. */
static void test_r1_hue_sat(void)
{
    fx_features f;
    fx_params p = params(FX_MASK_OTSU);

    /* Orange (255,128,0): hue 60*128/255 = 30.1 deg -> bin 3; sat 1.0 -> last bin (9). */
    fx_image im = img_new(100, 60, 255, 255, 255);
    rect_rgb(&im, 30, 20, 20, 10, 255, 128, 0);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.n_kept == 1 && f.regions[0].area == 200);
    CHECK(f.r1_hs[3][9] == 200 && f.r1_grey == 0);
    CHECK(r1_hs_total(&f) == 200);
    fx_image_free(&im);

    /* Muted orange (200,150,110): sat 90/200 = 0.45 -> bin 4; hue 60*40/90 = 26.7 -> bin 2. */
    im = img_new(100, 60, 255, 255, 255);
    rect_rgb(&im, 30, 20, 20, 10, 200, 150, 110);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.n_kept == 1 && f.r1_hs[2][4] == 200 && r1_hs_total(&f) == 200);
    fx_image_free(&im);

    /* Grey region: no hue, every pixel counted as grey. */
    im = img_new(100, 60, 255, 255, 255);
    rect(&im, 30, 20, 20, 10, 0);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.r1_grey == 200 && r1_hs_total(&f) == 200);
    fx_image_free(&im);

    /* Two regions: only the largest (grey, 100 px) is counted, not the
     * smaller red one (25 px). */
    p.min_area = 10;
    im = img_new(60, 40, 255, 255, 255);
    rect(&im, 30, 10, 10, 10, 0);
    rect_rgb(&im, 5, 5, 5, 5, 200, 0, 0);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.n_kept == 2 && f.regions[0].area == 100);
    CHECK(f.r1_grey == 100 && r1_hs_total(&f) == 100);
    fx_image_free(&im);

    /* No region: the histogram stays empty. */
    im = img_new(64, 48, 128, 128, 128);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.n_kept == 0 && r1_hs_total(&f) == 0);
    fx_image_free(&im);

    /* Sauvola, lightly textured background with a small two-colour dark patch
     * (smaller than the 25 px window, so the patch is foreground): the
     * histogram accounts for every pixel of r1, whatever the mask. */
    p = params(FX_MASK_SAUVOLA);
    im = img_new(120, 90, 0, 0, 0);
    for (size_t i = 0; i < (size_t)120 * 90 * 3; i++)
        im.rgb[i] = (uint8_t)(190 + (i * 2654435761u >> 28)); /* 190..205 */
    rect_rgb(&im, 50, 40, 5, 10, 90, 40, 20);
    rect_rgb(&im, 55, 40, 5, 10, 30, 40, 90);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.n_kept > 0 && r1_hs_total(&f) == f.regions[0].area);
    fx_image_free(&im);
}

static void test_blank(void)
{
    fx_features f;
    fx_image im = img_new(64, 48, 128, 128, 128);
    fx_params p = params(FX_MASK_OTSU);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.otsu_threshold == -1 && f.fg_frac == 0 && f.n_regions == 0);
    CHECK(f.bright.stddev == 0 && f.bright.mean == 128 && f.edges.edge_frac == 0);
    p = params(FX_MASK_SAUVOLA);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.fg_frac == 0 && f.n_regions == 0);
    fx_image_free(&im);

    im = img_new(64, 48, 0, 0, 0); /* all black */
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.fg_frac == 0 && f.n_regions == 0 && f.bright.dark_frac == 1.0);
    fx_image_free(&im);
}

/* Dark square on a left-to-right brightness gradient: Sauvola isolates the
 * square; global Otsu splits the gradient instead. */
static void test_sauvola_vs_otsu(void)
{
    fx_image im = img_new(200, 100, 0, 0, 0);
    for (uint32_t y = 0; y < 100; y++)
        for (uint32_t x = 0; x < 200; x++)
            put(&im, x, y, (uint8_t)(80 + (150 * x) / 199));
    rect(&im, 90, 40, 20, 20, 20);

    fx_features f;
    fx_params p = params(FX_MASK_SAUVOLA);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.n_regions == 1);
    CHECK(f.regions[0].area == 400);
    CHECK(f.regions[0].x0 == 90 && f.regions[0].y0 == 40 && f.regions[0].x1 == 109 &&
          f.regions[0].y1 == 59);

    p = params(FX_MASK_OTSU);
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
    CHECK(f.n_kept >= 1 && f.regions[0].area > 5000); /* half the gradient, not the square */
    fx_image_free(&im);
}

/* ---------- KNN background model ---------- */

static fx_image stripes(uint32_t w, uint32_t h, bool invert)
{
    fx_image im = img_new(w, h, 100, 100, 100);
    for (uint32_t y = 0; y < 10; y++)
        rect(&im, 5, 5 + y, 10, 1, ((y % 2) ^ invert) ? 150 : 50); /* "swaying leaves" */
    return im;
}

static void test_knn(void)
{
    fx_image a = stripes(40, 40, false), b = stripes(40, 40, true);
    fx_params p = params(FX_MASK_KNN);
    fx_features f;
    fx_bgmodel m;

    /* One background sample (texture A), k = 1: texture B is flagged. */
    p.knn_k = 1;
    CHECK(fx_bg_init(&m, 40, 40, 1) == FX_OK);
    CHECK(fx_bg_add(&m, &a) == FX_OK);
    CHECK(fx_compute(&b, &m, &p, &f) == FX_OK);
    CHECK_NEAR(f.fg_frac, 100.0 / 1600.0, 1e-12);
    fx_bg_free(&m);
    CHECK(m.samples == NULL);

    /* Four samples A, B, A, B with k = 2: both textures are background. */
    p.knn_k = 2;
    CHECK(fx_bg_init(&m, 40, 40, 4) == FX_OK);
    CHECK(fx_bg_add(&m, &a) == FX_OK && fx_bg_add(&m, &b) == FX_OK);
    CHECK(fx_bg_add(&m, &a) == FX_OK && fx_bg_add(&m, &b) == FX_OK);
    CHECK(fx_compute(&b, &m, &p, &f) == FX_OK && f.fg_frac == 0 && f.n_regions == 0);
    CHECK(fx_compute(&a, &m, &p, &f) == FX_OK && f.fg_frac == 0);

    /* Something new: an 8x8 dark square elsewhere is the only region. */
    rect(&b, 25, 25, 8, 8, 0);
    CHECK(fx_compute(&b, &m, &p, &f) == FX_OK);
    CHECK(f.n_regions == 1 && f.regions[0].area == 64 && f.regions[0].x0 == 25);

    /* Errors. */
    fx_image small = img_new(20, 20, 100, 100, 100);
    CHECK(fx_compute(&small, &m, &p, &f) == FX_ERR_MISMATCH);
    CHECK(fx_bg_add(&m, &small) == FX_ERR_MISMATCH);
    CHECK(fx_compute(&a, NULL, &p, &f) == FX_ERR_ARGS);
    fx_bg_free(&m);
    CHECK(fx_bg_init(&m, 40, 40, 4) == FX_OK && fx_bg_add(&m, &a) == FX_OK);
    CHECK(fx_compute(&a, &m, &p, &f) == FX_ERR_ARGS); /* 1 frame < knn_k = 2 */
    fx_bg_free(&m);
    CHECK(fx_bg_init(&m, 40, 40, 0) == FX_ERR_ARGS && m.samples == NULL);
    CHECK(fx_bg_init(&m, 40, 40, 65) == FX_ERR_ARGS && m.samples == NULL);

    /* Round-robin replacement once full. */
    fx_image v10 = img_new(4, 4, 10, 10, 10), v20 = img_new(4, 4, 20, 20, 20),
             v30 = img_new(4, 4, 30, 30, 30);
    CHECK(fx_bg_init(&m, 4, 4, 2) == FX_OK);
    fx_bg_add(&m, &v10);
    fx_bg_add(&m, &v20);
    fx_bg_add(&m, &v30);
    CHECK(m.filled == 3 && m.samples[0] == 30 && m.samples[16] == 20);
    fx_bg_free(&m);

    fx_image_free(&a);
    fx_image_free(&b);
    fx_image_free(&small);
    fx_image_free(&v10);
    fx_image_free(&v20);
    fx_image_free(&v30);
}

/* ---------- ranges, argument checks, memory ---------- */

static void test_ranges(void)
{
    fx_image im = img_new(64, 48, 0, 0, 0);
    uint32_t seed = 12345;
    for (size_t i = 0; i < (size_t)64 * 48 * 3; i++) {
        seed = seed * 1103515245u + 12345u;
        im.rgb[i] = (uint8_t)(seed >> 16);
    }
    fx_mask_mode modes[] = {FX_MASK_OTSU, FX_MASK_SAUVOLA};
    for (size_t m = 0; m < 2; m++) {
        fx_params p = params(modes[m]);
        p.min_area = 1;
        fx_features f;
        CHECK(fx_compute(&im, NULL, &p, &f) == FX_OK);
        CHECK(f.bright.mean >= 0 && f.bright.mean <= 255 && f.bright.stddev >= 0);
        CHECK(f.bright.min <= f.bright.p05 && f.bright.p05 <= f.bright.p50 &&
              f.bright.p50 <= f.bright.p95 && f.bright.p95 <= f.bright.max);
        CHECK(f.bright.dark_frac >= 0 && f.bright.dark_frac <= 1);
        CHECK(f.color.mean_sat >= 0 && f.color.mean_sat <= 1);
        CHECK(f.color.colorful_frac > 0 && f.color.colorful_frac <= 1);
        double hs = 0;
        for (int k = 0; k < FX_HUE_BINS; k++) {
            CHECK(f.color.hue_frac[k] >= 0 && f.color.hue_frac[k] <= 1);
            hs += f.color.hue_frac[k];
        }
        CHECK_NEAR(hs, 1.0, 1e-9);
        CHECK(f.edges.mean_mag >= 0 && f.edges.mean_mag <= 2040);
        CHECK(f.edges.edge_frac >= 0 && f.edges.edge_frac <= 1);
        CHECK(f.fg_frac >= 0 && f.fg_frac <= 1);
        CHECK(f.n_kept <= FX_MAX_REGIONS && f.n_kept <= f.n_regions);
        for (uint32_t k = 0; k < f.n_kept; k++) {
            const fx_region *r = &f.regions[k];
            CHECK(r->area >= 1 && r->perimeter >= 1 && r->perimeter <= r->area);
            CHECK(r->x0 <= r->x1 && r->x1 < 64 && r->y0 <= r->y1 && r->y1 < 48);
            CHECK(r->fill > 0 && r->fill <= 1 && r->aspect > 0 && r->compactness > 0);
            CHECK(r->cx >= r->x0 && r->cx <= r->x1 && r->cy >= r->y0 && r->cy <= r->y1);
            CHECK(r->mean_y >= 0 && r->mean_y <= 255 && r->mean_sat >= 0 && r->mean_sat <= 1);
        }
    }
    fx_image_free(&im);
}

static void test_args(void)
{
    fx_image im = img_new(8, 8, 1, 2, 3);
    fx_features f;
    fx_params p = params(FX_MASK_SAUVOLA);
    p.sauvola_window = 24;
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_ERR_ARGS);
    p = params(FX_MASK_SAUVOLA);
    p.sauvola_k = 2.0;
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_ERR_ARGS);
    p = params(FX_MASK_OTSU);
    p.edge_threshold = 3000;
    CHECK(fx_compute(&im, NULL, &p, &f) == FX_ERR_ARGS);
    p = params(FX_MASK_OTSU);
    fx_image none = {0};
    CHECK(fx_compute(&none, NULL, &p, &f) == FX_ERR_ARGS);
    CHECK(fx_compute(&im, NULL, NULL, &f) == FX_ERR_ARGS);
    /* 1x1 and 2x2 images work (edges need 3x3 and are 0). */
    fx_image tiny = img_new(1, 1, 9, 9, 9);
    CHECK(fx_compute(&tiny, NULL, &p, &f) == FX_OK && f.edges.edge_frac == 0);
    fx_image_free(&tiny);
    fx_image_free(&im);
}

static void one_round(const char *good_path, const char *bad_dir)
{
    fx_image im;
    fx_features f;
    int err;
    if (fx_load_ppm(good_path, &im, &err) == FX_OK) {
        fx_params p = params(FX_MASK_OTSU);
        fx_compute(&im, NULL, &p, &f);
        p = params(FX_MASK_SAUVOLA);
        fx_compute(&im, NULL, &p, &f);
        fx_bgmodel m;
        if (fx_bg_init(&m, im.w, im.h, 3) == FX_OK) {
            fx_bg_add(&m, &im);
            fx_bg_add(&m, &im);
            p = params(FX_MASK_KNN);
            fx_compute(&im, &m, &p, &f);
            fx_bg_free(&m);
        }
        fx_image_free(&im);
    }
    const char *bad[] = {"p3.ppm", "text.ppm", "trunc.ppm", "huge.ppm", "missing.ppm"};
    char p[160];
    for (size_t i = 0; i < 5; i++) {
        snprintf(p, sizeof p, "%s/%s", bad_dir, bad[i]);
        fx_load_ppm(p, &im, &err);
        fx_image_free(&im);
    }
}

static void test_no_leaks(void)
{
    /* A real-size frame: 640x480 noise. */
    char path[160];
    size_t n = (size_t)640 * 480 * 3;
    char *buf = malloc(15 + n);
    memcpy(buf, "P6\n640 480\n255\n", 15);
    for (size_t i = 0; i < n; i++)
        buf[15 + i] = (char)(i * 2654435761u >> 24);
    write_bytes("big.ppm", buf, 15 + n, path, sizeof path);
    free(buf);

    /* In-use heap = small chunks (uordblks) + mmap'd large blocks (hblkhd):
     * a 640x480 workspace is above the mmap threshold. */
    one_round(path, tmpdir); /* warm-up: stdio buffers etc. */
    struct mallinfo2 m0 = mallinfo2();
    size_t before = m0.uordblks + m0.hblkhd;
    for (int i = 0; i < 20; i++)
        one_round(path, tmpdir);
    struct mallinfo2 m1 = mallinfo2();
    size_t after = m1.uordblks + m1.hblkhd;
    CHECK(before == after);
    if (before != after)
        fprintf(stderr, "  in-use bytes before %zu after %zu\n", before, after);
}

static void remove_tree(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    char p[512];
    while (d && (e = readdir(d))) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        unlink(p);
    }
    if (d)
        closedir(d);
    rmdir(dir);
}

int main(void)
{
    snprintf(tmpdir, sizeof tmpdir, "/tmp/test_imgfeat_XXXXXX");
    if (!mkdtemp(tmpdir)) {
        perror("mkdtemp");
        return 1;
    }
    test_loader();
    test_brightness();
    test_color();
    test_edges();
    test_rectangle();
    test_region_ordering_and_connectivity();
    test_r1_hue_sat();
    test_blank();
    test_sauvola_vs_otsu();
    test_knn();
    test_ranges();
    test_args();
    test_no_leaks();
    if (!test_failures)
        remove_tree(tmpdir);
    else
        fprintf(stderr, "test_imgfeat: files kept in %s\n", tmpdir);
    TEST_DONE("test_imgfeat");
}
