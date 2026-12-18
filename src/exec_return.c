#define _GNU_SOURCE
#include "gdb_internal.h"

#include <strings.h>

/* ---------------- RETURN ---------------- */

typedef struct {
    value_t *vals; /* nret values */
} outrow_t;

typedef struct {
    outrow_t *r;
    int n, cap;
    binding_t *rows; /* parallel bindings (for ORDER BY expressions) */
} result_t;

static void result_free(result_t *res) {
    free(res->r);
    free(res->rows);
    res->r = NULL;
    res->rows = NULL;
    res->n = res->cap = 0;
}

static outrow_t *result_add(result_t *res, binding_t **row_out) {
    if (res->n == res->cap) {
        int nc = res->cap ? res->cap * 2 : 16;
        outrow_t *nr = realloc(res->r, (size_t)nc * sizeof(outrow_t));
        if (!nr) return NULL;
        res->r = nr;
        binding_t *nrow = realloc(res->rows, (size_t)nc * sizeof(binding_t));
        if (!nrow) return NULL;
        res->rows = nrow;
        res->cap = nc;
    }
    outrow_t *o = &res->r[res->n];
    memset(o, 0, sizeof *o);
    if (row_out) *row_out = &res->rows[res->n];
    res->n++;
    return o;
}

static value_t agg_compute(db_t *db, const expr_t *e, binding_t *rows, int nr, int *err) {
    if (e->agg == AGG_COUNT_STAR) return gdb_val_int(nr);
    long long cnt = 0, isum = 0, nsum = 0;
    long long imin = 0, imax = 0;
    int have = 0;
    value_t vmin = gdb_val_null(), vmax = gdb_val_null();
    double dsum = 0;
    int numeric = 1;
    for (int i = 0; i < nr; i++) {
        value_t v = eval_expr(db, e->a, &rows[i], err);
        if (*err) return gdb_val_null();
        if (v.t == V_NULL) continue;
        cnt++;
        if (e->agg == AGG_COUNT) continue;
        if (v.t != V_INT) numeric = 0;
        else { isum += v.i; dsum += (double)v.i; nsum++; }
        if (!have) { vmin = vmax = v; imin = imax = v.i; have = 1; }
        else {
            if (gdb_val_cmp(&v, &vmin) < 0) vmin = v;
            if (gdb_val_cmp(&v, &vmax) > 0) vmax = v;
            if (v.t == V_INT) { if (v.i < imin) imin = v.i; if (v.i > imax) imax = v.i; }
        }
    }
    (void)imin; (void)imax;
    switch (e->agg) {
    case AGG_COUNT: return gdb_val_int(cnt);
    case AGG_SUM:
        if (!numeric || nsum == 0) return gdb_val_null();
        return gdb_val_int(isum);
    case AGG_AVG:
        if (nsum == 0) return gdb_val_null();
        return gdb_val_int((long long)(dsum / (double)nsum));
    case AGG_MIN: return vmin;
    case AGG_MAX: return vmax;
    default: return gdb_val_null();
    }
}

static int cmp_outrow(db_t *db, const stmt_t *st, const result_t *res, int a, int b, const value_t *keys, int nk, int *err) {
    (void)err;
    for (int k = 0; k < nk; k++) {
        int c = gdb_val_cmp(&keys[a * nk + k], &keys[b * nk + k]);
        if (c != 0) return st->order_desc[k] ? -c : c;
    }
    (void)db; (void)res;
    return 0;
}

/* stable merge sort of row indices by ORDER BY keys */
static void sort_order(db_t *db, const stmt_t *st, const result_t *res, int *idx, int n,
                       const value_t *keys, int nk, int *err) {
    if (n < 2) return;
    int *tmp = malloc((size_t)n * sizeof(int));
    if (!tmp) { *err = 1; return; }
    for (int width = 1; width < n; width *= 2) {
        for (int lo = 0; lo < n; lo += 2 * width) {
            int mid = lo + width < n ? lo + width : n;
            int hi = lo + 2 * width < n ? lo + 2 * width : n;
            int i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                if (cmp_outrow(db, st, res, idx[i], idx[j], keys, nk, err) <= 0) tmp[k++] = idx[i++];
                else tmp[k++] = idx[j++];
            }
            while (i < mid) tmp[k++] = idx[i++];
            while (j < hi) tmp[k++] = idx[j++];
        }
        memcpy(idx, tmp, (size_t)n * sizeof(int));
    }
    free(tmp);
}

