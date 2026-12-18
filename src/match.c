#define _GNU_SOURCE
#include "gdb_internal.h"

#include <strings.h>

/* ---------------- bindings ---------------- */

/* returns index or -1 */
int bind_find(const binding_t *b, const char *name) {
    for (int i = 0; i < b->n; i++)
        if (strcmp(b->b[i].name, name) == 0) return i;
    return -1;
}

int bind_put(binding_t *b, const char *name, int is_edge, long long id) {
    int i = bind_find(b, name);
    if (i >= 0) return 0;
    if (b->n >= GDB_MAX_VARS) return -1;
    snprintf(b->b[b->n].name, sizeof b->b[b->n].name, "%s", name);
    b->b[b->n].is_edge = is_edge;
    b->b[b->n].id = id;
    b->n++;
    return 0;
}

/* is this node id used by any *other* node variable in the row? */
int bind_uses_id(const binding_t *b, int is_edge, long long id, const char *except) {
    for (int i = 0; i < b->n; i++) {
        if (b->b[i].is_edge != is_edge) continue;
        if (except && strcmp(b->b[i].name, except) == 0) continue;
        if (b->b[i].id == id) return 1;
    }
    return 0;
}

/* ---------------- pattern matching ---------------- */

static int props_match(const prop_t *a, int na, const prop_t *want, int nwant) {
    for (int i = 0; i < nwant; i++) {
        if (want[i].val.t == V_NULL) continue; /* null never matches */
        value_t got;
        if (prop_get(a, na, want[i].key, &got) != 0) return 0;
        if (!val_equal(&got, &want[i].val)) return 0;
    }
    return 1;
}

int node_matches(const node_t *n, const pnode_t *pn) {
    if (pn->has_label && strcmp(n->label, pn->label) != 0) return 0;
    return props_match(n->props, n->nprops, pn->props, pn->nprops);
}

static int edge_matches(const edge_t *e, const pedge_t *pe) {
    if (pe->has_type && strcmp(e->type, pe->type) != 0) return 0;
    return props_match(e->props, e->nprops, pe->props, pe->nprops);
}

/* candidate node ids for a pattern node, using label/property indexes when
 * the pattern constrains them. Returns malloc'd array (caller frees). */
long long *node_candidates(const db_t *db, const pnode_t *pn, int *count) {
    *count = 0;
    long *ids = NULL;
    /* prefer an equality property (most selective index present) */
    for (int i = 0; i < pn->nprops; i++) {
        if (pn->props[i].val.t == V_NULL) continue;
        long n = 0;
        ids = gdb_prop_ids(db, pn->props[i].key, &pn->props[i].val, &n);
        if (ids) {
            long long *out = malloc((size_t)n * sizeof(long long));
            if (!out) { free(ids); return NULL; }
            for (long k = 0; k < n; k++) out[k] = ids[k];
            free(ids);
            *count = (int)n;
            return out;
        }
        /* index exists but empty -> no candidates; distinguish from absent via
         * the keys index: if the key is indexed at all, an empty posting list
         * means no node has this value. */
        long nk = 0;
        long *any = gdb_ids_for_key(db, pn->props[i].key, &nk);
        free(any);
        if (nk > 0) return NULL; /* key is indexed and no match */
    }
    if (pn->has_label) {
        long n = 0;
        ids = gdb_label_ids(db, pn->label, &n);
        long long *out = n ? malloc((size_t)n * sizeof(long long)) : NULL;
        for (long k = 0; k < n; k++) out[k] = ids[k];
        free(ids);
        *count = (int)n;
        return out;
    }
    long long *out = malloc((size_t)(db->nnodes ? db->nnodes : 1) * sizeof(long long));
    if (!out) return NULL;
    for (int i = 0; i < db->nnodes; i++) out[i] = db->nodes[i].id;
    *count = db->nnodes;
    return out;
}

/* extends one row with a node pattern; appends results to out */
static int match_node(db_t *db, const pnode_t *pn, const binding_t *row, rows_t *out) {
    int bi = bind_find(row, pn->var);
    if (bi >= 0) {
        if (row->b[bi].is_edge) { db_set_err(db, "variable '%s' is bound to a relationship", pn->var); return -1; }
        node_t *n = db_node_by_id(db, row->b[bi].id);
        if (n && node_matches(n, pn)) {
            binding_t *nb = rows_add(out);
            if (!nb) return -1;
            *nb = *row;
        }
        return 0;
    }
    int nc = 0;
    long long *ids = node_candidates(db, pn, &nc);
    for (int i = 0; i < nc; i++) {
        node_t *n = db_node_by_id(db, ids[i]);
        if (!n || !node_matches(n, pn)) continue;
        if (bind_uses_id(row, 0, n->id, NULL)) continue;
        binding_t *nb = rows_add(out);
        if (!nb) { free(ids); return -1; }
        *nb = *row;
        if (bind_put(nb, pn->var, 0, n->id) != 0) { db_set_err(db, "too many variables in pattern"); free(ids); return -1; }
    }
    free(ids);
    return 0;
}

