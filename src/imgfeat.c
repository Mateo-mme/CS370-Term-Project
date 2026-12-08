#include "imgfeat.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define FX_PI 3.14159265358979323846

const char *fx_status_str(fx_status s)
{
    switch (s) {
    case FX_OK:            return "ok";
    case FX_ERR_ARGS:      return "invalid arguments";
    case FX_ERR_OPEN:      return "image missing or unreadable";
    case FX_ERR_FORMAT:    return "not a binary PPM (P6, maxval 255)";
    case FX_ERR_SIZE:      return "image size out of range";
    case FX_ERR_TRUNCATED: return "image data truncated";
    case FX_ERR_NOMEM:     return "out of memory";
    case FX_ERR_MISMATCH:  return "background and frame sizes differ";
    }
    return "unknown status";
}

void fx_params_default(fx_params *p)
{
    *p = (fx_params){
        .mask = FX_MASK_SAUVOLA,
        .edge_threshold = 100,
        .knn_radius = 20,
        .knn_k = 2,
        .sauvola_window = 25,
        .sauvola_k = 0.3,
        .min_area = 30,
    };
}

/* ---------- PPM loading ---------- */

/* Skips whitespace and '#' comments, then reads an unsigned decimal.
 * Returns -1 on a malformed or absurdly large number. */
