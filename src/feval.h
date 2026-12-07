/* Feature evaluation against hand labels (Phase 8, slice 3).
 *
 * Joins a crop_features frame CSV with a labels file (bird / none / skip)
 * and measures, per feature column, how well that single feature separates
 * the two classes: per-class statistics, AUC (Mann-Whitney), the best single
 * threshold (in-sample, optimistic) and leave-one-run-out balanced accuracy.
 *
 * Measurement only: nothing here labels new frames or makes a bird/not-bird
 * decision. Pure C17 + libm; no processes, no GPIO, no camera. */
#ifndef FEVAL_H
#define FEVAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    FE_OK = 0,
    FE_ERR_ARGS,    /* 1: bad arguments */
    FE_ERR_OPEN,    /* 2: a file cannot be opened or read */
    FE_ERR_PARSE,   /* 3: malformed CSV or labels file (err text has file:line) */
    FE_ERR_TOO_FEW, /* 4: no bird or no none frame to compare */
    FE_ERR_NOMEM    /* 5: allocation failed or a size limit was exceeded */
} fe_status;

const char *fe_status_str(fe_status s);

#define FE_MAX_COLS 64
#define FE_MAX_LINE (1u << 20)   /* bytes per line */
#define FE_MAX_ROWS 1000000u

/* Splits one CSV record in place (RFC 4180 quoting; no embedded newlines; the
 * line must not contain its trailing newline). fields[k] point into line.
 * Returns the number of fields, or -1 on bad quoting or more than max_fields. */
int fe_split_csv(char *line, char **fields, int max_fields);

/* ---------- labels ---------- */

typedef enum { FE_UNLABELLED = -1, FE_NONE = 0, FE_BIRD = 1, FE_SKIP = 2 } fe_label;

const char *fe_label_str(fe_label l);

typedef struct {
    char    *path;   /* owned; directory entries end in '/' */
    fe_label label;
    bool     is_dir;
    unsigned line;   /* line in the labels file */
    bool     used;   /* matched at least one frame */
} fe_label_entry;

typedef struct {
    fe_label_entry *e;
    size_t          n, cap;
} fe_labels;

/* Labels file: "path,label" per line; an optional "path,label" header; blank
 * lines and lines starting with '#' are ignored. A path ending in '/' labels
 * every frame directly inside that directory; a frame line overrides it.
 * label is bird, none or skip. Duplicate paths are an error.
 * On error L is left empty and err holds "file:line: reason". */
fe_status fe_labels_load(const char *path, fe_labels *L, char *err, size_t errlen);
/* Adds one already-split entry (used by fe_labels_load and the tests). */
fe_status fe_labels_add(fe_labels *L, const char *path, const char *label, unsigned line,
                        char *err, size_t errlen);
/* Exact frame entry first, then the entry for the frame's directory.
 * Marks the matching entry used. Repeated '/' are treated as one, in label
 * paths and frame paths alike ("run//frame_1.ppm" matches "run/"). */
fe_label fe_labels_lookup(fe_labels *L, const char *frame_path);

/* Collapses runs of '/' into one, in place ("a//b///c" -> "a/b/c"). */
void fe_squeeze_slashes(char *path);
void fe_labels_free(fe_labels *L);

/* ---------- feature table ---------- */

typedef struct {
    size_t    ncols;
    char    **colnames;   /* owned */
    size_t    nrows, cap;
    double   *vals;       /* nrows * ncols; NaN = empty or not a number */
    fe_label *label;      /* FE_BIRD or FE_NONE only */
    uint32_t *run;        /* index into runs[] */
    size_t    nruns, runcap;
    char    **runs;       /* owned; directory part of each frame path */
    /* rows not stored: */
    size_t    n_dropped;     /* status != ok */
    size_t    n_unlabelled;  /* no label entry matched */
    size_t    n_skip;        /* labelled skip */
    bool      saw_knn;       /* a row had mask=knn */
} fe_table;

/* Reads a crop_features frame CSV (it must have path and status columns:
 * the --regions output is rejected) and keeps the rows labelled bird or none.
 * On error t is left empty and err holds "file:line: reason". */
fe_status fe_table_load(const char *path, fe_labels *L, fe_table *t, char *err, size_t errlen);
void fe_table_free(fe_table *t);

/* True for columns that are features: not path, status, w, h, mask or ms. */
bool fe_is_feature_column(const char *name);

/* ---------- evaluation ---------- */

typedef struct {
    double   v;
    fe_label label;  /* FE_BIRD or FE_NONE */
    uint32_t run;
} fe_sample;

typedef struct {
    size_t   n_bird, n_none;
    double   mean_bird, sd_bird, min_bird, max_bird;
    double   mean_none, sd_none, min_none, max_none;
    double   auc;        /* separation, 0.5..1: max(P, 1-P), P = P(bird > none) + ties/2 */
    int      dir;        /* +1: bird frames score higher; -1: lower */
    double   threshold;  /* best in-sample midpoint threshold; NaN if none beats 0.5 */
    double   bacc_in;    /* balanced accuracy of that threshold on the same data */
    double   bacc_loro;  /* pooled leave-one-run-out balanced accuracy; NaN if not computable */
    unsigned folds_used, folds_skipped;
} fe_result;

/* AUC and direction of n samples sorted ascending by v. */
void fe_auc_sorted(const fe_sample *s, size_t n, double *auc, int *dir);
/* Best threshold in direction dir on samples sorted ascending by v.
 * dir +1 predicts bird when v > t, -1 when v < t. Lowest t wins ties.
 * Returns the balanced accuracy (0.5 and *t = NaN if no split helps). */
double fe_best_threshold_sorted(const fe_sample *s, size_t n, int dir, double *t);

/* Evaluates one feature. Sorts s in place. FE_ERR_TOO_FEW (with counts and
 * class statistics filled) if either class is empty. */
fe_status fe_evaluate(fe_sample *s, size_t n, fe_result *out);

#endif
