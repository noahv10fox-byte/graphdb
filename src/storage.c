#define _GNU_SOURCE
#include "gdb_internal.h"

#include <errno.h>
#include <stdarg.h>
#include <unistd.h>

void db_set_err(db_t *db, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(db->last_err, sizeof db->last_err, fmt, ap);
    va_end(ap);
}

const char *gdb_last_error(const db_t *db) { return db ? db->last_err : ""; }
long gdb_node_count(const db_t *db) { return db ? db->nnodes : 0; }
long gdb_edge_count(const db_t *db) { return db ? db->nedges : 0; }

static void free_props(prop_t *p) { free(p); }

/* ---------------- index maintenance ---------------- */

static void idx_key_label(char *buf, size_t cap, const char *label) {
    snprintf(buf, cap, "L\x1f%s", label);
}

static void idx_key_prop(char *buf, size_t cap, const char *key, const value_t *v) {
    char vt[GDB_MAX_STR * 3 + 8];
    value_token(v, vt, sizeof vt);
    snprintf(buf, cap, "P\x1f%s\x1f%s", key, vt);
}

static void idx_key_key(char *buf, size_t cap, const char *key) {
    snprintf(buf, cap, "K\x1f%s", key);
}

int db_index_node(db_t *db, const node_t *n) {
    char k[GDB_MAX_STR * 3 + 64];
    idx_key_label(k, sizeof k, n->label);
    gdb_idx_add(db->label_idx, k, n->id);
    for (int i = 0; i < n->nprops; i++) {
        if (n->props[i].val.t == V_NULL) continue;
        idx_key_prop(k, sizeof k, n->props[i].key, &n->props[i].val);
        gdb_idx_add(db->prop_idx, k, n->id);
        idx_key_key(k, sizeof k, n->props[i].key);
        gdb_idx_add(db->keys_idx, k, n->id);
    }
    return 0;
}

void db_unindex_node(db_t *db, const node_t *n) {
    char k[GDB_MAX_STR * 3 + 64];
    idx_key_label(k, sizeof k, n->label);
    gdb_idx_remove(db->label_idx, k, n->id);
    for (int i = 0; i < n->nprops; i++) {
        if (n->props[i].val.t == V_NULL) continue;
        idx_key_prop(k, sizeof k, n->props[i].key, &n->props[i].val);
        gdb_idx_remove(db->prop_idx, k, n->id);
        idx_key_key(k, sizeof k, n->props[i].key);
        gdb_idx_remove(db->keys_idx, k, n->id);
    }
}

int db_index_edge(db_t *db, const edge_t *e) { (void)db; (void)e; return 0; }
void db_unindex_edge(db_t *db, const edge_t *e) { (void)db; (void)e; }

static void reset_indexes(db_t *db) {
    gdb_idx_free(db->label_idx);
    gdb_idx_free(db->prop_idx);
    gdb_idx_free(db->keys_idx);
    db->label_idx = gdb_idx_new();
    db->prop_idx = gdb_idx_new();
    db->keys_idx = gdb_idx_new();
}

int db_rebuild_indexes(db_t *db) {
    if (!db->label_idx) return -1;
    /* clear by recreating */
    reset_indexes(db);
    for (int i = 0; i < db->nnodes; i++) db_index_node(db, &db->nodes[i]);
    return 0;
}

/* public lookup helpers */
long *gdb_label_ids(const db_t *db, const char *label, long *count) {
    char k[512];
    idx_key_label(k, sizeof k, label);
    int n = 0;
    const long long *ids = gdb_idx_get(db->label_idx, k, &n);
    long *out = n ? malloc((size_t)n * sizeof(long)) : NULL;
    for (int i = 0; i < n; i++) out[i] = (long)ids[i];
    *count = n;
    return out;
}