static long read_header_uint(FILE *f)
{
    int c = getc(f);
    for (;;) {
        if (c == '#') {
            while (c != '\n' && c != EOF)
                c = getc(f);
        } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f') {
            c = getc(f);
        } else {
            break;
        }
    }
    if (c < '0' || c > '9')
        return -1;
    long v = 0;
    while (c >= '0' && c <= '9') {
        v = v * 10 + (c - '0');
        if (v > 1000000)
            return -1;
        c = getc(f);
    }
    /* Exactly one whitespace byte must end the token (it ends the header after maxval). */
    if (!(c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'))
        return -1;
    return v;
}

fx_status fx_load_ppm(const char *path, fx_image *img, int *err)
{
    int dummy;
    if (!err)
        err = &dummy;
    *err = 0;
    if (!img)
        return FX_ERR_ARGS;
    *img = (fx_image){0};
    if (!path || !*path) {
        *err = EINVAL;
        return FX_ERR_ARGS;
    }

    struct stat st;
    if (stat(path, &st) != 0) {
        *err = errno;
        return FX_ERR_OPEN;
    }
    if (!S_ISREG(st.st_mode)) {
        *err = S_ISDIR(st.st_mode) ? EISDIR : EINVAL;
        return FX_ERR_OPEN;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        *err = errno;
        return FX_ERR_OPEN;
    }

    fx_status s = FX_OK;
    if (getc(f) != 'P' || getc(f) != '6') {
        s = FX_ERR_FORMAT;
        goto out;
    }
    long w = read_header_uint(f), h = read_header_uint(f), maxval = read_header_uint(f);
    if (w < 0 || h < 0 || maxval < 0) {
        s = FX_ERR_FORMAT;
        goto out;
    }
    if (maxval != 255) {
        s = FX_ERR_FORMAT; /* 16-bit and odd maxvals are not produced by crop_frames */
        goto out;
    }
    if (w == 0 || h == 0 || w > (long)FX_MAX_DIM || h > (long)FX_MAX_DIM) {
        s = FX_ERR_SIZE;
        goto out;
    }

    size_t bytes = (size_t)w * (size_t)h * 3u;
    uint8_t *rgb = malloc(bytes);
    if (!rgb) {
        s = FX_ERR_NOMEM;
        goto out;
    }
    if (fread(rgb, 1, bytes, f) != bytes) {
        free(rgb);
        s = FX_ERR_TRUNCATED;
        goto out;
    }
    img->w = (uint32_t)w;
    img->h = (uint32_t)h;
    img->rgb = rgb;
out:
    fclose(f);
    return s;
}

void fx_image_free(fx_image *img)
{
    if (img) {
        free(img->rgb);
        *img = (fx_image){0};
    }
}

/* ---------- KNN background model ---------- */

static inline uint8_t luma(const uint8_t *px)
{
    return (uint8_t)((77u * px[0] + 150u * px[1] + 29u * px[2]) >> 8);
}

fx_status fx_bg_init(fx_bgmodel *m, uint32_t w, uint32_t h, uint32_t n_samples)
{
    if (!m)
        return FX_ERR_ARGS;
    *m = (fx_bgmodel){0};
    if (n_samples == 0 || n_samples > 64)
        return FX_ERR_ARGS;
    if (w == 0 || h == 0 || w > FX_MAX_DIM || h > FX_MAX_DIM)
        return FX_ERR_SIZE;
    m->samples = malloc((size_t)n_samples * w * h);
    if (!m->samples)
        return FX_ERR_NOMEM;
    m->w = w;
    m->h = h;
    m->n_samples = n_samples;
    return FX_OK;
}

fx_status fx_bg_add(fx_bgmodel *m, const fx_image *frame)
{
    if (!m || !m->samples || !frame || !frame->rgb)
        return FX_ERR_ARGS;
    if (frame->w != m->w || frame->h != m->h)
        return FX_ERR_MISMATCH;
    size_t n = (size_t)m->w * m->h;
    uint8_t *slot = m->samples + (size_t)(m->filled % m->n_samples) * n;
    for (size_t i = 0; i < n; i++)
        slot[i] = luma(frame->rgb + 3 * i);
    m->filled++;
    return FX_OK;
}

void fx_bg_free(fx_bgmodel *m)
{
    if (m) {
        free(m->samples);
        *m = (fx_bgmodel){0};
    }
}

/* ---------- per-image statistics ---------- */

static uint8_t percentile(const uint32_t hist[256], size_t n, unsigned pct)
{
    /* Nearest rank: smallest value whose cumulative count reaches ceil(pct% of n). */
    size_t rank = (n * pct + 99) / 100;
    if (rank == 0)
        rank = 1;
    size_t cum = 0;
    for (int v = 0; v < 256; v++) {
        cum += hist[v];
        if (cum >= rank)
            return (uint8_t)v;
    }
    return 255;
}

/* HSV saturation (0..1) and hue bin (-1 if grey) of one pixel. If hue_deg is
 * not NULL it receives the hue in degrees (0..360), or -1 if grey. */
static double pixel_sat(const uint8_t *px, int *hue_bin, bool *colorful, double *hue_deg)
{
    int r = px[0], g = px[1], b = px[2];
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int d = mx - mn;
    double sat = mx ? (double)d / mx : 0.0;
    *colorful = sat > 0.2 && mx > 25; /* V > 0.1 */
    *hue_bin = -1;
    if (hue_deg)
        *hue_deg = -1.0;
    if (d > 0) {
        double hue;
        if (mx == r)
            hue = 60.0 * fmod((double)(g - b) / d + 6.0, 6.0);
        else if (mx == g)
            hue = 60.0 * ((double)(b - r) / d + 2.0);
        else
            hue = 60.0 * ((double)(r - g) / d + 4.0);
        int bin = (int)(hue / 30.0);
        *hue_bin = bin < 0 ? 0 : (bin >= FX_HUE_BINS ? FX_HUE_BINS - 1 : bin);
        if (hue_deg)
            *hue_deg = hue;
    }
    return sat;
}

static void brightness_and_color(const fx_image *img, const uint8_t *y, fx_features *out)
{
    size_t n = (size_t)img->w * img->h;
    uint32_t hist[256] = {0};
    uint64_t hue_count[FX_HUE_BINS] = {0};
    uint64_t sum_r = 0, sum_g = 0, sum_b = 0, colorful = 0;
    double sum_sat = 0;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *px = img->rgb + 3 * i;
        hist[y[i]]++;
        sum_r += px[0];
        sum_g += px[1];
        sum_b += px[2];
        int bin;
        bool c;
        sum_sat += pixel_sat(px, &bin, &c, NULL);
        if (c) {
            colorful++;
            if (bin >= 0)
                hue_count[bin]++;
        }
    }

    fx_brightness *b = &out->bright;
    double sum = 0, sum2 = 0;
    uint64_t dark = 0, bright = 0;
    int vmin = -1, vmax = 0;
    for (int v = 0; v < 256; v++) {
        if (!hist[v])
            continue;
        if (vmin < 0)
            vmin = v;
        vmax = v;
        sum += (double)v * hist[v];
        sum2 += (double)v * v * hist[v];
        if (v < 16)
            dark += hist[v];
        if (v > 239)
            bright += hist[v];
    }
    b->mean = sum / n;
    double var = sum2 / n - b->mean * b->mean;
    b->stddev = var > 0 ? sqrt(var) : 0.0;
    b->min = (uint8_t)vmin;
    b->max = (uint8_t)vmax;
    b->p05 = percentile(hist, n, 5);
    b->p50 = percentile(hist, n, 50);
    b->p95 = percentile(hist, n, 95);
    b->dark_frac = (double)dark / n;
    b->bright_frac = (double)bright / n;

    fx_color *c = &out->color;
    c->mean_r = (double)sum_r / n;
    c->mean_g = (double)sum_g / n;
    c->mean_b = (double)sum_b / n;
    c->mean_sat = sum_sat / n;
    c->colorful_frac = (double)colorful / n;
    for (int k = 0; k < FX_HUE_BINS; k++)
        c->hue_frac[k] = colorful ? (double)hue_count[k] / colorful : 0.0;
}

