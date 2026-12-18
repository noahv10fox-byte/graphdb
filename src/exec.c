#define _GNU_SOURCE
#include "gdb_internal.h"

#include <strings.h>

/* ---------------- expression evaluation ---------------- */

int expr_has_agg(const expr_t *e) {
    if (!e) return 0;
    if (e->t == E_AGG) return 1;
    return expr_has_agg(e->a) || expr_has_agg(e->b);
}

value_t eval_expr(db_t *db, const expr_t *e, const binding_t *row, int *err) {
    if (*err) return gdb_val_null();
    if (!e) return gdb_val_null();
    switch (e->t) {
    case E_LIT: return e->lit;
    case E_VAR: {
        int i = bind_find(row, e->var);
        if (i < 0) { *err = 1; db_set_err(db, "unknown variable '%s'", e->var); return gdb_val_null(); }
        const char *k = row->b[i].is_edge ? "edge#" : "node#";
        char tmp[64];
        snprintf(tmp, sizeof tmp, "%s%lld", k, row->b[i].id);
        return gdb_val_str(tmp);
    }
    case E_PROP: {
        int i = bind_find(row, e->var);
        if (i < 0) { *err = 1; db_set_err(db, "unknown variable '%s'", e->var); return gdb_val_null(); }
        value_t v = gdb_val_null();
        if (row->b[i].is_edge) {
            edge_t *ed = db_edge_by_id(db, row->b[i].id);
            if (ed) prop_get(ed->props, ed->nprops, e->prop, &v);
        } else {
            node_t *n = db_node_by_id(db, row->b[i].id);
            if (n) prop_get(n->props, n->nprops, e->prop, &v);
        }
        return v;
    }
    case E_AND:
    case E_OR: {
        value_t a = eval_expr(db, e->a, row, err);
        if (*err) return a;
        value_t b = eval_expr(db, e->b, row, err);
        if (*err) return b;
        int ta = a.t == V_BOOL && a.b, fa = a.t == V_BOOL && !a.b;
        int tb = b.t == V_BOOL && b.b, fb = b.t == V_BOOL && !b.b;
        if (e->t == E_AND) {
            if (fa || fb) return gdb_val_bool(0);
            if (a.t == V_BOOL && b.t == V_BOOL) return gdb_val_bool(1);
            return gdb_val_null();
        }
        if (ta || tb) return gdb_val_bool(1);
        if (a.t == V_BOOL && b.t == V_BOOL) return gdb_val_bool(0);
        return gdb_val_null();
    }
    case E_NOT: {
        value_t a = eval_expr(db, e->a, row, err);
        if (*err) return a;
        if (a.t != V_BOOL) return gdb_val_null();
        return gdb_val_bool(!a.b);
    }
    case E_ISNULL:
    case E_ISNOTNULL: {
        value_t a = eval_expr(db, e->a, row, err);
        if (*err) return a;
        int isnull = a.t == V_NULL;
        return gdb_val_bool(e->t == E_ISNULL ? isnull : !isnull);
    }
    case E_CMP: {
        value_t a = eval_expr(db, e->a, row, err);
        if (*err) return a;
        value_t b = eval_expr(db, e->b, row, err);
        if (*err) return b;
        if (a.t == V_NULL || b.t == V_NULL) return gdb_val_null();
        int r = 0;
        switch (e->cmp) {
        case CMP_EQ: r = val_equal(&a, &b); break;
        case CMP_NE: r = !val_equal(&a, &b); break;
        case CMP_LT: r = gdb_val_cmp(&a, &b) < 0; break;
        case CMP_LE: r = gdb_val_cmp(&a, &b) <= 0; break;
        case CMP_GT: r = gdb_val_cmp(&a, &b) > 0; break;
        case CMP_GE: r = gdb_val_cmp(&a, &b) >= 0; break;
        }
        return gdb_val_bool(r);
    }
    case E_CONTAINS:
    case E_STARTS:
    case E_ENDS: {
        value_t a = eval_expr(db, e->a, row, err);
        if (*err) return a;
        value_t b = eval_expr(db, e->b, row, err);
        if (*err) return b;
        if (a.t == V_NULL || b.t == V_NULL) return gdb_val_null();
        if (a.t != V_STR || b.t != V_STR) return gdb_val_bool(0);
        int r;
        if (e->t == E_CONTAINS) r = strstr(a.s, b.s) != NULL;
        else if (e->t == E_STARTS) r = strncmp(a.s, b.s, strlen(b.s)) == 0;
        else {
            size_t la = strlen(a.s), lb = strlen(b.s);
            r = la >= lb && strcmp(a.s + la - lb, b.s) == 0;
        }
        return gdb_val_bool(r);
    }
    case E_AGG:
        *err = 1;
        db_set_err(db, "aggregate functions are only allowed in RETURN");
        return gdb_val_null();
    default:
        *err = 1;
        db_set_err(db, "cannot evaluate expression");
        return gdb_val_null();
    }
}