long *gdb_prop_ids(const db_t *db, const char *key, const value_t *val, long *count) {
    char k[1024];
    idx_key_prop(k, sizeof k, key, val);
    int n = 0;
    const long long *ids = gdb_idx_get(db->prop_idx, k, &n);
    long *out = n ? malloc((size_t)n * sizeof(long)) : NULL;
    for (int i = 0; i < n; i++) out[i] = (long)ids[i];
    *count = n;
    return out;
}

long *gdb_ids_for_key(const db_t *db, const char *key, long *count) {
    char k[512];
    idx_key_key(k, sizeof k, key);
    int n = 0;
    const long long *ids = gdb_idx_get(db->keys_idx, k, &n);
    long *out = n ? malloc((size_t)n * sizeof(long)) : NULL;
    for (int i = 0; i < n; i++) out[i] = (long)ids[i];
    *count = n;
    return out;
}

/* ---------------- entity lookup ---------------- */

node_t *db_node_by_id(const db_t *db, long long id) {
    /* ids are usually appended in increasing order, so scan backwards */
    for (int i = db->nnodes - 1; i >= 0; i--)
        if (db->nodes[i].id == id) return &db->nodes[i];
    return NULL;
}

edge_t *db_edge_by_id(const db_t *db, long long id) {
    for (int i = db->nedges - 1; i >= 0; i--)
        if (db->edges[i].id == id) return &db->edges[i];
    return NULL;
}

/* ---------------- operation lines ---------------- */

/* Splits a line in place on single spaces; returns token count. */
static int split_tokens(char *line, char **tok, int max_tok) {
    int n = 0;
    char *p = line;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        if (n >= max_tok) return -1;
        tok[n++] = p;
        while (*p && *p != ' ') p++;
        if (*p) *p++ = 0;
    }
    return n;
}

static void put_props_tokens(char **tok, int ntok, int idx, prop_t *dst, int *ndst) {
    *ndst = 0;
    int nprops = atoi(tok[idx]);
    int pos = idx + 1;
    for (int i = 0; i < nprops && pos + 1 < ntok && *ndst < 16; i++) {
        char key[GDB_MAX_NAME];
        value_t v;
        if (gdb_dec(tok[pos], key, sizeof key) != 0) continue;
        if (token_value(tok[pos + 1], &v) != 0) continue;
        pos += 2;
        if (v.t == V_NULL) continue;
        memset(&dst[*ndst], 0, sizeof dst[*ndst]);
        snprintf(dst[*ndst].key, sizeof dst[*ndst].key, "%s", key);
        dst[*ndst].val = v;
        (*ndst)++;
    }
}

static int add_node_entity(db_t *db, long long id, const char *label, const prop_t *props, int nprops) {
    if (id <= 0) return -1;
    if (db_node_by_id(db, id)) return -1;
    if (db->nnodes == db->cnodes) {
        int nc = db->cnodes ? db->cnodes * 2 : 16;
        node_t *nn = realloc(db->nodes, (size_t)nc * sizeof(node_t));
        if (!nn) return -1;
        db->nodes = nn;
        db->cnodes = nc;
    }
    node_t *n = &db->nodes[db->nnodes];
    memset(n, 0, sizeof *n);
    n->id = id;
    snprintf(n->label, sizeof n->label, "%s", label);
    if (nprops > 0) {
        n->props = calloc((size_t)nprops, sizeof(prop_t));
        if (!n->props) return -1;
        memcpy(n->props, props, (size_t)nprops * sizeof(prop_t));
        n->nprops = nprops;
        n->cprops = nprops;
    }
    db_index_node(db, n);
    db->nnodes++;
    if (id >= db->next_node_id) db->next_node_id = id + 1;
    return 0;
}