static void sobel(const uint8_t *y, uint32_t w, uint32_t h, uint16_t threshold, fx_edges *e)
{
    e->mean_mag = 0;
    e->edge_frac = 0;
    if (w < 3 || h < 3)
        return;
    uint64_t sum = 0, edges = 0;
    for (uint32_t r = 1; r + 1 < h; r++) {
        const uint8_t *a = y + (size_t)(r - 1) * w, *m = a + w, *z = m + w;
        for (uint32_t x = 1; x + 1 < w; x++) {
            int gx = (a[x + 1] + 2 * m[x + 1] + z[x + 1]) - (a[x - 1] + 2 * m[x - 1] + z[x - 1]);
            int gy = (z[x - 1] + 2 * z[x] + z[x + 1]) - (a[x - 1] + 2 * a[x] + a[x + 1]);
            int mag = abs(gx) + abs(gy);
            sum += (uint64_t)mag;
            if (mag > threshold)
                edges++;
        }
    }
    double interior = (double)(w - 2) * (h - 2);
    e->mean_mag = sum / interior;
    e->edge_frac = edges / interior;
}

/* ---------- foreground masks ---------- */

/* Otsu threshold on Y; the smaller class is foreground. Returns the threshold
 * or -1 if the image has no two-class split (e.g. uniform). */
static int mask_otsu(const uint8_t *y, size_t n, uint8_t *mask)
{
    uint32_t hist[256] = {0};
    for (size_t i = 0; i < n; i++)
        hist[y[i]]++;
    double total = 0;
    for (int v = 0; v < 256; v++)
        total += (double)v * hist[v];
    double best = 0, sum_b = 0;
    uint64_t w_b = 0;
    int t = -1;
    for (int v = 0; v < 255; v++) {
        w_b += hist[v];
        if (w_b == 0)
            continue;
        uint64_t w_f = n - w_b;
        if (w_f == 0)
            break;
        sum_b += (double)v * hist[v];
        double m_b = sum_b / w_b, m_f = (total - sum_b) / w_f;
        double between = (double)w_b * w_f * (m_b - m_f) * (m_b - m_f);
        if (between > best) {
            best = between;
            t = v;
        }
    }
    if (t < 0) {
        memset(mask, 0, n);
        return -1;
    }
    uint64_t dark = 0;
    for (int v = 0; v <= t; v++)
        dark += hist[v];
    bool dark_is_fg = dark <= n - dark;
    for (size_t i = 0; i < n; i++)
        mask[i] = dark_is_fg ? (y[i] <= t) : (y[i] > t);
    return t;
}

/* Sauvola: pixel is foreground (dark object) if Y < m * (1 + k * (s/128 - 1)),
 * with m, s the mean and stddev of the window around it (clipped at the
 * borders). ii and ii2 are (w+1)*(h+1) integral images of Y and Y^2. */
