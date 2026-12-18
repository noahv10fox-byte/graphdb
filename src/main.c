#define _GNU_SOURCE
#include "gdb_internal.h"

#include <unistd.h>

static void usage(FILE *f) {
    fprintf(f,
            "usage: graphdb <dir> query <statement>\n"
            "       graphdb <dir> exec <file>\n"
            "       graphdb <dir> shell\n"
            "       graphdb <dir> dump\n"
            "       graphdb <dir> stats\n"
            "       graphdb <dir> compact\n"
            "       graphdb <dir> check\n"
            "       graphdb version\n");
}

static int cmd_query(const char *dir, int argc, char **argv) {
    sbuf_t q;
    sb_init(&q);
    for (int i = 0; i < argc; i++) {
        if (i) sb_addc(&q, ' ');
        sb_add(&q, argv[i]);
    }
    if (q.err) { sb_free(&q); fprintf(stderr, "error: out of memory\n"); return 1; }
    db_t *db = NULL;
    if (gdb_open(&db, dir) != 0) {
        fprintf(stderr, "error: cannot open database at %s\n", dir);
        return 1;
    }
    char *out = NULL;
    int rc = gdb_run(db, q.p ? q.p : "", &out);
    sb_free(&q);
    if (rc != 0) {
        fprintf(stderr, "error: %s\n", gdb_last_error(db));
        gdb_close(db);
        free(out);
        return 1;
    }
    if (out) fputs(out, stdout);
    free(out);
    gdb_close(db);
    return 0;
}

static int run_text(db_t *db, const char *text, const char *shown) {
    char *out = NULL;
    if (gdb_run(db, text, &out) != 0) {
        fprintf(stderr, "%s error: %s\n", shown, gdb_last_error(db));
        free(out);
        return 1;
    }
    if (out) fputs(out, stdout);
    free(out);
    return 0;
}

static int cmd_exec(const char *dir, const char *path) {
    size_t len = 0;
    char *text = gdb_slurp(path, &len);
    if (!text) {
        fprintf(stderr, "error: cannot read %s\n", path);
        return 1;
    }
    db_t *db = NULL;
    if (gdb_open(&db, dir) != 0) { free(text); fprintf(stderr, "error: cannot open database at %s\n", dir); return 1; }
    int rc = run_text(db, text, "exec");
    free(text);
    gdb_close(db);
    return rc;
}

/* Returns 1 when the buffer ends a complete statement (top-level ';'). */
static int has_terminator(const char *s) {
    int q = 0;
    char last = 0;
    for (const char *p = s; *p; p++) {
        if (q) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == q) q = 0;
            continue;
        }
        if (*p == '\'' || *p == '"') { q = *p; continue; }
        if (*p == ';') last = ';';
        else if ((unsigned char)*p > ' ') last = *p;
    }
    return last == ';';
}

static int cmd_shell(const char *dir) {
    db_t *db = NULL;
    if (gdb_open(&db, dir) != 0) { fprintf(stderr, "error: cannot open database at %s\n", dir); return 1; }
    sbuf_t acc;
    sb_init(&acc);
    char line[4096];
    int rc = 0;
    while (fgets(line, sizeof line, stdin)) {
        sb_add(&acc, line);
        if (!has_terminator(acc.p ? acc.p : "")) continue;
        if (run_text(db, acc.p, "shell") != 0) rc = 1;
        acc.len = 0;
        if (acc.p) acc.p[0] = 0;
    }
    if (acc.len > 0) {
        int blank = 1;
        for (size_t i = 0; i < acc.len; i++)
            if ((unsigned char)acc.p[i] > ' ') blank = 0;
        if (!blank && run_text(db, acc.p, "shell") != 0) rc = 1;
    }
    sb_free(&acc);
    gdb_close(db);
    return rc;
}

static void print_value(const value_t *v) {
    char buf[GDB_MAX_STR * 2 + 16];
    gdb_val_format(v, buf, sizeof buf);
    fputs(buf, stdout);
}

static int cmd_dump(const char *dir) {
    db_t *db = NULL;
    if (gdb_open(&db, dir) != 0) { fprintf(stderr, "error: cannot open database at %s\n", dir); return 1; }
    for (int i = 0; i < db->nnodes; i++) {
        node_t *n = &db->nodes[i];
        printf("node %lld %s", n->id, n->label[0] ? n->label : "-");
        for (int k = 0; k < n->nprops; k++) {
            printf(" %s=", n->props[k].key);
            print_value(&n->props[k].val);
        }
        printf("\n");
    }
    for (int i = 0; i < db->nedges; i++) {
        edge_t *e = &db->edges[i];
        printf("edge %lld %lld->%lld %s", e->id, e->src, e->dst, e->type);
        for (int k = 0; k < e->nprops; k++) {
            printf(" %s=", e->props[k].key);
            print_value(&e->props[k].val);
        }
        printf("\n");
    }
    gdb_close(db);
    return 0;
}

static int cmd_stats(const char *dir) {
    db_t *db = NULL;
    if (gdb_open(&db, dir) != 0) { fprintf(stderr, "error: cannot open database at %s\n", dir); return 1; }
    printf("nodes=%d edges=%d next_node_id=%lld next_edge_id=%lld\n", db->nnodes, db->nedges,
           db->next_node_id, db->next_edge_id);
    printf("label_index_keys=%ld prop_index_keys=%ld property_key_index_keys=%ld\n",
           gdb_idx_entries(db->label_idx), gdb_idx_entries(db->prop_idx), gdb_idx_entries(db->keys_idx));
    long nlabel = 0, nkey = 0;
    long *ids = gdb_label_ids(db, "Person", &nlabel);
    free(ids);
    ids = gdb_ids_for_key(db, "name", &nkey);
    free(ids);
    printf("wal_bytes=%zu\n", db->wal_bytes);
    gdb_close(db);
    return 0;
}

static int cmd_compact(const char *dir) {
    db_t *db = NULL;
    if (gdb_open(&db, dir) != 0) { fprintf(stderr, "error: cannot open database at %s\n", dir); return 1; }
    int rc = gdb_compact(db);
    if (rc != 0) fprintf(stderr, "error: %s\n", gdb_last_error(db));
    else printf("OK: compacted nodes=%d edges=%d\n", db->nnodes, db->nedges);
    gdb_close(db);
    return rc == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "version") == 0) {
        printf("graphdb %s\n", GDB_VERSION);
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "help") == 0) { usage(stdout); return 0; }
    if (argc < 3) { usage(stderr); return 2; }
    const char *dir = argv[1];
    const char *cmd = argv[2];
    if (strcmp(cmd, "query") == 0) {
        if (argc < 4) { usage(stderr); return 2; }
        return cmd_query(dir, argc - 3, argv + 3);
    }
    if (strcmp(cmd, "exec") == 0) {
        if (argc < 4) { usage(stderr); return 2; }
        return cmd_exec(dir, argv[3]);
    }
    if (strcmp(cmd, "shell") == 0) return cmd_shell(dir);
    if (strcmp(cmd, "dump") == 0) return cmd_dump(dir);
    if (strcmp(cmd, "stats") == 0) return cmd_stats(dir);
    if (strcmp(cmd, "compact") == 0) return cmd_compact(dir);
    if (strcmp(cmd, "check") == 0) {
        char msg[512];
        int rc = gdb_check(dir, msg, sizeof msg);
        if (rc == 0) printf("%s\n", msg);
        else printf("corrupt: %s\n", msg);
        return rc == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) { usage(stdout); return 0; }
    fprintf(stderr, "error: unknown command '%s'\n", cmd);
    usage(stderr);
    return 2;
}