static int add_edge_entity(db_t *db, long long id, long long src, long long dst, const char *type,
                           const prop_t *props, int nprops) {
    if (id <= 0 || src <= 0 || dst <= 0) return -1;
    if (db_edge_by_id(db, id)) return -1;
    if (db->nedges == db->cedges) {
        int nc = db->cedges ? db->cedges * 2 : 16;
        edge_t *ne = realloc(db->edges, (size_t)nc * sizeof(edge_t));
        if (!ne) return -1;
        db->edges = ne;
        db->cedges = nc;
    }
    edge_t *e = &db->edges[db->nedges];
    memset(e, 0, sizeof *e);
    e->id = id;
    e->src = src;
    e->dst = dst;
    snprintf(e->type, sizeof e->type, "%s", type);
    if (nprops > 0) {
        e->props = calloc((size_t)nprops, sizeof(prop_t));
        if (!e->props) return -1;
        memcpy(e->props, props, (size_t)nprops * sizeof(prop_t));
        e->nprops = nprops;
        e->cprops = nprops;
    }
    db->nedges++;
    if (id >= db->next_edge_id) db->next_edge_id = id + 1;
    return 0;
}

static int remove_node_entity(db_t *db, long long id) {
    for (int i = 0; i < db->nedges; i++) {
        if (db->edges[i].src == id || db->edges[i].dst == id) return -1;
    }
    for (int i = 0; i < db->nnodes; i++) {
        if (db->nodes[i].id == id) {
            db_unindex_node(db, &db->nodes[i]);
            free_props(db->nodes[i].props);
            memmove(&db->nodes[i], &db->nodes[i + 1], (size_t)(db->nnodes - i - 1) * sizeof(node_t));
            db->nnodes--;
            return 0;
        }
    }
    return -1;
}

static int remove_edge_entity(db_t *db, long long id) {
    for (int i = 0; i < db->nedges; i++) {
        if (db->edges[i].id == id) {
            free_props(db->edges[i].props);
            memmove(&db->edges[i], &db->edges[i + 1], (size_t)(db->nedges - i - 1) * sizeof(edge_t));
            db->nedges--;
            return 0;
        }
    }
    return -1;
}

static int set_prop_entity(db_t *db, int is_edge, long long id, const char *key, const value_t *val) {
    if (is_edge) {
        edge_t *e = db_edge_by_id(db, id);
        if (!e) return -1;
        int rem;
        prop_set(&e->props, &e->nprops, &e->cprops, key, val, &rem);
        return 0;
    }
    node_t *n = db_node_by_id(db, id);
    if (!n) return -1;
    db_unindex_node(db, n);
    int rem;
    prop_set(&n->props, &n->nprops, &n->cprops, key, val, &rem);
    db_index_node(db, n);
    return 0;
}

static int remove_prop_entity(db_t *db, int is_edge, long long id, const char *key) {
    value_t nul = gdb_val_null();
    return set_prop_entity(db, is_edge, id, key, &nul);
}

/* Applies one operation line to memory (no logging). Returns 0 or -1. */
int db_apply_opline(db_t *db, const char *line) {
    char buf[8192];
    if (strlen(line) >= sizeof buf) return -1;
    strcpy(buf, line);
    char *tok[600];
    int nt = split_tokens(buf, tok, 600);
    if (nt < 2) return -1;
    if (strcmp(tok[0], "N") == 0) {
        if (nt < 4) return -1;
        char label[GDB_MAX_NAME];
        if (gdb_dec(tok[2], label, sizeof label) != 0) return -1;
        prop_t props[16];
        int np = 0;
        put_props_tokens(tok, nt, 3, props, &np);
        return add_node_entity(db, atoll(tok[1]), label, props, np);
    }
    if (strcmp(tok[0], "E") == 0) {
        if (nt < 6) return -1;
        char type[GDB_MAX_NAME];
        if (gdb_dec(tok[4], type, sizeof type) != 0) return -1;
        prop_t props[16];
        int np = 0;
        put_props_tokens(tok, nt, 5, props, &np);
        return add_edge_entity(db, atoll(tok[1]), atoll(tok[2]), atoll(tok[3]), type, props, np);
    }
    if (strcmp(tok[0], "DN") == 0) {
        if (nt < 2) return -1;
        return remove_node_entity(db, atoll(tok[1]));
    }
    if (strcmp(tok[0], "DE") == 0) {
        if (nt < 2) return -1;
        return remove_edge_entity(db, atoll(tok[1]));
    }
    if (strcmp(tok[0], "SP") == 0) {
        if (nt < 5) return -1;
        int is_edge = strcmp(tok[1], "E") == 0;
        if (!is_edge && strcmp(tok[1], "N") != 0) return -1;
        char key[GDB_MAX_NAME];
        if (gdb_dec(tok[3], key, sizeof key) != 0) return -1;
        value_t v;
        if (token_value(tok[4], &v) != 0) return -1;
        return set_prop_entity(db, is_edge, atoll(tok[2]), key, &v);
    }
    if (strcmp(tok[0], "RP") == 0) {
        if (nt < 4) return -1;
        int is_edge = strcmp(tok[1], "E") == 0;
        if (!is_edge && strcmp(tok[1], "N") != 0) return -1;
        char key[GDB_MAX_NAME];
        if (gdb_dec(tok[3], key, sizeof key) != 0) return -1;
        return remove_prop_entity(db, is_edge, atoll(tok[2]), key);
    }
    return -1;
}