static void mask_sauvola(const uint8_t *y, uint32_t w, uint32_t h, const fx_params *p,
                         uint64_t *ii, uint64_t *ii2, uint8_t *mask)
{
    size_t W = (size_t)w + 1;
    for (size_t x = 0; x < W; x++)
        ii[x] = ii2[x] = 0;
    for (uint32_t r = 0; r < h; r++) {
        uint64_t row = 0, row2 = 0;
        ii[(size_t)(r + 1) * W] = ii2[(size_t)(r + 1) * W] = 0;
        for (uint32_t x = 0; x < w; x++) {
            uint64_t v = y[(size_t)r * w + x];
            row += v;
            row2 += v * v;
            ii[(size_t)(r + 1) * W + x + 1] = ii[(size_t)r * W + x + 1] + row;
            ii2[(size_t)(r + 1) * W + x + 1] = ii2[(size_t)r * W + x + 1] + row2;
        }
    }
    uint32_t half = p->sauvola_window / 2;
    for (uint32_t r = 0; r < h; r++) {
        uint32_t r0 = r > half ? r - half : 0, r1 = r + half + 1 < h ? r + half + 1 : h;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t x0 = x > half ? x - half : 0, x1 = x + half + 1 < w ? x + half + 1 : w;
            double cnt = (double)(r1 - r0) * (x1 - x0);
            double s1 = (double)(ii[(size_t)r1 * W + x1] - ii[(size_t)r0 * W + x1] -
                                 ii[(size_t)r1 * W + x0] + ii[(size_t)r0 * W + x0]);
            double s2 = (double)(ii2[(size_t)r1 * W + x1] - ii2[(size_t)r0 * W + x1] -
                                 ii2[(size_t)r1 * W + x0] + ii2[(size_t)r0 * W + x0]);
            double m = s1 / cnt, var = s2 / cnt - m * m;
            double s = var > 0 ? sqrt(var) : 0.0;
            double t = m * (1.0 + p->sauvola_k * (s / 128.0 - 1.0));
            mask[(size_t)r * w + x] = y[(size_t)r * w + x] < t;
        }
    }
}

/* KNN: foreground if fewer than k of the stored samples are within radius. */
static void mask_knn(const uint8_t *y, size_t n, const fx_bgmodel *bg, const fx_params *p,
                     uint8_t *mask)
{
    uint32_t used = bg->filled < bg->n_samples ? bg->filled : bg->n_samples;
    for (size_t i = 0; i < n; i++) {
        unsigned matches = 0;
        for (uint32_t s = 0; s < used && matches < p->knn_k; s++) {
            int d = (int)y[i] - (int)bg->samples[(size_t)s * n + i];
            if (d <= p->knn_radius && -d <= p->knn_radius)
                matches++;
        }
        mask[i] = matches < p->knn_k;
    }
}

/* ---------- connected regions ---------- */

static uint32_t uf_find(uint32_t *parent, uint32_t x)
{
    while (parent[x] != x) {
        parent[x] = parent[parent[x]]; /* path halving */
        x = parent[x];
    }
    return x;
}

static void uf_union(uint32_t *parent, uint32_t a, uint32_t b)
{
    a = uf_find(parent, a);
    b = uf_find(parent, b);
    if (a < b)
        parent[b] = a;
    else if (b < a)
        parent[a] = b;
}

/* Two-pass 8-connected labelling. On return labels[i] is 0 (background) or a
 * compact id 1..count, and area[id] holds each region's size (area[] reuses
 * the parent array). Returns count. */
