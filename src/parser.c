#define _GNU_SOURCE
#include "gdb_internal.h"

#include <stdarg.h>
#include <strings.h>

/* ---------------- arena ---------------- */

void *aalloc(arena_t *a, size_t size) {
    void *p = calloc(1, size);
    if (!p) return NULL;
    if (a->n == a->cap) {
        int nc = a->cap ? a->cap * 2 : 32;
        void **np = realloc(a->ptrs, (size_t)nc * sizeof(void *));
        if (!np) { free(p); return NULL; }
        a->ptrs = np;
        a->cap = nc;
    }
    a->ptrs[a->n++] = p;
    return p;
}

void arena_free(arena_t *a) {
    for (int i = 0; i < a->n; i++) free(a->ptrs[i]);
    free(a->ptrs);
    a->ptrs = NULL;
    a->n = a->cap = 0;
}

void stmt_reset(stmt_t *st) { memset(st, 0, sizeof *st); }

/* ---------------- parser state ---------------- */

typedef struct {
    lexer_t *lx;
    int pos;
    arena_t *ar;
    char *err;
    size_t errcap;
    int failed;
} P;

static void perr(P *p, const char *fmt, ...) {
    if (p->failed) return;
    p->failed = 1;
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (p->err && p->errcap) snprintf(p->err, p->errcap, "parse error: %s", msg);
}

static tok_t *cur(P *p) { return &p->lx->toks[p->pos]; }
static tok_t *peek(P *p, int k) {
    int i = p->pos + k;
    if (i >= p->lx->n) i = p->lx->n - 1;
    return &p->lx->toks[i];
}
static int is_sym(P *p, const char *s) {
    tok_t *t = cur(p);
    return t->kind == T_SYM && strcmp(t->text, s) == 0;
}
static int is_kw(P *p, const char *kw) {
    tok_t *t = cur(p);
    return t->kind == T_IDENT && strcasecmp(t->text, kw) == 0;
}
static int eat_sym(P *p, const char *s) {
    if (is_sym(p, s)) { p->pos++; return 1; }
    return 0;
}
static int eat_kw(P *p, const char *kw) {
    if (is_kw(p, kw)) { p->pos++; return 1; }
    return 0;
}
static void expect_sym(P *p, const char *s) {
    if (!eat_sym(p, s)) perr(p, "expected '%s' but found '%s'", s, cur(p)->text[0] ? cur(p)->text : "end of input");
}
static int expect_ident(P *p, char *out, size_t cap, const char *what) {
    if (cur(p)->kind != T_IDENT) {
        perr(p, "expected %s", what);
        return -1;
    }
    snprintf(out, cap, "%s", cur(p)->text);
    p->pos++;
    return 0;
}

/* ---------------- expressions ---------------- */

static void expr_name(const expr_t *e, char *out, size_t cap);

static int parse_expr(P *p, expr_t **out);

static int parse_literal(P *p, value_t *v) {
    tok_t *t = cur(p);
    if (t->kind == T_STRING) { *v = gdb_val_str(t->text); p->pos++; return 0; }
    if (t->kind == T_INT) { *v = gdb_val_int(t->num); p->pos++; return 0; }
    if (t->kind == T_IDENT) {
        if (strcasecmp(t->text, "true") == 0) { *v = gdb_val_bool(1); p->pos++; return 0; }
        if (strcasecmp(t->text, "false") == 0) { *v = gdb_val_bool(0); p->pos++; return 0; }
        if (strcasecmp(t->text, "null") == 0) { *v = gdb_val_null(); p->pos++; return 0; }
    }
    perr(p, "expected a literal value but found '%s'", t->text[0] ? t->text : "end of input");
    return -1;
}

