#define _GNU_SOURCE
#include "gdb_internal.h"

#include <strings.h>

/* ---------------- static variable validation ---------------- */

typedef struct {
    char names[GDB_MAX_VARS][GDB_MAX_NAME];
    int n;
} varlist_t;

static void varlist_add(varlist_t *vl, const char *name) {
    if (!name || !*name) return;
    for (int i = 0; i < vl->n; i++)
        if (strcmp(vl->names[i], name) == 0) return;
    if (vl->n < GDB_MAX_VARS) snprintf(vl->names[vl->n++], GDB_MAX_NAME, "%s", name);
}

static int varlist_has(const varlist_t *vl, const char *name) {
    for (int i = 0; i < vl->n; i++)
        if (strcmp(vl->names[i], name) == 0) return 1;
    return 0;
}

static void varlist_patterns(varlist_t *vl, const pattern_t *pats, int npats) {
    for (int i = 0; i < npats; i++) {
        for (int k = 0; k < pats[i].nnodes; k++) varlist_add(vl, pats[i].nodes[k].var);
        for (int k = 0; k < pats[i].nedges; k++) varlist_add(vl, pats[i].edges[k].var);
    }
}

static int validate_expr_vars(db_t *db, const expr_t *e, const varlist_t *vl) {
    if (!e) return 0;
    if (e->t == E_VAR || e->t == E_PROP) {
        if (!varlist_has(vl, e->var)) {
            db_set_err(db, "unknown variable '%s'", e->var);
            return -1;
        }
        return 0;
    }
    if (validate_expr_vars(db, e->a, vl) != 0) return -1;
    if (validate_expr_vars(db, e->b, vl) != 0) return -1;
    return 0;
}

static int validate_stmt_vars(db_t *db, const stmt_t *st, const varlist_t *vl) {
    if (validate_expr_vars(db, st->where, vl) != 0) return -1;
    for (int i = 0; i < st->nassigns; i++) {
        if (!varlist_has(vl, st->assigns[i].var)) { db_set_err(db, "unknown variable '%s' in SET", st->assigns[i].var); return -1; }
        if (validate_expr_vars(db, st->assigns[i].val, vl) != 0) return -1;
    }
    for (int i = 0; i < st->n_on_create; i++) {
        if (!varlist_has(vl, st->on_create[i].var)) { db_set_err(db, "unknown variable '%s' in SET", st->on_create[i].var); return -1; }
        if (validate_expr_vars(db, st->on_create[i].val, vl) != 0) return -1;
    }
    for (int i = 0; i < st->n_on_match; i++) {
        if (!varlist_has(vl, st->on_match[i].var)) { db_set_err(db, "unknown variable '%s' in SET", st->on_match[i].var); return -1; }
        if (validate_expr_vars(db, st->on_match[i].val, vl) != 0) return -1;
    }
    for (int i = 0; i < st->ndel; i++) {
        if (!varlist_has(vl, st->del_vars[i])) { db_set_err(db, "unknown variable '%s' in DELETE", st->del_vars[i]); return -1; }
    }
    for (int i = 0; i < st->nret; i++) {
        if (validate_expr_vars(db, st->ret[i].e, vl) != 0) return -1;
    }
    for (int k = 0; k < st->norder; k++) {
        const expr_t *oe = st->order[k].e;
        int is_alias = 0;
        if (oe->t == E_VAR) {
            for (int i = 0; i < st->nret; i++)
                if (strcasecmp(oe->var, st->ret[i].name) == 0) is_alias = 1;
        }
        if (is_alias) continue;
        if (expr_has_agg(oe)) {
            db_set_err(db, "ORDER BY aggregate must reference a RETURN alias");
            return -1;
        }
        if (validate_expr_vars(db, oe, vl) != 0) return -1;
    }
    return 0;
}


int gdb_validate_stmt(db_t *db, const stmt_t *st) {
    varlist_t vl;
    memset(&vl, 0, sizeof vl);
    if (st->type == S_CREATE) varlist_patterns(&vl, st->create_pats, st->ncreate);
    else {
        varlist_patterns(&vl, st->pats, st->npats);
        if (st->action == ACT_CREATE) varlist_patterns(&vl, st->create_pats, st->ncreate);
    }
    return validate_stmt_vars(db, st, &vl);
}

/* ---------------- statement splitting and driver ---------------- */