static uint32_t label_regions(const uint8_t *mask, uint32_t w, uint32_t h, uint32_t *labels,
                              uint32_t *parent)
{
    uint32_t next = 1;
    parent[0] = 0;
    for (uint32_t r = 0; r < h; r++) {
        for (uint32_t x = 0; x < w; x++) {
            size_t i = (size_t)r * w + x;
            if (!mask[i]) {
                labels[i] = 0;
                continue;
            }
            uint32_t nb[4], k = 0;
            if (x > 0 && labels[i - 1])
                nb[k++] = labels[i - 1];
            if (r > 0) {
                size_t up = i - w;
                if (x > 0 && labels[up - 1])
                    nb[k++] = labels[up - 1];
                if (labels[up])
                    nb[k++] = labels[up];
                if (x + 1 < w && labels[up + 1])
                    nb[k++] = labels[up + 1];
            }
            if (k == 0) {
                parent[next] = next;
                labels[i] = next++;
                continue;
            }
            uint32_t m = nb[0];
            for (uint32_t j = 1; j < k; j++)
                if (nb[j] < m)
                    m = nb[j];
            labels[i] = m;
            for (uint32_t j = 0; j < k; j++)
                uf_union(parent, m, nb[j]);
        }
    }

    /* Flatten: every provisional label points straight at its root ... */
    for (uint32_t l = 1; l < next; l++)
        parent[l] = uf_find(parent, l);
    /* ... give each root a compact id, marked with the top bit (no more
     * uf_find calls after this point) ... */
    uint32_t count = 0;
    for (uint32_t l = 1; l < next; l++)
        if (parent[l] == l)
            parent[l] = ++count | 0x80000000u;
    /* ... and resolve every pixel's label to its root's id. */
    size_t n = (size_t)w * h;
    for (size_t i = 0; i < n; i++) {
        uint32_t l = labels[i];
        if (!l)
            continue;
        if (!(parent[l] & 0x80000000u))
            l = parent[l]; /* the root */
        labels[i] = parent[l] & 0x7fffffffu;
    }
    /* parent[] is no longer needed: reuse it for areas. */
    memset(parent, 0, ((size_t)count + 1) * sizeof *parent);
    for (size_t i = 0; i < n; i++)
        if (labels[i])
            parent[labels[i]]++;
    return count;
}

static void region_details(const fx_image *img, const uint8_t *y, const uint32_t *labels,
                           fx_features *out, const uint32_t ids[FX_MAX_REGIONS])
{
    uint32_t w = img->w, h = img->h;
    double sx[FX_MAX_REGIONS] = {0}, sy[FX_MAX_REGIONS] = {0};
    double sum_y[FX_MAX_REGIONS] = {0}, sum_sat[FX_MAX_REGIONS] = {0};
    for (uint32_t k = 0; k < out->n_kept; k++) {
        fx_region *g = &out->regions[k];
        g->x0 = w;
        g->y0 = h;
    }
    for (uint32_t r = 0; r < h; r++) {
        for (uint32_t x = 0; x < w; x++) {
            size_t i = (size_t)r * w + x;
            uint32_t l = labels[i];
            if (!l)
                continue;
            uint32_t k = 0;
            while (k < out->n_kept && ids[k] != l)
                k++;
            if (k == out->n_kept)
                continue;
            fx_region *g = &out->regions[k];
            if (x < g->x0) g->x0 = x;
            if (x > g->x1) g->x1 = x;
            if (r < g->y0) g->y0 = r;
            if (r > g->y1) g->y1 = r;
            sx[k] += x;
            sy[k] += r;
            sum_y[k] += y[i];
            int bin;
            bool c;
            double hue_deg;
            double sat = pixel_sat(img->rgb + 3 * i, &bin, &c, &hue_deg);
            sum_sat[k] += sat;
            if (k == 0) { /* largest region: joint hue x saturation histogram */
                if (hue_deg < 0) {
                    out->r1_grey++;
                } else {
                    int hb = (int)(hue_deg / 10.0), sb = (int)(sat * 10.0);
                    hb = hb < 0 ? 0 : (hb >= FX_HS_HUE_BINS ? FX_HS_HUE_BINS - 1 : hb);
                    sb = sb < 0 ? 0 : (sb >= FX_HS_SAT_BINS ? FX_HS_SAT_BINS - 1 : sb);
                    out->r1_hs[hb][sb]++;
                }
            }
            bool edge = x == 0 || r == 0 || x + 1 == w || r + 1 == h || labels[i - 1] != l ||
                        labels[i + 1] != l || labels[i - w] != l || labels[i + w] != l;
            if (edge)
                g->perimeter++;
        }
    }
    for (uint32_t k = 0; k < out->n_kept; k++) {
        fx_region *g = &out->regions[k];
        double a = g->area, bw = g->x1 - g->x0 + 1.0, bh = g->y1 - g->y0 + 1.0;
        g->cx = sx[k] / a;
        g->cy = sy[k] / a;
        g->fill = a / (bw * bh);
        g->aspect = bw / bh;
        g->compactness = 4.0 * FX_PI * a / ((double)g->perimeter * g->perimeter);
        g->mean_y = sum_y[k] / a;
        g->mean_sat = sum_sat[k] / a;
    }
}