static int parse_props(P *p, prop_t *props, int *nprops, int maxp) {
    *nprops = 0;
    if (!is_sym(p, "{")) return 0;
    p->pos++;
    if (eat_sym(p, "}")) return 0;
    for (;;) {
        char key[GDB_MAX_NAME];
        if (cur(p)->kind == T_IDENT || cur(p)->kind == T_STRING) {
            snprintf(key, sizeof key, "%s", cur(p)->text);
            p->pos++;
        } else {
            perr(p, "expected property key");
            return -1;
        }
        expect_sym(p, ":");
        if (p->failed) return -1;
        value_t v;
        if (parse_literal(p, &v) != 0) return -1;
        if (*nprops >= maxp) { perr(p, "too many properties on one element"); return -1; }
        /* duplicate keys: later value wins */
        int found = 0;
        for (int i = 0; i < *nprops; i++) {
            if (strcmp(props[i].key, key) == 0) { props[i].val = v; found = 1; }
        }
        if (!found) {
            memset(&props[*nprops], 0, sizeof props[*nprops]);
            snprintf(props[*nprops].key, sizeof props[*nprops].key, "%s", key);
            props[*nprops].val = v;
            (*nprops)++;
        }
        if (eat_sym(p, ",")) continue;
        break;
    }
    expect_sym(p, "}");
    return p->failed ? -1 : 0;
}

static expr_t *new_expr(P *p, etype_t t) {
    expr_t *e = aalloc(p->ar, sizeof *e);
    if (!e) { perr(p, "out of memory"); return NULL; }
    e->t = t;
    return e;
}

static int parse_primary(P *p, expr_t **out) {
    tok_t *t = cur(p);
    if (eat_sym(p, "(")) {
        expr_t *e;
        if (parse_expr(p, &e) != 0) return -1;
        expect_sym(p, ")");
        *out = e;
        return p->failed ? -1 : 0;
    }
    if (t->kind == T_STRING || t->kind == T_INT) {
        value_t v;
        if (parse_literal(p, &v) != 0) return -1;
        expr_t *e = new_expr(p, E_LIT);
        if (!e) return -1;
        e->lit = v;
        *out = e;
        return 0;
    }
    if (t->kind == T_SYM && strcmp(t->text, "-") == 0) {
        p->pos++;
        if (cur(p)->kind != T_INT) { perr(p, "expected number after '-'"); return -1; }
        expr_t *e = new_expr(p, E_LIT);
        if (!e) return -1;
        e->lit = gdb_val_int(-cur(p)->num);
        p->pos++;
        *out = e;
        return 0;
    }
    if (t->kind == T_IDENT) {
        char name[GDB_MAX_NAME];
        snprintf(name, sizeof name, "%s", t->text);
        /* aggregate function call */
        if (peek(p, 1)->kind == T_SYM && strcmp(peek(p, 1)->text, "(") == 0) {
            int agg;
            if (strcasecmp(name, "count") == 0) agg = AGG_COUNT;
            else if (strcasecmp(name, "sum") == 0) agg = AGG_SUM;
            else if (strcasecmp(name, "avg") == 0) agg = AGG_AVG;
            else if (strcasecmp(name, "min") == 0) agg = AGG_MIN;
            else if (strcasecmp(name, "max") == 0) agg = AGG_MAX;
            else { perr(p, "unknown function '%s'", name); return -1; }
            p->pos += 2; /* name, '(' */
            expr_t *e = new_expr(p, E_AGG);
            if (!e) return -1;
            e->agg = agg;
            if (agg == AGG_COUNT && is_sym(p, "*")) {
                p->pos++;
                e->agg = AGG_COUNT_STAR;
            } else {
                if (parse_expr(p, &e->a) != 0) return -1;
            }
            expect_sym(p, ")");
            *out = e;
            return p->failed ? -1 : 0;
        }
        if (strcasecmp(name, "true") == 0 || strcasecmp(name, "false") == 0 || strcasecmp(name, "null") == 0) {
            value_t v;
            if (parse_literal(p, &v) != 0) return -1;
            expr_t *e = new_expr(p, E_LIT);
            if (!e) return -1;
            e->lit = v;
            *out = e;
            return 0;
        }
        p->pos++;
        if (eat_sym(p, ".")) {
            char prop[GDB_MAX_NAME];
            if (expect_ident(p, prop, sizeof prop, "property name after '.'") != 0) return -1;
            expr_t *e = new_expr(p, E_PROP);
            if (!e) return -1;
            snprintf(e->var, sizeof e->var, "%s", name);
            snprintf(e->prop, sizeof e->prop, "%s", prop);
            *out = e;
            return 0;
        }
        expr_t *e = new_expr(p, E_VAR);
        if (!e) return -1;
        snprintf(e->var, sizeof e->var, "%s", name);
        *out = e;
        return 0;
    }
    perr(p, "expected an expression but found '%s'", t->text[0] ? t->text : "end of input");
    return -1;
}