static int truthy(const value_t *v) { return v->t == V_BOOL && v->b; }

/* ---------------- mutation helpers (apply + WAL record) ---------------- */

static void put_props_suffix(sbuf_t *sb, const prop_t *props, int nprops) {
    char key[GDB_MAX_NAME * 3 + 4], vt[512];
    int stored = 0;
    for (int i = 0; i < nprops; i++)
        if (props[i].val.t != V_NULL) stored++;
    sb_addf(sb, " %d", stored);
    for (int i = 0; i < nprops; i++) {
        if (props[i].val.t == V_NULL) continue;
        gdb_enc(props[i].key, key, sizeof key);
        value_token(&props[i].val, vt, sizeof vt);
        sb_addf(sb, " %s %s", key, vt);
    }
}

static int do_create_node(db_t *db, const char *label, const prop_t *props, int nprops, long long *id_out) {
    char line[4096];
    char enc[GDB_MAX_NAME * 3 + 4];
    if (label && label[0]) gdb_enc(label, enc, sizeof enc);
    else snprintf(enc, sizeof enc, "%%00");
    sbuf_t sb;
    sb_init(&sb);
    long long id = db->next_node_id;
    sb_addf(&sb, "N %lld %s", id, enc);
    put_props_suffix(&sb, props, nprops);
    if (sb.err) { sb_free(&sb); db_set_err(db, "out of memory"); return -1; }
    snprintf(line, sizeof line, "%s", sb.p);
    sb_free(&sb);
    if (db_apply_opline(db, line) != 0) { db_set_err(db, "cannot create node"); return -1; }
    if (db_record_op(db, line) != 0) { db_set_err(db, "out of memory"); return -1; }
    if (id_out) *id_out = id;
    return 0;
}

static int do_create_edge(db_t *db, long long src, long long dst, const char *type,
                          const prop_t *props, int nprops, long long *id_out) {
    if (!db_node_by_id(db, src) || !db_node_by_id(db, dst)) {
        db_set_err(db, "cannot create relationship: node does not exist");
        return -1;
    }
    char line[4096];
    char enc[GDB_MAX_NAME * 3 + 4];
    gdb_enc(type, enc, sizeof enc);
    sbuf_t sb;
    sb_init(&sb);
    long long id = db->next_edge_id;
    sb_addf(&sb, "E %lld %lld %lld %s", id, src, dst, enc);
    put_props_suffix(&sb, props, nprops);
    if (sb.err) { sb_free(&sb); db_set_err(db, "out of memory"); return -1; }
    snprintf(line, sizeof line, "%s", sb.p);
    sb_free(&sb);
    if (db_apply_opline(db, line) != 0) { db_set_err(db, "cannot create relationship"); return -1; }
    if (db_record_op(db, line) != 0) { db_set_err(db, "out of memory"); return -1; }
    if (id_out) *id_out = id;
    return 0;
}