/* ---------- entry point ---------- */

fx_status fx_compute(const fx_image *img, const fx_bgmodel *bg, const fx_params *p,
                     fx_features *out)
{
    if (!out)
        return FX_ERR_ARGS;
    *out = (fx_features){.otsu_threshold = -1};
    if (!img || !img->rgb || !p || img->w == 0 || img->h == 0 || img->w > FX_MAX_DIM ||
        img->h > FX_MAX_DIM || p->edge_threshold > 2040)
        return FX_ERR_ARGS;
    if (p->mask == FX_MASK_SAUVOLA &&
        (p->sauvola_window < 3 || p->sauvola_window % 2 == 0 || p->sauvola_k < 0 ||
         p->sauvola_k > 1))
        return FX_ERR_ARGS;
    if (p->mask == FX_MASK_KNN) {
        if (!bg || !bg->samples || p->knn_k == 0 || bg->filled < p->knn_k)
            return FX_ERR_ARGS;
        if (bg->w != img->w || bg->h != img->h)
            return FX_ERR_MISMATCH;
    }

    uint32_t w = img->w, h = img->h;
    size_t n = (size_t)w * h;
    size_t n_ii = p->mask == FX_MASK_SAUVOLA ? ((size_t)w + 1) * ((size_t)h + 1) : 0;

    /* One block: [ii][ii2] uint64 (Sauvola only), [labels][parent] uint32, [Y][mask] bytes. */
    size_t bytes = 2 * n_ii * sizeof(uint64_t) + (2 * n + 1) * sizeof(uint32_t) + 2 * n;
    unsigned char *block = malloc(bytes);
    if (!block)
        return FX_ERR_NOMEM;
    uint64_t *ii = (uint64_t *)block;
    uint64_t *ii2 = ii + n_ii;
    uint32_t *labels = (uint32_t *)(ii2 + n_ii);
    uint32_t *parent = labels + n;
    uint8_t *y = (uint8_t *)(parent + n + 1);
    uint8_t *mask = y + n;

    for (size_t i = 0; i < n; i++)
        y[i] = luma(img->rgb + 3 * i);

    out->w = w;
    out->h = h;
    brightness_and_color(img, y, out);
    sobel(y, w, h, p->edge_threshold, &out->edges);

    out->mask_mode = p->mask;
    if (p->mask == FX_MASK_OTSU)
        out->otsu_threshold = mask_otsu(y, n, mask);
    else if (p->mask == FX_MASK_SAUVOLA)
        mask_sauvola(y, w, h, p, ii, ii2, mask);
    else
        mask_knn(y, n, bg, p, mask);

    size_t fg = 0;
    for (size_t i = 0; i < n; i++)
        fg += mask[i];
    out->fg_frac = (double)fg / n;

    uint32_t count = label_regions(mask, w, h, labels, parent);
    const uint32_t *area = parent; /* area[id], id 1..count */

    /* Keep the FX_MAX_REGIONS largest regions with area >= min_area. */
    uint32_t ids[FX_MAX_REGIONS] = {0};
    for (uint32_t id = 1; id <= count; id++) {
        uint32_t a = area[id];
        if (a < p->min_area || a == 0)
            continue;
        out->n_regions++;
        uint32_t k = out->n_kept < FX_MAX_REGIONS ? out->n_kept : FX_MAX_REGIONS - 1;
        if (out->n_kept == FX_MAX_REGIONS && a <= out->regions[k].area)
            continue;
        while (k > 0 && out->regions[k - 1].area < a) {
            out->regions[k] = out->regions[k - 1];
            ids[k] = ids[k - 1];
            k--;
        }
        out->regions[k] = (fx_region){.area = a};
        ids[k] = id;
        if (out->n_kept < FX_MAX_REGIONS)
            out->n_kept++;
    }
    region_details(img, y, labels, out, ids);

    free(block);
    return FX_OK;
}
