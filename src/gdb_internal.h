#ifndef GDB_INTERNAL_H
#define GDB_INTERNAL_H

#include "graphdb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- strings and buffers ---------------- */

typedef struct {
    char *p;
    size_t len, cap;
    int err;
} sbuf_t;

void sb_init(sbuf_t *sb);
void sb_free(sbuf_t *sb);
void sb_add(sbuf_t *sb, const char *s);
void sb_addn(sbuf_t *sb, const char *s, size_t n);
void sb_addc(sbuf_t *sb, char c);
void sb_addf(sbuf_t *sb, const char *fmt, ...);

uint32_t gdb_crc32(const void *data, size_t len);
void gdb_hex32(uint32_t v, char out[9]);
int gdb_hex_parse(const char *s, uint32_t *out);
void gdb_enc(const char *in, char *out, size_t cap);
int gdb_dec(const char *in, char *out, size_t cap);
char *gdb_slurp(const char *path, size_t *len);
int gdb_write_atomic(const char *path, const void *data, size_t len);
int gdb_mkdir_p(const char *path);

/* ---------------- lexer ---------------- */

typedef enum { T_EOF = 0, T_IDENT, T_STRING, T_INT, T_SYM } tkind_t;
typedef struct {
    tkind_t kind;
    char text[256];
    long long num;
} tok_t;

typedef struct {
    tok_t *toks;
    int n, cap;
    char err[256];
    int had_err;
} lexer_t;

int gdb_lex(const char *input, lexer_t *lx);
void gdb_lex_free(lexer_t *lx);

/* ---------------- AST ---------------- */

typedef enum {
    E_LIT, E_VAR, E_PROP, E_CMP, E_AND, E_OR, E_NOT, E_ISNULL, E_ISNOTNULL,
    E_CONTAINS, E_STARTS, E_ENDS, E_AGG, E_NEG
} etype_t;

typedef enum { CMP_EQ, CMP_NE, CMP_LT, CMP_LE, CMP_GT, CMP_GE } cmpop_t;
typedef enum { AGG_COUNT_STAR, AGG_COUNT, AGG_SUM, AGG_AVG, AGG_MIN, AGG_MAX } agg_t;

typedef struct expr expr_t;
struct expr {
    etype_t t;
    value_t lit;
    char var[GDB_MAX_NAME], prop[GDB_MAX_NAME];
    int cmp;
    int agg;
    expr_t *a, *b;
};

typedef struct {
    char var[GDB_MAX_NAME];
    char label[GDB_MAX_NAME];
    int has_label;
    prop_t props[16];
    int nprops;
} pnode_t;

typedef struct {
    int dir; /* 1 outgoing, -1 incoming, 0 undirected */
    char var[GDB_MAX_NAME];
    char type[GDB_MAX_NAME];
    int has_type;
    prop_t props[16];
    int nprops;
} pedge_t;

typedef struct {
    pnode_t *nodes;
    int nnodes;
    pedge_t *edges;
    int nedges;
} pattern_t;

typedef struct {
    char var[GDB_MAX_NAME];
    char key[GDB_MAX_NAME];
    expr_t *val;
} assign_t;

typedef struct {
    char name[128];
    expr_t *e;
} ritem_t;

typedef enum { S_CREATE, S_MATCH, S_MERGE, S_BEGIN, S_COMMIT, S_ROLLBACK, S_SET, S_DELETE, S_DETACH } stype_t;
typedef enum { ACT_NONE, ACT_CREATE, ACT_SET, ACT_DELETE, ACT_DETACH } action_t;

typedef struct {
    stype_t type;
    pattern_t *pats;
    int npats;
    expr_t *where;
    action_t action;
    pattern_t *create_pats;
    int ncreate;
    assign_t assigns[32];
    int nassigns;
    char del_vars[GDB_MAX_VARS][GDB_MAX_NAME];
    int ndel;
    assign_t on_create[16];
    int n_on_create;
    assign_t on_match[16];
    int n_on_match;
    int has_on_create, has_on_match;
    ritem_t ret[32];
    int nret;
    int distinct;
    ritem_t order[8];
    int norder;
    int order_desc[8];
    long long skip, limit;
    int has_skip, has_limit;
} stmt_t;

typedef struct {
    void **ptrs;
    int n, cap;
} arena_t;

void *aalloc(arena_t *a, size_t size);
void arena_free(arena_t *a);