static void format_val(const value_t *v, char *buf, size_t cap) {
    gdb_val_format(v, buf, cap);
}

int emit_return(db_t *db, stmt_t *st, binding_t *rows, int nrows, sbuf_t *out) {
    int err = 0, rc = -1;
    int has_agg = 0;
    for (int i = 0; i < st->nret; i++)
        if (expr_has_agg(st->ret[i].e)) has_agg = 1;
    result_t res;
    memset(&res, 0, sizeof res);
    value_t *okeys = NULL; /* norder values per output row */
    int *idx = NULL;

    if (!has_agg) {
        for (int r = 0; r < nrows; r++) {
            binding_t *rb = NULL;
            outrow_t *o = result_add(&res, &rb);
            if (!o) { db_set_err(db, "out of memory"); goto done; }
            *rb = rows[r];
            o->vals = malloc((size_t)st->nret * sizeof(value_t));
            if (!o->vals) { db_set_err(db, "out of memory"); goto done; }
            for (int i = 0; i < st->nret; i++) {
                o->vals[i] = eval_expr(db, st->ret[i].e, &rows[r], &err);
                if (err) goto done;
            }
        }
    } else {
        /* group rows by the values of the non-aggregate RETURN items */
        int is_agg_item[32];
        int ngroup = 0;
        int *group_of = NULL; /* per input row -> group index */
        outrow_t *groups = NULL;
        binding_t *gfirst = NULL;
        int gcap = 0;
        int cap = 0;
        for (int i = 0; i < st->nret; i++) is_agg_item[i] = expr_has_agg(st->ret[i].e);
        /* validate ORDER BY does not contain a bare aggregate that is not a column */
        for (int k = 0; k < st->norder; k++) {
            if (expr_has_agg(st->order[k].e)) {
                int found = 0;
                if (st->order[k].e->t == E_VAR) {
                    for (int i = 0; i < st->nret; i++)
                        if (strcasecmp(st->order[k].name, st->ret[i].name) == 0) found = 1;
                }
                if (!found) {
                    db_set_err(db, "ORDER BY aggregate must reference a RETURN alias");
                    goto done;
                }
            }
        }
        (void)gcap;
        group_of = malloc((size_t)(nrows ? nrows : 1) * sizeof(int));
        if (!group_of) { db_set_err(db, "out of memory"); goto done; }
        for (int r = 0; r < nrows; r++) {
            value_t key[32];
            for (int i = 0; i < st->nret; i++) {
                key[i] = is_agg_item[i] ? gdb_val_null() : eval_expr(db, st->ret[i].e, &rows[r], &err);
                if (err) { free(group_of); goto done; }
            }
            int g = -1;
            for (int k = 0; k < ngroup && g < 0; k++) {
                int same = 1;
                for (int i = 0; i < st->nret; i++) {
                    if (is_agg_item[i]) continue;
                    if (!val_equal(&groups[k].vals[i], &key[i])) { same = 0; break; }
                }
                if (same) g = k;
            }
            if (g < 0) {
                if (ngroup == cap) {
                    cap = cap ? cap * 2 : 8;
                    outrow_t *ng = realloc(groups, (size_t)cap * sizeof(outrow_t));
                    if (!ng) { free(group_of); db_set_err(db, "out of memory"); goto done; }
                    groups = ng;
                    binding_t *nf = realloc(gfirst, (size_t)cap * sizeof(binding_t));
                    if (!nf) { free(group_of); db_set_err(db, "out of memory"); goto done; }
                    gfirst = nf;
                }
                g = ngroup++;
                memset(&groups[g], 0, sizeof groups[g]);
                groups[g].vals = malloc((size_t)st->nret * sizeof(value_t));
                if (!groups[g].vals) { free(group_of); db_set_err(db, "out of memory"); goto done; }
                for (int i = 0; i < st->nret; i++) groups[g].vals[i] = key[i];
                gfirst[g] = rows[r];
            }
            group_of[r] = g;
        }
        /* evaluate aggregates per group */
        for (int g = 0; g < ngroup; g++) {
            /* count rows in this group */
            int cnt = 0;
            for (int r = 0; r < nrows; r++) if (group_of[r] == g) cnt++;
            binding_t *grows = malloc((size_t)(cnt ? cnt : 1) * sizeof(binding_t));
            if (!grows) { free(group_of); for (int k = 0; k < ngroup; k++) free(groups[k].vals); free(groups); free(gfirst); db_set_err(db, "out of memory"); goto done; }
            int gi = 0;
            for (int r = 0; r < nrows; r++) if (group_of[r] == g) grows[gi++] = rows[r];
            for (int i = 0; i < st->nret; i++) {
                if (is_agg_item[i]) groups[g].vals[i] = agg_compute(db, st->ret[i].e, grows, gi, &err);
                if (err) { free(grows); free(group_of); for (int k = 0; k < ngroup; k++) free(groups[k].vals); free(groups); free(gfirst); goto done; }
            }
            free(grows);
        }
        free(group_of);
        /* move groups into res */
        for (int g = 0; g < ngroup; g++) {
            binding_t *rb = NULL;
            outrow_t *o = result_add(&res, &rb);
            if (!o) { for (int k = 0; k < ngroup; k++) free(groups[k].vals); free(groups); free(gfirst); db_set_err(db, "out of memory"); goto done; }
            o->vals = groups[g].vals;
            *rb = gfirst[g];
        }
        free(groups);
        free(gfirst);
    }

    /* DISTINCT */
    if (st->distinct && res.n > 1) {
        int w = 0;
        for (int r = 0; r < res.n; r++) {
            int dup = 0;
            for (int k = 0; k < w && !dup; k++) {
                int same = 1;
                for (int i = 0; i < st->nret; i++)
                    if (!val_equal(&res.r[k].vals[i], &res.r[r].vals[i])) { same = 0; break; }
                if (same) dup = 1;
            }
            if (!dup) {
                if (w != r) { res.r[w] = res.r[r]; res.rows[w] = res.rows[r]; }
                w++;
            } else free(res.r[r].vals);
        }
        res.n = w;
    }

    /* ORDER BY keys per output row */
    if (st->norder > 0 && res.n > 0) {
        okeys = calloc((size_t)res.n * (size_t)st->norder, sizeof(value_t));
        idx = malloc((size_t)res.n * sizeof(int));
        if (!okeys || !idx) { db_set_err(db, "out of memory"); goto done; }
        for (int r = 0; r < res.n; r++) {
            idx[r] = r;
            for (int k = 0; k < st->norder; k++) {
                value_t v = gdb_val_null();
                const expr_t *oe = st->order[k].e;
                /* alias / column name reference? */
                if (oe->t == E_VAR) {
                    int col = -1;
                    for (int i = 0; i < st->nret; i++)
                        if (strcasecmp(oe->var, st->ret[i].name) == 0) { col = i; break; }
                    if (col >= 0) {
                        v = res.r[r].vals[col];
                        okeys[r * st->norder + k] = v;
                        continue;
                    }
                    if (bind_find(&res.rows[r], oe->var) < 0) {
                        db_set_err(db, "unknown variable '%s' in ORDER BY", oe->var);
                        goto done;
                    }
                }
                if (expr_has_agg(oe)) {
                    db_set_err(db, "ORDER BY aggregate must reference a RETURN alias");
                    goto done;
                }
                v = eval_expr(db, oe, &res.rows[r], &err);
                if (err) goto done;
                okeys[r * st->norder + k] = v;
            }
        }
        sort_order(db, st, &res, idx, res.n, okeys, st->norder, &err);
        if (err) { db_set_err(db, "out of memory"); goto done; }
    }

    /* header */
    for (int i = 0; i < st->nret; i++) {
        if (i) sb_addc(out, '|');
        sb_add(out, st->ret[i].name);
    }
    sb_addc(out, '\n');
    long long emitted = 0, skipped = 0;
    for (int k = 0; k < res.n; k++) {
        int r = idx ? idx[k] : k;
        if (st->has_skip && skipped < st->skip) { skipped++; continue; }
        if (st->has_limit && emitted >= st->limit) break;
        char buf[GDB_MAX_STR * 2 + 16];
        for (int i = 0; i < st->nret; i++) {
            if (i) sb_addc(out, '|');
            format_val(&res.r[r].vals[i], buf, sizeof buf);
            sb_add(out, buf);
        }
        sb_addc(out, '\n');
        emitted++;
    }
    sb_addf(out, "(%lld %s)\n", emitted, emitted == 1 ? "row" : "rows");
    rc = 0;
done:
    free(okeys);
    free(idx);
    for (int i = 0; i < res.n; i++) free(res.r[i].vals);
    result_free(&res);
    return rc;
}