int gdb_split_statements(const char *input, char ***out, int *n) {
    int cap = 8, cnt = 0;
    char **arr = malloc((size_t)cap * sizeof(char *));
    if (!arr) return -1;
    const char *p = input;
    while (*p) {
        while (*p && ((unsigned char)*p <= ' ' || *p == ';')) p++;
        if (!*p) break;
        const char *start = p;
        int q = 0; /* quote char or 0 */
        while (*p) {
            if (q) {
                if (*p == '\\' && p[1]) { p += 2; continue; }
                if (*p == q) q = 0;
                p++;
                continue;
            }
            if (*p == '\'' || *p == '"') { q = *p++; continue; }
            if (*p == ';') break;
            p++;
        }
        const char *end = p;
        while (end > start && (unsigned char)end[-1] <= ' ') end--;
        if (end > start) {
            if (cnt == cap) {
                cap *= 2;
                char **na = realloc(arr, (size_t)cap * sizeof(char *));
                if (!na) break;
                arr = na;
            }
            size_t len = (size_t)(end - start);
            char *s = malloc(len + 1);
            if (!s) break;
            memcpy(s, start, len);
            s[len] = 0;
            arr[cnt++] = s;
        }
        if (*p == ';') p++;
    }
    *out = arr;
    *n = cnt;
    return 0;
}

int gdb_run(db_t *db, const char *input, char **out) {
    if (input && strncasecmp(input, "EXPLAIN", 7) == 0) {
        /* EXPLAIN is accepted as a no-op prefix that only parses the query */
        input += 7;
        while (*input == ' ' || *input == '\t' || *input == '\n') input++;
    }
    char **stmts = NULL;
    int ns = 0;
    if (gdb_split_statements(input ? input : "", &stmts, &ns) != 0) {
        db_set_err(db, "out of memory");
        return -1;
    }
    sbuf_t sb;
    sb_init(&sb);
    int rc = 0;
    for (int i = 0; i < ns && rc == 0; i++) {
        lexer_t lx;
        if (gdb_lex(stmts[i], &lx) != 0) {
            db_set_err(db, "%s", lx.err);
            gdb_lex_free(&lx);
            rc = -1;
            break;
        }
        arena_t ar;
        memset(&ar, 0, sizeof ar);
        stmt_t st;
        char perr[256] = "";
        if (gdb_parse(&lx, &st, &ar, perr, sizeof perr) != 0) {
            db_set_err(db, "%s", perr[0] ? perr : "parse error");
            arena_free(&ar);
            gdb_lex_free(&lx);
            rc = -1;
            break;
        }
        if (st.type == S_BEGIN) {
            if (db->in_txn) { db_set_err(db, "transaction already active"); rc = -1; }
            else if (db_txn_begin(db) != 0) rc = -1;
            else { db->in_txn = 1; sb_add(&sb, "OK: begin\n"); }
        } else if (st.type == S_COMMIT) {
            if (!db->in_txn) { db_set_err(db, "no transaction to commit"); rc = -1; }
            else {
                db->in_txn = 0;
                if (db_txn_commit(db) != 0) rc = -1;
                else sb_add(&sb, "OK: commit\n");
            }
        } else if (st.type == S_ROLLBACK) {
            if (!db->in_txn) { db_set_err(db, "no transaction to roll back"); rc = -1; }
            else {
                db->in_txn = 0;
                if (db_txn_rollback(db) != 0) rc = -1;
                else sb_add(&sb, "OK: rollback\n");
            }
        } else {
            int autocommit = !db->in_txn;
            sbuf_t stmt_out;
            sb_init(&stmt_out);
            if (autocommit) {
                if (db_txn_begin(db) != 0) { rc = -1; }
            }
            if (rc == 0) {
                db->txn_depth++;
                rc = gdb_exec_stmt(db, &st, &stmt_out);
                db->txn_depth--;
            }
            if (autocommit) {
                if (rc == 0) {
                    if (db_txn_commit(db) != 0) rc = -1;
                } else db_txn_rollback(db);
            } else if (rc != 0) {
                /* failed statement inside an explicit transaction aborts it */
                db->in_txn = 0;
                db_txn_rollback(db);
                db_set_err(db, "%s (transaction rolled back)", db->last_err);
            }
            if (rc == 0 && !stmt_out.err) sb_addn(&sb, stmt_out.p ? stmt_out.p : "", stmt_out.len);
            else if (stmt_out.err) { db_set_err(db, "out of memory"); rc = -1; }
            sb_free(&stmt_out);
        }
        arena_free(&ar);
        gdb_lex_free(&lx);
    }
    for (int i = 0; i < ns; i++) free(stmts[i]);
    free(stmts);
    if (rc != 0) {
        sb_free(&sb);
        return -1;
    }
    if (out) {
        if (sb.err) { sb_free(&sb); db_set_err(db, "out of memory"); return -1; }
        *out = sb.p ? sb.p : strdup("");
        if (!*out) { sb_free(&sb); db_set_err(db, "out of memory"); return -1; }
        /* sb storage ownership transfers to caller; sb_free would free it */
    } else sb_free(&sb);
    return 0;
}
