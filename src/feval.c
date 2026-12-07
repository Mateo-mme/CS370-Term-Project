#include "feval.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *fe_status_str(fe_status s)
{
    switch (s) {
    case FE_OK:          return "ok";
    case FE_ERR_ARGS:    return "invalid arguments";
    case FE_ERR_OPEN:    return "cannot open file";
    case FE_ERR_PARSE:   return "parse error";
    case FE_ERR_TOO_FEW: return "need at least one bird and one none frame";
    case FE_ERR_NOMEM:   return "out of memory or size limit exceeded";
    }
    return "unknown status";
}

const char *fe_label_str(fe_label l)
{
    switch (l) {
    case FE_NONE: return "none";
    case FE_BIRD: return "bird";
    case FE_SKIP: return "skip";
    case FE_UNLABELLED: break;
    }
    return "unlabelled";
}

static void set_err(char *err, size_t errlen, const char *fmt, ...)
{
    if (!err || !errlen)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

/* ---------- CSV ---------- */

int fe_split_csv(char *line, char **fields, int max_fields)
{
    int n = 0;
    char *r = line;
    for (;;) {
        if (n == max_fields)
            return -1;
        if (*r == '"') {
            /* Quoted field: unquote in place. */
            char *w = ++r;
            fields[n++] = w;
            for (;;) {
                if (*r == '\0')
                    return -1; /* unterminated */
                if (*r == '"') {
                    if (r[1] == '"') {
                        *w++ = '"';
                        r += 2;
                        continue;
                    }
                    r++;
                    break;
                }
                *w++ = *r++;
            }
            if (*r != ',' && *r != '\0')
                return -1; /* text after the closing quote */
            char end = *r;
            *w = '\0';
            if (end == '\0')
                return n;
            r++;
        } else {
            fields[n++] = r;
            while (*r && *r != ',') {
                if (*r == '"')
                    return -1; /* quote inside an unquoted field */
                r++;
            }
            if (*r == '\0')
                return n;
            *r++ = '\0';
        }
    }
}

/* Reads one line (without "\n" or "\r\n") into *buf. Returns its length,
 * -1 at EOF, -2 if longer than FE_MAX_LINE, -3 on allocation failure. */
static long read_line(FILE *f, char **buf, size_t *cap)
{
    errno = 0;
    ssize_t len = getline(buf, cap, f);
    if (len < 0)
        return errno == ENOMEM ? -3 : -1;
    if ((size_t)len > FE_MAX_LINE)
        return -2;
    while (len > 0 && ((*buf)[len - 1] == '\n' || (*buf)[len - 1] == '\r'))
        (*buf)[--len] = '\0';
    return len;
}

/* ---------- labels ---------- */

void fe_squeeze_slashes(char *path)
{
    char *w = path;
    for (const char *r = path; *r; r++)
        if (!(*r == '/' && w > path && w[-1] == '/'))
            *w++ = *r;
    *w = '\0';
}

void fe_labels_free(fe_labels *L)
{
    if (!L)
        return;
    for (size_t i = 0; i < L->n; i++)
        free(L->e[i].path);
    free(L->e);
    *L = (fe_labels){0};
}

fe_status fe_labels_add(fe_labels *L, const char *path, const char *label, unsigned line,
                        char *err, size_t errlen)
{
    fe_label l;
    if (strcmp(label, "bird") == 0)
        l = FE_BIRD;
    else if (strcmp(label, "none") == 0)
        l = FE_NONE;
    else if (strcmp(label, "skip") == 0)
        l = FE_SKIP;
    else {
        set_err(err, errlen, "line %u: label must be bird, none or skip, not \"%s\"", line, label);
        return FE_ERR_PARSE;
    }
    if (*path == '\0') {
        set_err(err, errlen, "line %u: empty path", line);
        return FE_ERR_PARSE;
    }
    char *p = strdup(path);
    if (!p)
        return FE_ERR_NOMEM;
    fe_squeeze_slashes(p); /* "a//b/" and "a/b/" are the same entry */
    for (size_t i = 0; i < L->n; i++) {
        if (strcmp(L->e[i].path, p) == 0) {
            set_err(err, errlen, "line %u: duplicate path (first on line %u)", line, L->e[i].line);
            free(p);
            return FE_ERR_PARSE;
        }
    }
    if (L->n == L->cap) {
        size_t cap = L->cap ? 2 * L->cap : 16;
        fe_label_entry *e = realloc(L->e, cap * sizeof *e);
        if (!e) {
            free(p);
            return FE_ERR_NOMEM;
        }
        L->e = e;
        L->cap = cap;
    }
    size_t len = strlen(p);
    L->e[L->n++] = (fe_label_entry){
        .path = p, .label = l, .is_dir = p[len - 1] == '/', .line = line, .used = false};
    return FE_OK;
}

fe_status fe_labels_load(const char *path, fe_labels *L, char *err, size_t errlen)
{
    if (!L)
        return FE_ERR_ARGS;
    *L = (fe_labels){0};
    if (!path) {
        set_err(err, errlen, "no labels file");
        return FE_ERR_ARGS;
    }
    FILE *f = fopen(path, "r");
    if (!f) {
        set_err(err, errlen, "%s: %s", path, strerror(errno));
        return FE_ERR_OPEN;
    }
    char *buf = NULL;
    size_t cap = 0;
    unsigned lineno = 0;
    fe_status s = FE_OK;
    long len;
    char sub[256];
    bool first = true; /* first non-comment line may be the header */
    while (s == FE_OK && (len = read_line(f, &buf, &cap)) != -1) {
        lineno++;
        if (len == -2 || len == -3) {
            set_err(err, errlen, "%s:%u: line too long or out of memory", path, lineno);
            s = FE_ERR_NOMEM;
            break;
        }
        if (len == 0 || buf[0] == '#')
            continue;
        char *fields[3];
        int nf = fe_split_csv(buf, fields, 3);
        if (nf != 2) {
            set_err(err, errlen, "%s:%u: expected \"path,label\"", path, lineno);
            s = FE_ERR_PARSE;
            break;
        }
        bool header = first && strcmp(fields[0], "path") == 0 && strcmp(fields[1], "label") == 0;
        first = false;
        if (header)
            continue;
        s = fe_labels_add(L, fields[0], fields[1], lineno, sub, sizeof sub);
        if (s != FE_OK)
            set_err(err, errlen, "%s: %s", path, s == FE_ERR_NOMEM ? "out of memory" : sub);
    }
    free(buf);
    fclose(f);
    if (s != FE_OK)
        fe_labels_free(L);
    return s;
}

static fe_label lookup_squeezed(fe_labels *L, const char *frame_path);

fe_label fe_labels_lookup(fe_labels *L, const char *frame_path)
{
    if (!strstr(frame_path, "//"))
        return lookup_squeezed(L, frame_path);
    char *p = strdup(frame_path);
    if (!p)
        return FE_UNLABELLED; /* reported as unlabelled; cannot happen in practice */
    fe_squeeze_slashes(p);
    fe_label l = lookup_squeezed(L, p);
    free(p);
    return l;
}

static fe_label lookup_squeezed(fe_labels *L, const char *frame_path)
{
    const char *slash = strrchr(frame_path, '/');
    size_t dirlen = slash ? (size_t)(slash - frame_path) + 1 : 0;
    fe_label_entry *dir = NULL;
    for (size_t i = 0; i < L->n; i++) {
        fe_label_entry *e = &L->e[i];
        if (!e->is_dir) {
            if (strcmp(e->path, frame_path) == 0) {
                e->used = true;
                return e->label;
            }
        } else if (!dir && dirlen && strlen(e->path) == dirlen &&
                   strncmp(e->path, frame_path, dirlen) == 0) {
            dir = e;
        }
    }
    if (dir) {
        dir->used = true;
        return dir->label;
    }
    return FE_UNLABELLED;
}

/* ---------- feature table ---------- */

void fe_table_free(fe_table *t)
{
    if (!t)
        return;
    for (size_t i = 0; i < t->ncols; i++)
        free(t->colnames[i]);
    free(t->colnames);
    for (size_t i = 0; i < t->nruns; i++)
        free(t->runs[i]);
    free(t->runs);
    free(t->vals);
    free(t->label);
    free(t->run);
    *t = (fe_table){0};
}

bool fe_is_feature_column(const char *name)
{
    static const char *const skip[] = {"path", "status", "w", "h", "mask", "ms"};
    for (size_t i = 0; i < sizeof skip / sizeof skip[0]; i++)
        if (strcmp(name, skip[i]) == 0)
            return false;
    return true;
}

/* Index of the frame's directory in t->runs (added if new), or -1 on ENOMEM. */
static long intern_run(fe_table *t, const char *frame_path)
{
    const char *slash = strrchr(frame_path, '/');
    size_t len = slash ? (size_t)(slash - frame_path) : 0;
    for (size_t i = 0; i < t->nruns; i++)
        if (strlen(t->runs[i]) == len && strncmp(t->runs[i], frame_path, len) == 0)
            return (long)i;
    if (t->nruns == t->runcap) {
        size_t cap = t->runcap ? 2 * t->runcap : 8;
        char **r = realloc(t->runs, cap * sizeof *r);
        if (!r)
            return -1;
        t->runs = r;
        t->runcap = cap;
    }
    char *name = malloc(len + 1);
    if (!name)
        return -1;
    memcpy(name, frame_path, len);
    name[len] = '\0';
    t->runs[t->nruns] = name;
    return (long)t->nruns++;
}

static bool grow_rows(fe_table *t)
{
    if (t->nrows < t->cap)
        return true;
    if (t->cap >= FE_MAX_ROWS)
        return false;
    size_t cap = t->cap ? 2 * t->cap : 256;
    if (cap > FE_MAX_ROWS)
        cap = FE_MAX_ROWS;
    double *v = realloc(t->vals, cap * t->ncols * sizeof *v);
    if (!v)
        return false;
    t->vals = v;
    fe_label *l = realloc(t->label, cap * sizeof *l);
    if (!l)
        return false;
    t->label = l;
    uint32_t *r = realloc(t->run, cap * sizeof *r);
    if (!r)
        return false;
    t->run = r;
    t->cap = cap;
    return true;
}

static double parse_number(const char *s)
{
    if (*s == '\0')
        return NAN;
    char *end;
    double v = strtod(s, &end);
    return (*end == '\0' && isfinite(v)) ? v : NAN;
}

fe_status fe_table_load(const char *path, fe_labels *L, fe_table *t, char *err, size_t errlen)
{
    if (!t)
        return FE_ERR_ARGS;
    *t = (fe_table){0};
    if (!path || !L) {
        set_err(err, errlen, "missing features file or labels");
        return FE_ERR_ARGS;
    }
    FILE *f = fopen(path, "r");
    if (!f) {
        set_err(err, errlen, "%s: %s", path, strerror(errno));
        return FE_ERR_OPEN;
    }
    char *buf = NULL;
    size_t cap = 0;
    unsigned lineno = 0;
    fe_status s = FE_OK;
    char *fields[FE_MAX_COLS + 1];
    long path_col = -1, status_col = -1, mask_col = -1;
    long len;

    while ((len = read_line(f, &buf, &cap)) != -1) {
        lineno++;
        if (len < -1) {
            set_err(err, errlen, "%s:%u: line too long or out of memory", path, lineno);
            s = FE_ERR_NOMEM;
            break;
        }
        int nf = fe_split_csv(buf, fields, FE_MAX_COLS + 1);
        if (nf < 0 || nf > FE_MAX_COLS) {
            set_err(err, errlen, "%s:%u: malformed CSV or more than %d columns", path, lineno,
                    FE_MAX_COLS);
            s = FE_ERR_PARSE;
            break;
        }
        if (lineno == 1) {
            t->colnames = calloc((size_t)nf, sizeof *t->colnames);
            if (!t->colnames) {
                s = FE_ERR_NOMEM;
                break;
            }
            for (int k = 0; k < nf; k++) {
                t->colnames[k] = strdup(fields[k]);
                if (!t->colnames[k]) {
                    s = FE_ERR_NOMEM;
                    break;
                }
                t->ncols = (size_t)k + 1;
                if (strcmp(fields[k], "path") == 0)
                    path_col = k;
                else if (strcmp(fields[k], "status") == 0)
                    status_col = k;
                else if (strcmp(fields[k], "mask") == 0)
                    mask_col = k;
            }
            if (s != FE_OK)
                break;
            if (path_col < 0 || status_col < 0) {
                set_err(err, errlen,
                        "%s:1: not a crop_features frame CSV (needs path and status columns; "
                        "--regions output is per region)",
                        path);
                s = FE_ERR_PARSE;
                break;
            }
            continue;
        }
        if ((size_t)nf != t->ncols) {
            set_err(err, errlen, "%s:%u: %d fields, header has %zu", path, lineno, nf, t->ncols);
            s = FE_ERR_PARSE;
            break;
        }
        if (strcmp(fields[status_col], "ok") != 0) {
            t->n_dropped++;
            continue;
        }
        fe_squeeze_slashes(fields[path_col]); /* also gives one run name per directory */
        fe_label l = fe_labels_lookup(L, fields[path_col]);
        if (l == FE_UNLABELLED) {
            t->n_unlabelled++;
            continue;
        }
        if (l == FE_SKIP) {
            t->n_skip++;
            continue;
        }
        if (!grow_rows(t)) {
            set_err(err, errlen, "%s:%u: out of memory or more than %u rows", path, lineno,
                    FE_MAX_ROWS);
            s = FE_ERR_NOMEM;
            break;
        }
        long run = intern_run(t, fields[path_col]);
        if (run < 0) {
            s = FE_ERR_NOMEM;
            break;
        }
        double *row = t->vals + t->nrows * t->ncols;
        for (size_t k = 0; k < t->ncols; k++)
            row[k] = parse_number(fields[k]);
        if (mask_col >= 0 && strcmp(fields[mask_col], "knn") == 0)
            t->saw_knn = true;
        t->label[t->nrows] = l;
        t->run[t->nrows] = (uint32_t)run;
        t->nrows++;
    }
    if (s == FE_OK && lineno == 0) {
        set_err(err, errlen, "%s: empty file", path);
        s = FE_ERR_PARSE;
    }
    if (s == FE_ERR_NOMEM && err && !*err)
        set_err(err, errlen, "%s:%u: out of memory", path, lineno);
    free(buf);
    fclose(f);
    if (s != FE_OK)
        fe_table_free(t);
    return s;
}

/* ---------- evaluation ---------- */

static int cmp_sample(const void *a, const void *b)
{
    double x = ((const fe_sample *)a)->v, y = ((const fe_sample *)b)->v;
    return (x > y) - (x < y);
}

void fe_auc_sorted(const fe_sample *s, size_t n, double *auc, int *dir)
{
    size_t nb = 0;
    double rank_sum = 0;
    for (size_t i = 0; i < n;) {
        size_t j = i, birds = 0;
        while (j < n && s[j].v == s[i].v) {
            birds += s[j].label == FE_BIRD;
            j++;
        }
        /* positions i+1..j share the mid-rank */
        rank_sum += birds * ((double)(i + 1) + (double)j) / 2.0;
        nb += birds;
        i = j;
    }
    size_t nn = n - nb;
    if (nb == 0 || nn == 0) {
        *auc = NAN;
        *dir = 1;
        return;
    }
    double p = (rank_sum - (double)nb * (nb + 1) / 2.0) / ((double)nb * nn);
    *dir = p >= 0.5 ? 1 : -1;
    *auc = p >= 0.5 ? p : 1.0 - p;
}

double fe_best_threshold_sorted(const fe_sample *s, size_t n, int dir, double *t)
{
    size_t nb = 0;
    for (size_t i = 0; i < n; i++)
        nb += s[i].label == FE_BIRD;
    size_t nn = n - nb;
    *t = NAN;
    if (nb == 0 || nn == 0)
        return 0.5;
    double best = 0.5;
    size_t bird_below = 0, none_below = 0;
    for (size_t i = 0; i < n;) {
        size_t j = i;
        while (j < n && s[j].v == s[i].v) {
            if (s[j].label == FE_BIRD)
                bird_below++;
            else
                none_below++;
            j++;
        }
        if (j == n)
            break;
        /* threshold between s[j-1].v and s[j].v */
        double tpr, tnr;
        if (dir > 0) {
            tpr = (double)(nb - bird_below) / nb;
            tnr = (double)none_below / nn;
        } else {
            tpr = (double)bird_below / nb;
            tnr = (double)(nn - none_below) / nn;
        }
        double bacc = (tpr + tnr) / 2.0;
        if (bacc > best) {
            best = bacc;
            *t = (s[j - 1].v + s[j].v) / 2.0;
        }
        i = j;
    }
    return best;
}

static void class_stats(const fe_sample *s, size_t n, fe_label l, size_t *count, double *mean,
                        double *sd, double *mn, double *mx)
{
    double sum = 0, sum2 = 0;
    size_t k = 0;
    *mn = INFINITY;
    *mx = -INFINITY;
    for (size_t i = 0; i < n; i++) {
        if (s[i].label != l)
            continue;
        double v = s[i].v;
        sum += v;
        sum2 += v * v;
        if (v < *mn) *mn = v;
        if (v > *mx) *mx = v;
        k++;
    }
    *count = k;
    if (k == 0) {
        *mean = *sd = *mn = *mx = NAN;
        return;
    }
    *mean = sum / k;
    double var = k > 1 ? (sum2 - k * *mean * *mean) / (k - 1) : 0.0;
    *sd = var > 0 ? sqrt(var) : 0.0;
}

fe_status fe_evaluate(fe_sample *s, size_t n, fe_result *out)
{
    if (!out)
        return FE_ERR_ARGS;
    *out = (fe_result){.auc = NAN, .dir = 1, .threshold = NAN, .bacc_in = NAN, .bacc_loro = NAN};
    if (!s && n)
        return FE_ERR_ARGS;
    class_stats(s, n, FE_BIRD, &out->n_bird, &out->mean_bird, &out->sd_bird, &out->min_bird,
                &out->max_bird);
    class_stats(s, n, FE_NONE, &out->n_none, &out->mean_none, &out->sd_none, &out->min_none,
                &out->max_none);
    if (out->n_bird == 0 || out->n_none == 0)
        return FE_ERR_TOO_FEW;

    qsort(s, n, sizeof *s, cmp_sample);
    fe_auc_sorted(s, n, &out->auc, &out->dir);
    out->bacc_in = fe_best_threshold_sorted(s, n, out->dir, &out->threshold);

    /* Leave one run out: pick direction and threshold on the other runs. */
    uint32_t nruns = 0;
    for (size_t i = 0; i < n; i++)
        if (s[i].run + 1 > nruns)
            nruns = s[i].run + 1;
    fe_sample *train = malloc(n * sizeof *train);
    if (!train)
        return FE_ERR_NOMEM;
    size_t tp = 0, fn = 0, tn = 0, fp = 0;
    for (uint32_t r = 0; r < nruns; r++) {
        size_t m = 0, in_run = 0;
        for (size_t i = 0; i < n; i++) {
            if (s[i].run == r)
                in_run++;
            else
                train[m++] = s[i]; /* stays sorted */
        }
        if (in_run == 0)
            continue;
        double auc, t;
        int dir;
        fe_auc_sorted(train, m, &auc, &dir);
        if (isnan(auc)) {
            out->folds_skipped++;
            continue;
        }
        fe_best_threshold_sorted(train, m, dir, &t);
        out->folds_used++;
        for (size_t i = 0; i < n; i++) {
            if (s[i].run != r)
                continue;
            /* No useful split in training: predict none. */
            bool bird = !isnan(t) && (dir > 0 ? s[i].v > t : s[i].v < t);
            if (s[i].label == FE_BIRD)
                bird ? tp++ : fn++;
            else
                bird ? fp++ : tn++;
        }
    }
    free(train);
    if (tp + fn > 0 && tn + fp > 0)
        out->bacc_loro = ((double)tp / (tp + fn) + (double)tn / (tn + fp)) / 2.0;
    return FE_OK;
}