int gdb_parse(lexer_t *lx, stmt_t *st, arena_t *ar, char *err, size_t errcap);
void stmt_reset(stmt_t *st);

typedef struct {
    int n;
    struct {
        char name[GDB_MAX_NAME];
        int is_edge;
        long long id;
    } b[GDB_MAX_VARS];
} binding_t;

typedef struct {
    binding_t *r;
    int n, cap;
} rows_t;

static void rows_init(rows_t *rs) { rs->r = NULL; rs->n = rs->cap = 0; }
static void rows_free(rows_t *rs) { free(rs->r); rs->r = NULL; rs->n = rs->cap = 0; }
static binding_t *rows_add(rows_t *rs) {
    if (rs->n == rs->cap) {
        int nc = rs->cap ? rs->cap * 2 : 16;
        binding_t *nr = realloc(rs->r, (size_t)nc * sizeof(binding_t));
        if (!nr) return NULL;
        rs->r = nr;
        rs->cap = nc;
    }
    binding_t *b = &rs->r[rs->n++];
    memset(b, 0, sizeof *b);
    return b;
}

/* ---------------- executor ---------------- */
int gdb_validate_stmt(db_t *db, const stmt_t *st);
int emit_return(db_t *db, stmt_t *st, binding_t *rows, int nrows, sbuf_t *out);
value_t eval_expr(db_t *db, const expr_t *e, const binding_t *row, int *err);
int bind_find(const binding_t *b, const char *name);
int expr_has_agg(const expr_t *e);
int bind_put(binding_t *b, const char *name, int is_edge, long long id);
int bind_uses_id(const binding_t *b, int is_edge, long long id, const char *except);
int node_matches(const node_t *n, const pnode_t *pn);
long long *node_candidates(const db_t *db, const pnode_t *pn, int *count);
int match_patterns(db_t *db, const pattern_t *pats, int npats, rows_t *out);

/* ---------------- storage ---------------- */

struct db {
    char dir[1024];
    node_t *nodes;
    int nnodes, cnodes;
    edge_t *edges;
    int nedges, cedges;
    long long next_node_id, next_edge_id;
    idx_map_t *label_idx; /* key: label */
    idx_map_t *prop_idx;  /* key: propkey \x1f type:value */
    idx_map_t *keys_idx;  /* key: prop key, ids of nodes having it */
    long long *free_n;    /* unused */
    long long *del_nodes;
    int ndel_nodes, cdel_nodes;
    long long *del_edges;
    int ndel_edges, cdel_edges;
    /* transaction state */
    int in_txn;      /* explicit transaction active */
    int txn_depth;   /* >0 while a statement is being applied */
    char **txn_ops;
    int ntxn, ctxn;
    char **backup_ops;
    int nbackup;
    char *backup_name; /* snapshot backup file path */
    long long bak_next_node, bak_next_edge;
    char last_err[512];
    int torn_wal;
    size_t wal_bytes;
    int ops_since_compact;
};

void db_set_err(db_t *db, const char *fmt, ...);
int db_apply_opline(db_t *db, const char *line);
node_t *db_node_by_id(const db_t *db, long long id);
edge_t *db_edge_by_id(const db_t *db, long long id);
int db_rebuild_indexes(db_t *db);
int db_txn_begin(db_t *db);
int db_txn_commit(db_t *db);
int db_txn_rollback(db_t *db);
int db_record_op(db_t *db, const char *opline);
int db_index_node(db_t *db, const node_t *n);
int db_index_edge(db_t *db, const edge_t *e);
void db_unindex_node(db_t *db, const node_t *n);
void db_unindex_edge(db_t *db, const edge_t *e);

/* value helpers internal */
int val_equal(const value_t *a, const value_t *b);
int value_token(const value_t *v, char *out, size_t cap);
int token_value(const char *tok, value_t *out);
int prop_get(const prop_t *props, int n, const char *key, value_t *out);
void prop_set(prop_t **props, int *n, int *cap, const char *key, const value_t *val, int *removed);
int prop_remove(prop_t *props, int n, const char *key);

/* executor */
int gdb_exec_stmt(db_t *db, stmt_t *st, sbuf_t *out);
int gdb_split_statements(const char *input, char ***out, int *n);
int gdb_run(db_t *db, const char *input, char **out);

/* query splitting on top-level ';' respecting quotes */
int gdb_split_statements(const char *input, char ***out, int *n);

#endif