static int do_set_prop(db_t *db, int is_edge, long long id, const char *key, const value_t *val) {
    char line[1024];
    char enc[GDB_MAX_NAME * 3 + 4], vt[512];
    gdb_enc(key, enc, sizeof enc);
    if (val->t == V_NULL) {
        snprintf(line, sizeof line, "RP %s %lld %s", is_edge ? "E" : "N", id, enc);
    } else {
        value_token(val, vt, sizeof vt);
        snprintf(line, sizeof line, "SP %s %lld %s %s", is_edge ? "E" : "N", id, enc, vt);
    }
    if (db_apply_opline(db, line) != 0) { db_set_err(db, "cannot set property '%s'", key); return -1; }
    if (db_record_op(db, line) != 0) { db_set_err(db, "out of memory"); return -1; }
    return 0;
}

static int do_delete_edge(db_t *db, long long id) {
    char line[64];
    snprintf(line, sizeof line, "DE %lld", id);
    if (db_apply_opline(db, line) != 0) return -1;
    return db_record_op(db, line);
}

static int do_delete_node(db_t *db, long long id) {
    char line[64];
    snprintf(line, sizeof line, "DN %lld", id);
    if (db_apply_opline(db, line) != 0) { db_set_err(db, "cannot delete node %lld (relationships still attached)", id); return -1; }
    return db_record_op(db, line);
}

/* ---------------- CREATE ---------------- */

static int apply_create(db_t *db, const pattern_t *pats, int npats, binding_t *row, int *created_n, int *created_e) {
    for (int pi = 0; pi < npats; pi++) {
        const pattern_t *pat = &pats[pi];
        for (int i = 0; i < pat->nnodes; i++) {
            const pnode_t *pn = &pat->nodes[i];
            int bi = bind_find(row, pn->var);
            if (bi >= 0) {
                if (row->b[bi].is_edge) { db_set_err(db, "'%s' is a relationship; CREATE needs a node here", pn->var); return -1; }
                continue;
            }
            long long id = 0;
            if (do_create_node(db, pn->has_label ? pn->label : "", pn->props, pn->nprops, &id) != 0) return -1;
            (*created_n)++;
            if (bind_put(row, pn->var, 0, id) != 0) { db_set_err(db, "too many variables in pattern"); return -1; }
        }
        for (int i = 0; i < pat->nedges; i++) {
            const pedge_t *pe = &pat->edges[i];
            if (pe->dir == 0) { db_set_err(db, "CREATE relationships must have a direction"); return -1; }
            if (!pe->has_type) { db_set_err(db, "CREATE relationship needs a type"); return -1; }
            int a = bind_find(row, pat->nodes[i].var);
            int b = bind_find(row, pat->nodes[i + 1].var);
            if (a < 0 || b < 0 || row->b[a].is_edge || row->b[b].is_edge) {
                db_set_err(db, "CREATE relationship endpoints must be nodes");
                return -1;
            }
            long long src = pe->dir == 1 ? row->b[a].id : row->b[b].id;
            long long dst = pe->dir == 1 ? row->b[b].id : row->b[a].id;
            long long id = 0;
            if (do_create_edge(db, src, dst, pe->type, pe->props, pe->nprops, &id) != 0) return -1;
            (*created_e)++;
            if (pe->var[0] && bind_find(row, pe->var) < 0) {
                if (bind_put(row, pe->var, 1, id) != 0) { db_set_err(db, "too many variables in pattern"); return -1; }
            }
        }
    }
    return 0;
}

/* ---------------- SET ---------------- */

static int apply_assigns(db_t *db, const assign_t *as, int nas, binding_t *row, int *changed) {
    for (int i = 0; i < nas; i++) {
        int bi = bind_find(row, as[i].var);
        if (bi < 0) { db_set_err(db, "unknown variable '%s' in SET", as[i].var); return -1; }
        int err = 0;
        value_t v = eval_expr(db, as[i].val, row, &err);
        if (err) return -1;
        /* DELETEs and SETs in the same clause are not mixed; re-check binding */
        if (row->b[bi].is_edge ? !db_edge_by_id(db, row->b[bi].id) : !db_node_by_id(db, row->b[bi].id)) continue;
        if (do_set_prop(db, row->b[bi].is_edge, row->b[bi].id, as[i].key, &v) != 0) return -1;
        if (changed) (*changed)++;
    }
    return 0;
}