/* ---------------- transaction log recording ---------------- */

int db_record_op(db_t *db, const char *opline) {
    if (db->ntxn == db->ctxn) {
        int nc = db->ctxn ? db->ctxn * 2 : 16;
        char **no = realloc(db->txn_ops, (size_t)nc * sizeof(char *));
        if (!no) return -1;
        db->txn_ops = no;
        db->ctxn = nc;
    }
    char *copy = strdup(opline);
    if (!copy) return -1;
    db->txn_ops[db->ntxn++] = copy;
    return 0;
}

/* Serializes the whole current state into operation lines (for backups and
 * snapshots). */
static void state_lines(const db_t *db, sbuf_t *out) {
    char vt[512], label[GDB_MAX_NAME * 3 + 4], type[GDB_MAX_NAME * 3 + 4];
    for (int i = 0; i < db->nnodes; i++) {
        const node_t *n = &db->nodes[i];
        if (n->label[0]) gdb_enc(n->label, label, sizeof label);
        else snprintf(label, sizeof label, "%%00");
        sb_addf(out, "N %lld %s %d", n->id, label, n->nprops);
        for (int k = 0; k < n->nprops; k++) {
            char key[GDB_MAX_NAME * 3 + 4];
            gdb_enc(n->props[k].key, key, sizeof key);
            value_token(&n->props[k].val, vt, sizeof vt);
            sb_addf(out, " %s %s", key, vt);
        }
        sb_addc(out, '\n');
    }
    for (int i = 0; i < db->nedges; i++) {
        const edge_t *e = &db->edges[i];
        gdb_enc(e->type, type, sizeof type);
        sb_addf(out, "E %lld %lld %lld %s %d", e->id, e->src, e->dst, type, e->nprops);
        for (int k = 0; k < e->nprops; k++) {
            char key[GDB_MAX_NAME * 3 + 4];
            gdb_enc(e->props[k].key, key, sizeof key);
            value_token(&e->props[k].val, vt, sizeof vt);
            sb_addf(out, " %s %s", key, vt);
        }
        sb_addc(out, '\n');
    }
}

static void free_state(db_t *db) {
    for (int i = 0; i < db->nnodes; i++) free_props(db->nodes[i].props);
    for (int i = 0; i < db->nedges; i++) free_props(db->edges[i].props);
    db->nnodes = db->nedges = 0;
    db->next_node_id = db->next_edge_id = 1;
    reset_indexes(db);
}

/* ---------------- transactions ---------------- */