static int match_edge(db_t *db, const pedge_t *pe, const pnode_t *left, const pnode_t *right,
                      const binding_t *row, rows_t *out) {
    int li = bind_find(row, left->var);
    if (li < 0 || row->b[li].is_edge) { db_set_err(db, "internal error: left node not bound"); return -1; }
    long long left_id = row->b[li].id;
    int ri = bind_find(row, right->var);
    int ei = pe->var[0] ? bind_find(row, pe->var) : -1;
    if (ei >= 0 && !row->b[ei].is_edge) { db_set_err(db, "variable '%s' is bound to a node", pe->var); return -1; }
    long long fixed_edge = ei >= 0 ? row->b[ei].id : 0;
    for (int k = 0; k < db->nedges; k++) {
        const edge_t *e = &db->edges[k];
        if (fixed_edge && e->id != fixed_edge) continue;
        /* adjacency by direction */
        if (pe->dir == 1) { if (e->src != left_id) continue; }
        else if (pe->dir == -1) { if (e->dst != left_id) continue; }
        else { if (e->src != left_id && e->dst != left_id) continue; }
        if (!edge_matches(e, pe)) continue;
        /* relationship uniqueness within this row */
        if (!fixed_edge && bind_uses_id(row, 1, e->id, NULL)) continue;
        long long right_id = (pe->dir == -1) ? e->src : (pe->dir == 1 ? e->dst : (e->src == left_id ? e->dst : e->src));
        /* check right node */
        node_t *rn = db_node_by_id(db, right_id);
        if (!rn || !node_matches(rn, right)) continue;
        if (ri >= 0) {
            if (row->b[ri].is_edge || row->b[ri].id != right_id) continue;
        } else {
            if (bind_find(row, right->var) >= 0) continue;
            if (bind_uses_id(row, 0, right_id, NULL)) continue;
        }
        binding_t *nb = rows_add(out);
        if (!nb) return -1;
        *nb = *row;
        if (pe->var[0] && bind_find(nb, pe->var) < 0) {
            if (bind_put(nb, pe->var, 1, e->id) != 0) { db_set_err(db, "too many variables in pattern"); return -1; }
        }
        if (bind_find(nb, right->var) < 0) {
            if (bind_put(nb, right->var, 0, right_id) != 0) { db_set_err(db, "too many variables in pattern"); return -1; }
        }
    }
    return 0;
}

static int match_pattern(db_t *db, const pattern_t *pat, const binding_t *row, rows_t *out) {
    rows_t cur;
    rows_init(&cur);
    binding_t *first = rows_add(&cur);
    if (!first) { rows_init(&cur); return -1; }
    *first = *row;
    for (int i = 0; i < pat->nnodes; i++) {
        rows_t step;
        rows_init(&step);
        for (int r = 0; r < cur.n; r++) {
            if (match_node(db, &pat->nodes[i], &cur.r[r], &step) != 0) {
                rows_free(&cur);
                rows_free(&step);
                return -1;
            }
        }
        rows_free(&cur);
        cur = step;
        if (i < pat->nedges) {
            rows_t es;
            rows_init(&es);
            for (int r = 0; r < cur.n; r++) {
                if (match_edge(db, &pat->edges[i], &pat->nodes[i], &pat->nodes[i + 1], &cur.r[r], &es) != 0) {
                    rows_free(&cur);
                    rows_free(&es);
                    return -1;
                }
            }
            rows_free(&cur);
            cur = es;
        }
    }
    for (int r = 0; r < cur.n; r++) {
        binding_t *nb = rows_add(out);
        if (!nb) { rows_free(&cur); return -1; }
        *nb = cur.r[r];
    }
    rows_free(&cur);
    return 0;
}

int match_patterns(db_t *db, const pattern_t *pats, int npats, rows_t *out) {
    rows_t cur;
    rows_init(&cur);
    binding_t *first = rows_add(&cur);
    if (!first) return -1;
    for (int i = 0; i < npats; i++) {
        rows_t next;
        rows_init(&next);
        for (int r = 0; r < cur.n; r++) {
            if (match_pattern(db, &pats[i], &cur.r[r], &next) != 0) {
                rows_free(&cur);
                rows_free(&next);
                return -1;
            }
        }
        rows_free(&cur);
        cur = next;
    }
    *out = cur;
    return 0;
}