/* ---------------- DELETE ---------------- */

static int row_get(binding_t *row, const char *var, int *is_edge, long long *id) {
    int i = bind_find(row, var);
    if (i < 0) return -1;
    *is_edge = row->b[i].is_edge;
    *id = row->b[i].id;
    return 0;
}

typedef struct {
    long long *ids;
    int n, cap;
} idlist_t;

static int idlist_has(const idlist_t *l, long long id) {
    for (int i = 0; i < l->n; i++)
        if (l->ids[i] == id) return 1;
    return 0;
}
static int idlist_add(idlist_t *l, long long id) {
    if (idlist_has(l, id)) return 0;
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 16;
        long long *ni = realloc(l->ids, (size_t)nc * sizeof(long long));
        if (!ni) return -1;
        l->ids = ni;
        l->cap = nc;
    }
    l->ids[l->n++] = id;
    return 0;
}

static int apply_delete(db_t *db, const stmt_t *st, rows_t *rows, int detach, int *dn, int *de) {
    idlist_t dnodes = {0}, dedges = {0};
    int rc = 0;
    for (int r = 0; r < rows->n && rc == 0; r++) {
        for (int v = 0; v < st->ndel && rc == 0; v++) {
            int is_edge;
            long long id;
            if (row_get(&rows->r[r], st->del_vars[v], &is_edge, &id) != 0) {
                db_set_err(db, "unknown variable '%s' in DELETE", st->del_vars[v]);
                rc = -1;
                break;
            }
            if (is_edge) {
                if (idlist_add(&dedges, id) != 0) rc = -1;
            } else {
                if (idlist_add(&dnodes, id) != 0) rc = -1;
            }
        }
    }
    if (rc == 0) {
        /* validate and collect incident edges for detach */
        for (int i = 0; i < dnodes.n && rc == 0; i++) {
            if (!db_node_by_id(db, dnodes.ids[i])) continue;
            int has = 0;
            for (int e = 0; e < db->nedges; e++) {
                if (db->edges[e].src == dnodes.ids[i] || db->edges[e].dst == dnodes.ids[i]) {
                    has = 1;
                    if (detach) {
                        if (idlist_add(&dedges, db->edges[e].id) != 0) { rc = -1; break; }
                    }
                }
            }
            if (rc == 0 && has && !detach) {
                db_set_err(db, "node %lld still has relationships; use DETACH DELETE", dnodes.ids[i]);
                rc = -1;
            }
        }
    }
    /* delete edges first, then nodes */
    for (int i = 0; i < dedges.n && rc == 0; i++) {
        if (!db_edge_by_id(db, dedges.ids[i])) continue;
        if (do_delete_edge(db, dedges.ids[i]) != 0) { rc = -1; break; }
        (*de)++;
    }
    for (int i = 0; i < dnodes.n && rc == 0; i++) {
        if (!db_node_by_id(db, dnodes.ids[i])) continue;
        if (do_delete_node(db, dnodes.ids[i]) != 0) { rc = -1; break; }
        (*dn)++;
    }
    free(dnodes.ids);
    free(dedges.ids);
    return rc;
}

/* ---------------- statement execution ---------------- */