int db_txn_begin(db_t *db) {
    if (db->backup_ops) {
        db_set_err(db, "transaction already active");
        return -1;
    }
    sbuf_t sb;
    sb_init(&sb);
    state_lines(db, &sb);
    if (sb.err) { sb_free(&sb); db_set_err(db, "out of memory"); return -1; }
    /* split lines into backup_ops */
    int cap = 16, n = 0;
    char **lines = malloc((size_t)cap * sizeof(char *));
    if (!lines) { sb_free(&sb); return -1; }
    char *p = sb.p;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        if (n == cap) {
            cap *= 2;
            char **nl2 = realloc(lines, (size_t)cap * sizeof(char *));
            if (!nl2) break;
            lines = nl2;
        }
        lines[n++] = strdup(p);
        p = nl ? nl + 1 : NULL;
    }
    sb_free(&sb);
    db->backup_ops = lines;
    db->nbackup = n;
    db->bak_next_node = db->next_node_id;
    db->bak_next_edge = db->next_edge_id;
    return 0;
}

static void free_backup(db_t *db) {
    if (!db->backup_ops) return;
    for (int i = 0; i < db->nbackup; i++) free(db->backup_ops[i]);
    free(db->backup_ops);
    db->backup_ops = NULL;
    db->nbackup = 0;
}

static int append_wal(db_t *db) {
    if (db->ntxn == 0) return 0;
    sbuf_t sb;
    sb_init(&sb);
    for (int i = 0; i < db->ntxn; i++) {
        uint32_t c = gdb_crc32(db->txn_ops[i], strlen(db->txn_ops[i]));
        char hex[9];
        gdb_hex32(c, hex);
        sb_addf(&sb, "W %s %s\n", hex, db->txn_ops[i]);
    }
    if (sb.err) { sb_free(&sb); db_set_err(db, "out of memory"); return -1; }
    char path[1100];
    snprintf(path, sizeof path, "%s/wal.log", db->dir);
    FILE *f = fopen(path, "ab");
    if (!f) { sb_free(&sb); db_set_err(db, "cannot open WAL: %s", strerror(errno)); return -1; }
    size_t w = fwrite(sb.p, 1, sb.len, f);
    int ok = (w == sb.len) && fflush(f) == 0 && fsync(fileno(f)) == 0;
    fclose(f);
    if (!ok) { sb_free(&sb); db_set_err(db, "cannot write WAL"); return -1; }
    db->wal_bytes += sb.len;
    db->ops_since_compact += db->ntxn;
    sb_free(&sb);
    return 0;
}

static void clear_txn_ops(db_t *db) {
    for (int i = 0; i < db->ntxn; i++) free(db->txn_ops[i]);
    free(db->txn_ops);
    db->txn_ops = NULL;
    db->ntxn = 0;
    db->ctxn = 0;
}

int db_txn_commit(db_t *db) {
    int rc = append_wal(db);
    clear_txn_ops(db);
    free_backup(db);
    if (rc != 0) return -1;
    if (db->wal_bytes > 262144 || db->ops_since_compact > 2000) {
        if (gdb_compact(db) != 0) return -1;
    }
    return 0;
}

int db_txn_rollback(db_t *db) {
    free_state(db);
    for (int i = 0; i < db->nbackup; i++) {
        if (db_apply_opline(db, db->backup_ops[i]) != 0) {
            free_backup(db);
            clear_txn_ops(db);
            db_set_err(db, "rollback failed: corrupt backup state");
            return -1;
        }
    }
    db->next_node_id = db->bak_next_node;
    db->next_edge_id = db->bak_next_edge;
    clear_txn_ops(db);
    free_backup(db);
    return 0;
}

/* ---------------- snapshot and WAL files ---------------- */

int gdb_compact(db_t *db) {
    char path[1100];
    snprintf(path, sizeof path, "%s/data.gdb", db->dir);
    sbuf_t body;
    sb_init(&body);
    sb_add(&body, "GDB1\n");
    state_lines(db, &body);
    uint32_t c = gdb_crc32(body.p, body.len);
    char hex[9];
    gdb_hex32(c, hex);
    sb_addf(&body, "CRC %s\n", hex);
    if (body.err) { sb_free(&body); db_set_err(db, "out of memory"); return -1; }
    int rc = gdb_write_atomic(path, body.p, body.len);
    sb_free(&body);
    if (rc != 0) { db_set_err(db, "cannot write snapshot: %s", strerror(errno)); return -1; }
    snprintf(path, sizeof path, "%s/wal.log", db->dir);
    FILE *f = fopen(path, "wb"); /* truncate after the snapshot is durable */
    if (f) fclose(f);
    db->wal_bytes = 0;
    db->ops_since_compact = 0;
    return 0;
}