static int parse_postfix(P *p, expr_t **out) {
    expr_t *e;
    if (parse_primary(p, &e) != 0) return -1;
    while (is_kw(p, "IS")) {
        p->pos++;
        int neg = eat_kw(p, "NOT");
        if (!eat_kw(p, "NULL")) { perr(p, "expected NULL after IS"); return -1; }
        expr_t *n = new_expr(p, neg ? E_ISNOTNULL : E_ISNULL);
        if (!n) return -1;
        n->a = e;
        e = n;
    }
    *out = e;
    return 0;
}

static int parse_cmp(P *p, expr_t **out) {
    expr_t *e;
    if (parse_postfix(p, &e) != 0) return -1;
    for (;;) {
        int op = -1;
        if (eat_sym(p, "=")) op = CMP_EQ;
        else if (eat_sym(p, "<>")) op = CMP_NE;
        else if (eat_sym(p, "<=")) op = CMP_LE;
        else if (eat_sym(p, ">=")) op = CMP_GE;
        else if (eat_sym(p, "<")) op = CMP_LT;
        else if (eat_sym(p, ">")) op = CMP_GT;
        if (op >= 0) {
            expr_t *r;
            if (parse_postfix(p, &r) != 0) return -1;
            expr_t *n = new_expr(p, E_CMP);
            if (!n) return -1;
            n->cmp = op;
            n->a = e;
            n->b = r;
            e = n;
            continue;
        }
        etype_t st = E_LIT;
        if (eat_kw(p, "CONTAINS")) st = E_CONTAINS;
        else if (is_kw(p, "STARTS") && peek(p, 1)->kind == T_IDENT && strcasecmp(peek(p, 1)->text, "WITH") == 0) {
            p->pos += 2;
            st = E_STARTS;
        } else if (is_kw(p, "ENDS") && peek(p, 1)->kind == T_IDENT && strcasecmp(peek(p, 1)->text, "WITH") == 0) {
            p->pos += 2;
            st = E_ENDS;
        }
        if (st != E_LIT) {
            expr_t *r;
            if (parse_postfix(p, &r) != 0) return -1;
            expr_t *n = new_expr(p, st);
            if (!n) return -1;
            n->a = e;
            n->b = r;
            e = n;
            continue;
        }
        break;
    }
    *out = e;
    return 0;
}

static int parse_not(P *p, expr_t **out) {
    if (eat_kw(p, "NOT")) {
        expr_t *a;
        if (parse_not(p, &a) != 0) return -1;
        expr_t *e = new_expr(p, E_NOT);
        if (!e) return -1;
        e->a = a;
        *out = e;
        return 0;
    }
    return parse_cmp(p, out);
}

static int parse_and(P *p, expr_t **out) {
    expr_t *e;
    if (parse_not(p, &e) != 0) return -1;
    while (eat_kw(p, "AND")) {
        expr_t *r;
        if (parse_not(p, &r) != 0) return -1;
        expr_t *n = new_expr(p, E_AND);
        if (!n) return -1;
        n->a = e;
        n->b = r;
        e = n;
    }
    *out = e;
    return 0;
}

static int parse_expr(P *p, expr_t **out) {
    expr_t *e;
    if (parse_and(p, &e) != 0) return -1;
    while (eat_kw(p, "OR")) {
        expr_t *r;
        if (parse_and(p, &r) != 0) return -1;
        expr_t *n = new_expr(p, E_OR);
        if (!n) return -1;
        n->a = e;
        n->b = r;
        e = n;
    }
    *out = e;
    return 0;
}

/* ---------------- patterns ---------------- */

static int parse_pnode(P *p, pnode_t *n) {
    expect_sym(p, "(");
    if (p->failed) return -1;
    memset(n, 0, sizeof *n);
    if (cur(p)->kind == T_IDENT && !is_kw(p, "WHERE")) {
        snprintf(n->var, sizeof n->var, "%s", cur(p)->text);
        p->pos++;
    }
    if (eat_sym(p, ":")) {
        if (expect_ident(p, n->label, sizeof n->label, "label after ':'") != 0) return -1;
        n->has_label = 1;
    }
    if (parse_props(p, n->props, &n->nprops, 16) != 0) return -1;
    expect_sym(p, ")");
    return p->failed ? -1 : 0;
}