int gdb_exec_stmt(db_t *db, stmt_t *st, sbuf_t *out) {
    rows_t rows;
    rows_init(&rows);
    int rc = 0;
    int created_n = 0, created_e = 0, set_cnt = 0, del_n = 0, del_e = 0;
    int matched = 0, merged = 0, mcreated = 0;

    if (st->type == S_CREATE) {
        binding_t row;
        memset(&row, 0, sizeof row);
        if (apply_create(db, st->create_pats, st->ncreate, &row, &created_n, &created_e) != 0) rc = -1;
        if (rc == 0) sb_addf(out, "OK: create nodes=%d edges=%d\n", created_n, created_e);
        return rc;
    }
    if (st->type == S_MERGE) {
        if (gdb_validate_stmt(db, st) != 0) return -1;
        pattern_t *pat = &st->pats[0];
        pnode_t *pn = &pat->nodes[0];
        /* try to find an existing node matching label + props */
        int nc = 0;
        long long *ids = node_candidates(db, pn, &nc);
        long long found_id = 0;
        for (int i = 0; i < nc; i++) {
            node_t *n = db_node_by_id(db, ids[i]);
            if (n && node_matches(n, pn)) { found_id = n->id; break; }
        }
        free(ids);
        binding_t row;
        memset(&row, 0, sizeof row);
        if (found_id) {
            merged = 1;
            if (bind_put(&row, pn->var, 0, found_id) != 0) { db_set_err(db, "too many variables"); return -1; }
            if (st->has_on_match && apply_assigns(db, st->on_match, st->n_on_match, &row, &set_cnt) != 0) return -1;
        } else {
            mcreated = 1;
            if (do_create_node(db, pn->has_label ? pn->label : "", pn->props, pn->nprops, &found_id) != 0) return -1;
            if (bind_put(&row, pn->var, 0, found_id) != 0) { db_set_err(db, "too many variables"); return -1; }
            if (st->has_on_create && apply_assigns(db, st->on_create, st->n_on_create, &row, &set_cnt) != 0) return -1;
        }
        if (st->nret > 0) {
            rc = emit_return(db, st, &row, 1, out);
            return rc;
        }
        sb_addf(out, "OK: merge matched=%d created=%d\n", merged, mcreated);
        return 0;
    }
    if (st->type != S_MATCH) {
        db_set_err(db, "unsupported statement");
        return -1;
    }

    /* validate variable references before matching so that errors are raised
     * even when the pattern matches zero rows */
    if (gdb_validate_stmt(db, st) != 0) return -1;
    /* MATCH patterns */
    if (match_patterns(db, st->pats, st->npats, &rows) != 0) { rows_free(&rows); return -1; }
    /* WHERE */
    if (st->where) {
        int w = 0;
        for (int r = 0; r < rows.n; r++) {
            int err = 0;
            value_t v = eval_expr(db, st->where, &rows.r[r], &err);
            if (err) { rows_free(&rows); return -1; }
            if (truthy(&v)) {
                if (w != r) rows.r[w] = rows.r[r];
                w++;
            }
        }
        rows.n = w;
    }
    matched = rows.n;

    if (st->action == ACT_CREATE) {
        /* each matched row creates its own nodes/edges; new bindings stay local */
        for (int r = 0; r < rows.n && rc == 0; r++) {
            binding_t tmp = rows.r[r];
            if (apply_create(db, st->create_pats, st->ncreate, &tmp, &created_n, &created_e) != 0) rc = -1;
        }
        if (rc == 0 && st->nret == 0) sb_addf(out, "OK: matched=%d create nodes=%d edges=%d\n", matched, created_n, created_e);
    } else if (st->action == ACT_SET) {
        for (int r = 0; r < rows.n && rc == 0; r++) {
            if (apply_assigns(db, st->assigns, st->nassigns, &rows.r[r], &set_cnt) != 0) rc = -1;
        }
        if (rc == 0 && st->nret == 0) sb_addf(out, "OK: matched=%d set=%d\n", matched, set_cnt);
    } else if (st->action == ACT_DELETE || st->action == ACT_DETACH) {
        rc = apply_delete(db, st, &rows, st->action == ACT_DETACH, &del_n, &del_e);
        if (rc == 0 && st->nret == 0) sb_addf(out, "OK: matched=%d delete nodes=%d edges=%d\n", matched, del_n, del_e);
    } else if (st->nret == 0) {
        rc = -1;
        db_set_err(db, "MATCH needs RETURN or a write clause");
    }
    if (rc == 0 && st->nret > 0) {
        rc = emit_return(db, st, rows.r, rows.n, out);
    }
    rows_free(&rows);
    return rc;
}

