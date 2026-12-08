/* Visual features of one extracted frame (Phase 8, slice 2).
 *
 * Reads a binary PPM (P6) frame and computes pixel-level features that might
 * help separate a bird from the background: brightness/contrast, colour,
 * edges, a foreground mask (Otsu, Sauvola, or a KNN background model) and the
 * size/shape of the largest connected regions.
 *
 * This is measurement only: there is no bird/not-bird decision, no trained
 * or downloaded model, and no link to the camera or GPIO code. Plain C17 +
 * libm; no image libraries. */
#ifndef IMGFEAT_H
#define IMGFEAT_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    FX_OK = 0,
    FX_ERR_ARGS,       /* bad parameters, or KNN mode without a usable model */
    FX_ERR_OPEN,       /* missing, not a regular file, or unreadable */
    FX_ERR_FORMAT,     /* not P6, maxval not 255, or malformed header */
    FX_ERR_SIZE,       /* width/height 0 or > FX_MAX_DIM */
    FX_ERR_TRUNCATED,  /* fewer pixel bytes than the header promises */
    FX_ERR_NOMEM,      /* allocation failed */
    FX_ERR_MISMATCH    /* background model and frame differ in size */
} fx_status;

const char *fx_status_str(fx_status s);

#define FX_MAX_DIM 4096u

typedef struct {
    uint32_t w, h;
    uint8_t *rgb; /* w*h*3 bytes, row-major RGB; owned, release with fx_image_free */
} fx_image;

/* Loads a P6 PPM with maxval 255 ('#' comments allowed in the header).
 * On any error img->rgb is NULL (nothing to free) and *err holds errno for
 * FX_ERR_OPEN. err may be NULL. */
fx_status fx_load_ppm(const char *path, fx_image *img, int *err);
void fx_image_free(fx_image *img);

typedef enum { FX_MASK_OTSU, FX_MASK_SAUVOLA, FX_MASK_KNN } fx_mask_mode;

typedef struct {
    fx_mask_mode mask;           /* default FX_MASK_SAUVOLA */
    uint16_t     edge_threshold; /* Sobel |gx|+|gy| above this is an edge (default 100; max 2040) */
    uint8_t      knn_radius;     /* KNN: |Y - sample| <= radius matches (default 20) */
    uint8_t      knn_k;          /* KNN: foreground if fewer than k samples match (default 2) */
    uint32_t     sauvola_window; /* odd window side in pixels (default 25) */
    double       sauvola_k;      /* default 0.3 */
    uint32_t     min_area;       /* regions smaller than this are ignored (default 30 px) */
} fx_params;

void fx_params_default(fx_params *p);

typedef struct {
    double  mean, stddev;          /* luma Y = (77R + 150G + 29B) >> 8, 0..255 */
    uint8_t min, max, p05, p50, p95;
    double  dark_frac;             /* Y < 16 */
    double  bright_frac;           /* Y > 239 */
} fx_brightness;

#define FX_HUE_BINS 12 /* 30 degrees each; bin 0 is red, 4 green, 8 blue */

typedef struct {
    double mean_r, mean_g, mean_b; /* 0..255 */
    double mean_sat;               /* HSV saturation, 0..1 */
    double colorful_frac;          /* pixels with S > 0.2 and V > 0.1 */
    double hue_frac[FX_HUE_BINS];  /* hue histogram of colourful pixels; sums to 1 (or 0) */
} fx_color;

typedef struct {
    double mean_mag;  /* mean Sobel |gx|+|gy| over interior pixels, 0..2040 */
    double edge_frac; /* interior pixels with magnitude > edge_threshold */
} fx_edges;

typedef struct {
    uint32_t area;       /* pixels */
    uint32_t perimeter;  /* region pixels with a 4-neighbour outside the region */
    uint32_t x0, y0, x1, y1; /* inclusive bounding box */
    double   cx, cy;     /* centroid */
    double   fill;       /* area / bounding-box area, 0..1 */
    double   aspect;     /* bbox width / height */
    double   compactness; /* 4*pi*area / perimeter^2: ~0.8 for a filled square, lower when thin or ragged */
    double   mean_y;     /* mean luma inside the region */
    double   mean_sat;   /* mean saturation inside the region */
} fx_region;

#define FX_MAX_REGIONS 8

/* Joint hue x saturation histogram of the largest region (input for a skin
 * test in classify.c; no threshold here). Hue in 10-degree bins, HSV
 * saturation in 0.1 bins (1.0 goes to the last bin). */
#define FX_HS_HUE_BINS 36
#define FX_HS_SAT_BINS 10

typedef struct {
    uint32_t      w, h;
    fx_brightness bright;
    fx_color      color;
    fx_edges      edges;
    fx_mask_mode  mask_mode;
    int           otsu_threshold; /* -1 unless FX_MASK_OTSU found a threshold */
    double        fg_frac;        /* foreground pixels / all pixels */
    uint32_t      n_regions;      /* regions with area >= min_area */
    uint32_t      n_kept;         /* entries filled in regions[] */
    fx_region     regions[FX_MAX_REGIONS]; /* largest first */
    /* regions[0] only; all zero if n_kept == 0. Every r1 pixel is counted
     * once: sum(r1_hs) + r1_grey == regions[0].area. */
    uint32_t      r1_hs[FX_HS_HUE_BINS][FX_HS_SAT_BINS];
    uint32_t      r1_grey; /* r1 pixels with R == G == B (no hue) */
} fx_features;

/* KNN background model: n_samples luma samples per pixel, taken from frames
 * of the empty scene (fixed camera). It is not updated by fx_compute. */
typedef struct {
    uint32_t w, h, n_samples, filled;
    uint8_t *samples; /* n_samples * w * h, sample-major; owned */
} fx_bgmodel;

/* n_samples 1..64. On error m->samples is NULL. */
fx_status fx_bg_init(fx_bgmodel *m, uint32_t w, uint32_t h, uint32_t n_samples);
/* Adds a frame; after n_samples frames the oldest slot is replaced (round-robin). */
fx_status fx_bg_add(fx_bgmodel *m, const fx_image *frame);
void fx_bg_free(fx_bgmodel *m);

/* Computes all features of img. bg is required for FX_MASK_KNN (it must hold
 * at least knn_k frames) and ignored otherwise. All temporary memory is a
 * single block freed before returning, on success and on every error. */
fx_status fx_compute(const fx_image *img, const fx_bgmodel *bg, const fx_params *p,
                     fx_features *out);

#endif