static int parse_pedge(P *p, pedge_t *e, int dir) {
    memset(e, 0, sizeof *e);
    e->dir = dir;
    expect_sym(p, "[");
    if (p->failed) return -1;
    if (cur(p)->kind == T_IDENT) {
        snprintf(e->var, sizeof e->var, "%s", cur(p)->text);
        p->pos++;
    }
    if (eat_sym(p, ":")) {
        if (expect_ident(p, e->type, sizeof e->type, "relationship type after ':'") != 0) return -1;
        e->has_type = 1;
    }
    if (parse_props(p, e->props, &e->nprops, 16) != 0) return -1;
    expect_sym(p, "]");
    return p->failed ? -1 : 0;
}

static int parse_pattern(P *p, pattern_t *pat) {
    pnode_t *nodes = NULL, *newn;
    pedge_t *edges = NULL, *newe;
    int nn = 0, ne = 0, cn = 0, ce = 0;
    int anon = 0;
    memset(pat, 0, sizeof *pat);
    newn = realloc(nodes, (size_t)(cn = 4) * sizeof *nodes);
    if (!newn) { perr(p, "out of memory"); free(nodes); return -1; }
    nodes = newn;
    if (parse_pnode(p, &nodes[nn]) != 0) goto fail;
    if (nodes[nn].var[0] == 0) snprintf(nodes[nn].var, sizeof nodes[nn].var, "_anon%d", ++anon);
    nn++;
    while (is_sym(p, "-") || is_sym(p, "<-")) {
        int dir;
        if (eat_sym(p, "<-")) dir = -1;
        else { p->pos++; dir = 0; }
        if (ne == ce) {
            newe = realloc(edges, (size_t)(ce = ce ? ce * 2 : 4) * sizeof *edges);
            if (!newe) { perr(p, "out of memory"); goto fail; }
            edges = newe;
        }
        if (parse_pedge(p, &edges[ne], dir) != 0) goto fail;
        if (dir == 0) {
            if (eat_sym(p, "->")) edges[ne].dir = 1;
            else if (!eat_sym(p, "-")) { perr(p, "expected '->' or '-' after relationship"); goto fail; }
        } else {
            if (eat_sym(p, "->")) { perr(p, "relationship cannot have arrows on both ends"); goto fail; }
            if (!eat_sym(p, "-")) { perr(p, "expected '-' after incoming relationship"); goto fail; }
        }
        ne++;
        if (nn == cn) {
            newn = realloc(nodes, (size_t)(cn *= 2) * sizeof *nodes);
            if (!newn) { perr(p, "out of memory"); goto fail; }
            nodes = newn;
        }
        if (parse_pnode(p, &nodes[nn]) != 0) goto fail;
        if (nodes[nn].var[0] == 0) snprintf(nodes[nn].var, sizeof nodes[nn].var, "_anon%d", ++anon);
        nn++;
    }
    pat->nodes = aalloc(p->ar, (size_t)nn * sizeof(pnode_t));
    pat->edges = ne ? aalloc(p->ar, (size_t)ne * sizeof(pedge_t)) : NULL;
    if (!pat->nodes || (ne && !pat->edges)) { perr(p, "out of memory"); goto fail; }
    memcpy(pat->nodes, nodes, (size_t)nn * sizeof(pnode_t));
    if (ne) memcpy(pat->edges, edges, (size_t)ne * sizeof(pedge_t));
    pat->nnodes = nn;
    pat->nedges = ne;
    free(nodes);
    free(edges);
    return 0;
fail:
    free(nodes);
    free(edges);
    return -1;
}