static int load_snapshot(db_t *db) {
    char path[1100];
    snprintf(path, sizeof path, "%s/data.gdb", db->dir);
    size_t len = 0;
    char *buf = gdb_slurp(path, &len);
    if (!buf) return 0; /* no snapshot yet */
    if (len < 5 || memcmp(buf, "GDB1\n", 5) != 0) {
        free(buf);
        db_set_err(db, "corrupt snapshot: bad header");
        return -1;
    }
    /* the file ends with "CRC xxxxxxxx\n" (13 bytes); the CRC covers every
     * byte before that line */
    if (len < 13 + 4 + 5 || buf[len - 1] != '\n') { free(buf); db_set_err(db, "corrupt snapshot: truncated"); return -1; }
    size_t crc_start = len - 13;
    if (memcmp(buf + crc_start, "CRC ", 4) != 0) {
        free(buf);
        db_set_err(db, "corrupt snapshot: missing checksum");
        return -1;
    }
    uint32_t want;
    char hex[9];
    memcpy(hex, buf + crc_start + 4, 8);
    hex[8] = 0;
    if (gdb_hex_parse(hex, &want) != 0) { free(buf); db_set_err(db, "corrupt snapshot: bad checksum line"); return -1; }
    uint32_t got = gdb_crc32(buf, crc_start);
    if (got != want) {
        free(buf);
        db_set_err(db, "corrupt snapshot: checksum mismatch");
        return -1;
    }
    buf[crc_start] = 0;
    /* first line is the header */
    char *p = strchr(buf, '\n');
    p = p ? p + 1 : NULL;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        if (db_apply_opline(db, p) != 0) {
            free(buf);
            db_set_err(db, "corrupt snapshot: invalid record");
            return -1;
        }
        p = nl ? nl + 1 : NULL;
    }
    free(buf);
    return 0;
}

static int load_wal(db_t *db) {
    char path[1100];
    snprintf(path, sizeof path, "%s/wal.log", db->dir);
    size_t len = 0;
    char *buf = gdb_slurp(path, &len);
    if (!buf) return 0;
    size_t pos = 0, good = 0;
    while (pos < len) {
        size_t nl = pos;
        while (nl < len && buf[nl] != '\n') nl++;
        if (nl >= len) break; /* torn last line */
        buf[nl] = 0;
        const char *line = buf + pos;
        size_t ll = nl - pos;
        char hex[9] = "";
        int ok = 0;
        uint32_t want;
        if (ll > 11 && line[0] == 'W' && line[1] == ' ' && line[10] == ' ') {
            memcpy(hex, line + 2, 8);
            hex[8] = 0;
            if (gdb_hex_parse(hex, &want) == 0) {
                const char *op = line + 11;
                uint32_t got = gdb_crc32(op, strlen(op));
                if (got == want && db_apply_opline(db, op) == 0) ok = 1;
            }
        }
        if (!ok) {
            db->torn_wal = 1;
            break;
        }
        good = nl + 1;
        pos = nl + 1;
    }
    free(buf);
    if (db->torn_wal) {
        /* discard the invalid tail so later commits append to clean state */
        FILE *f = fopen(path, "rb+");
        if (f) {
            if (ftruncate(fileno(f), (off_t)good) != 0) { /* ignore */ }
            fclose(f);
        }
    }
    db->wal_bytes = good;
    return 0;
}

int gdb_open(db_t **out, const char *dir) {
    *out = NULL;
    if (!dir || !*dir) return -1;
    if (gdb_mkdir_p(dir) != 0) return -1;
    db_t *db = calloc(1, sizeof *db);
    if (!db) return -1;
    snprintf(db->dir, sizeof db->dir, "%s", dir);
    db->next_node_id = db->next_edge_id = 1;
    reset_indexes(db);
    if (!db->label_idx || !db->prop_idx || !db->keys_idx) { gdb_close(db); return -1; }
    if (load_snapshot(db) != 0) { gdb_close(db); return -1; }
    if (load_wal(db) != 0) { gdb_close(db); return -1; }
    *out = db;
    return 0;
}

void gdb_close(db_t *db) {
    if (!db) return;
    clear_txn_ops(db);
    free_backup(db);
    free_state(db);
    gdb_idx_free(db->label_idx);
    gdb_idx_free(db->prop_idx);
    gdb_idx_free(db->keys_idx);
    free(db->nodes);
    free(db->edges);
    free(db);
}

/* Checks snapshot CRCs and every complete WAL record without mutating files. */
int gdb_check(const char *dir, char *msg, size_t msgcap) {
    char path[1100];
    snprintf(path, sizeof path, "%s/data.gdb", dir);
    size_t len = 0;
    char *buf = gdb_slurp(path, &len);
    long snap_nodes = 0;
    if (buf) {
        if (len < 5 || memcmp(buf, "GDB1\n", 5) != 0) {
            snprintf(msg, msgcap, "snapshot: bad header");
            free(buf);
            return -1;
        }
        if (len < 13 + 4 + 5 || buf[len - 1] != '\n' || memcmp(buf + len - 13, "CRC ", 4) != 0) {
            snprintf(msg, msgcap, "snapshot: truncated or missing checksum");
            free(buf);
            return -1;
        }
        uint32_t want, got = gdb_crc32(buf, len - 13);
        char hex[9];
        memcpy(hex, buf + len - 9, 8);
        hex[8] = 0;
        if (gdb_hex_parse(hex, &want) != 0 || want != got) {
            snprintf(msg, msgcap, "snapshot: checksum mismatch");
            free(buf);
            return -1;
        }
        /* count records roughly (skip the 5-byte GDB1 header line) */
        for (size_t i = 4; i + 1 < len - 13; i++)
            if (buf[i] == '\n' && (buf[i + 1] == 'N' || buf[i + 1] == 'E')) snap_nodes++;
        free(buf);
    }
    snprintf(path, sizeof path, "%s/wal.log", dir);
    buf = gdb_slurp(path, &len);
    long wal_rec = 0, bad = 0;
    if (buf) {
        char hex[9];
        size_t pos = 0;
        while (pos < len) {
            size_t nl = pos;
            while (nl < len && buf[nl] != '\n') nl++;
            if (nl >= len) { bad++; break; } /* torn tail */
            buf[nl] = 0;
            const char *line = buf + pos;
            uint32_t want;
            memcpy(hex, line + 2, 8);
            hex[8] = 0;
            if (strlen(line) <= 11 || line[0] != 'W' || line[1] != ' ' || line[10] != ' ' ||
                gdb_hex_parse(hex, &want) != 0 ||
                gdb_crc32(line + 11, strlen(line + 11)) != want) {
                bad++;
                break;
            }
            wal_rec++;
            pos = nl + 1;
        }
        free(buf);
    }
    if (bad) {
        snprintf(msg, msgcap, "wal: %ld valid records, corrupt or torn record at record %ld", wal_rec, wal_rec + 1);
        return -1;
    }
    snprintf(msg, msgcap, "ok: snapshot records=%ld, wal records=%ld", snap_nodes, wal_rec);
    return 0;
}

int gdb_run_dir(const char *dir, const char *input, char **out, char *err, size_t errcap) {
    db_t *db = NULL;
    if (gdb_open(&db, dir) != 0) {
        if (err && errcap) snprintf(err, errcap, "cannot open database %s", dir);
        return -1;
    }
    int rc = gdb_run(db, input, out);
    if (rc != 0 && err && errcap) snprintf(err, errcap, "%s", gdb_last_error(db));
    gdb_close(db);
    return rc;
}