static int parse_pattern_list(P *p, pattern_t **out, int *count, int maxp) {
    pattern_t *arr = NULL;
    int n = 0, cap = 0;
    for (;;) {
        if (n >= maxp) { perr(p, "too many patterns"); break; }
        if (n == cap) {
            cap = cap ? cap * 2 : 4;
            pattern_t *na = realloc(arr, (size_t)cap * sizeof *na);
            if (!na) { perr(p, "out of memory"); break; }
            arr = na;
        }
        if (parse_pattern(p, &arr[n]) != 0) break;
        n++;
        if (!eat_sym(p, ",")) break;
    }
    if (p->failed) { free(arr); return -1; }
    *out = aalloc(p->ar, (size_t)n * sizeof(pattern_t));
    if (!*out) { perr(p, "out of memory"); free(arr); return -1; }
    memcpy(*out, arr, (size_t)n * sizeof(pattern_t));
    free(arr);
    *count = n;
    return 0;
}

/* ---------------- assignments, return, order ---------------- */

static int parse_assigns(P *p, assign_t *arr, int *count, int maxa) {
    int n = 0;
    for (;;) {
        if (n >= maxa) { perr(p, "too many SET assignments"); return -1; }
        assign_t *a = &arr[n];
        memset(a, 0, sizeof *a);
        if (expect_ident(p, a->var, sizeof a->var, "variable in SET") != 0) return -1;
        expect_sym(p, ".");
        if (expect_ident(p, a->key, sizeof a->key, "property name in SET") != 0) return -1;
        expect_sym(p, "=");
        if (parse_expr(p, &a->val) != 0) return -1;
        n++;
        if (!eat_sym(p, ",")) break;
    }
    *count = n;
    return 0;
}

static void expr_name(const expr_t *e, char *out, size_t cap) {
    char b[160];
    switch (e->t) {
    case E_LIT: gdb_val_format(&e->lit, b, sizeof b); snprintf(out, cap, "%s", b); break;
    case E_VAR: snprintf(out, cap, "%s", e->var); break;
    case E_PROP: snprintf(out, cap, "%s.%s", e->var, e->prop); break;
    case E_AGG: {
        const char *fn = e->agg == AGG_COUNT || e->agg == AGG_COUNT_STAR ? "count" :
                         e->agg == AGG_SUM ? "sum" : e->agg == AGG_AVG ? "avg" :
                         e->agg == AGG_MIN ? "min" : "max";
        if (e->agg == AGG_COUNT_STAR) snprintf(out, cap, "%s(*)", fn);
        else {
            expr_name(e->a, b, sizeof b);
            snprintf(out, cap, "%s(%s)", fn, b);
        }
        break;
    }
    default: snprintf(out, cap, "expr"); break;
    }
}

static int parse_return(P *p, stmt_t *st) {
    if (!eat_kw(p, "RETURN")) return 0;
    if (eat_kw(p, "DISTINCT")) st->distinct = 1;
    for (;;) {
        if (st->nret >= 32) { perr(p, "too many RETURN items"); return -1; }
        ritem_t *it = &st->ret[st->nret];
        memset(it, 0, sizeof *it);
        if (parse_expr(p, &it->e) != 0) return -1;
        if (eat_kw(p, "AS")) {
            if (expect_ident(p, it->name, sizeof it->name, "alias after AS") != 0) return -1;
        } else expr_name(it->e, it->name, sizeof it->name);
        st->nret++;
        if (!eat_sym(p, ",")) break;
    }
    if (eat_kw(p, "ORDER")) {
        if (!eat_kw(p, "BY")) { perr(p, "expected BY after ORDER"); return -1; }
        for (;;) {
            if (st->norder >= 8) { perr(p, "too many ORDER BY items"); return -1; }
            ritem_t *it = &st->order[st->norder];
            memset(it, 0, sizeof *it);
            if (parse_expr(p, &it->e) != 0) return -1;
            expr_name(it->e, it->name, sizeof it->name);
            st->order_desc[st->norder] = 0;
            if (eat_kw(p, "DESC")) st->order_desc[st->norder] = 1;
            else eat_kw(p, "ASC");
            st->norder++;
            if (!eat_sym(p, ",")) break;
        }
    }
    if (eat_kw(p, "SKIP")) {
        if (cur(p)->kind != T_INT || cur(p)->num < 0) { perr(p, "SKIP expects a non-negative integer"); return -1; }
        st->skip = cur(p)->num;
        st->has_skip = 1;
        p->pos++;
    }
    if (eat_kw(p, "LIMIT")) {
        if (cur(p)->kind != T_INT || cur(p)->num < 0) { perr(p, "LIMIT expects a non-negative integer"); return -1; }
        st->limit = cur(p)->num;
        st->has_limit = 1;
        p->pos++;
    }
    return 0;
}

/* ---------------- statements ---------------- */

static int parse_stmt(P *p, stmt_t *st) {
    stmt_reset(st);
    if (eat_kw(p, "BEGIN")) { st->type = S_BEGIN; return 0; }
    if (eat_kw(p, "COMMIT")) { st->type = S_COMMIT; return 0; }
    if (eat_kw(p, "ROLLBACK")) { st->type = S_ROLLBACK; return 0; }
    if (eat_kw(p, "CREATE")) {
        st->type = S_CREATE;
        st->action = ACT_CREATE;
        return parse_pattern_list(p, &st->create_pats, &st->ncreate, 32);
    }
    if (eat_kw(p, "MERGE")) {
        st->type = S_MERGE;
        pattern_t pat;
        if (parse_pattern(p, &pat) != 0) return -1;
        if (pat.nnodes != 1 || pat.nedges != 0) { perr(p, "MERGE supports a single node pattern"); return -1; }
        st->pats = aalloc(p->ar, sizeof(pattern_t));
        if (!st->pats) { perr(p, "out of memory"); return -1; }
        st->pats[0] = pat;
        st->npats = 1;
        while (is_kw(p, "ON")) {
            p->pos++;
            if (eat_kw(p, "CREATE")) {
                if (!eat_kw(p, "SET")) { perr(p, "expected SET after ON CREATE"); return -1; }
                st->has_on_create = 1;
                if (parse_assigns(p, st->on_create, &st->n_on_create, 16) != 0) return -1;
            } else if (eat_kw(p, "MATCH")) {
                if (!eat_kw(p, "SET")) { perr(p, "expected SET after ON MATCH"); return -1; }
                st->has_on_match = 1;
                if (parse_assigns(p, st->on_match, &st->n_on_match, 16) != 0) return -1;
            } else { perr(p, "expected CREATE or MATCH after ON"); return -1; }
        }
        return parse_return(p, st);
    }
    if (eat_kw(p, "MATCH")) {
        st->type = S_MATCH;
        if (parse_pattern_list(p, &st->pats, &st->npats, 32) != 0) return -1;
        if (eat_kw(p, "WHERE")) {
            if (parse_expr(p, &st->where) != 0) return -1;
        }
        if (eat_kw(p, "DETACH")) {
            if (!eat_kw(p, "DELETE")) { perr(p, "expected DELETE after DETACH"); return -1; }
            st->action = ACT_DETACH;
        } else if (eat_kw(p, "DELETE")) {
            st->action = ACT_DELETE;
        } else if (eat_kw(p, "SET")) {
            st->action = ACT_SET;
            if (parse_assigns(p, st->assigns, &st->nassigns, 32) != 0) return -1;
        } else if (eat_kw(p, "CREATE")) {
            st->action = ACT_CREATE;
            if (parse_pattern_list(p, &st->create_pats, &st->ncreate, 32) != 0) return -1;
        }
        if (st->action == ACT_DELETE || st->action == ACT_DETACH) {
            for (;;) {
                if (st->ndel >= GDB_MAX_VARS) { perr(p, "too many variables in DELETE"); return -1; }
                if (expect_ident(p, st->del_vars[st->ndel], GDB_MAX_NAME, "variable in DELETE") != 0) return -1;
                st->ndel++;
                if (!eat_sym(p, ",")) break;
            }
        }
        return parse_return(p, st);
    }
    perr(p, "expected CREATE, MATCH, MERGE, BEGIN, COMMIT or ROLLBACK but found '%s'",
         cur(p)->text[0] ? cur(p)->text : "end of input");
    return -1;
}

int gdb_parse(lexer_t *lx, stmt_t *st, arena_t *ar, char *err, size_t errcap) {
    P p;
    memset(&p, 0, sizeof p);
    p.lx = lx;
    p.ar = ar;
    p.err = err;
    p.errcap = errcap;
    if (parse_stmt(&p, st) != 0) return -1;
    eat_sym(&p, ";");
    if (cur(&p)->kind != T_EOF) {
        perr(&p, "unexpected '%s' after end of statement", cur(&p)->text);
        return -1;
    }
    return p.failed ? -1 : 0;
}
