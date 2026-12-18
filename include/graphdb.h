#ifndef GRAPHDB_H
#define GRAPHDB_H

#include <stddef.h>
#include <stdint.h>

#define GDB_VERSION "0.2.0"
#define GDB_MAX_STR 192
#define GDB_MAX_NAME 64
#define GDB_MAX_VARS 16

typedef enum { V_NULL = 0, V_INT = 1, V_STR = 2, V_BOOL = 3 } vtype_t;

typedef struct {
    vtype_t t;
    long long i;
    int b;
    char s[GDB_MAX_STR];
} value_t;

typedef struct {
    char key[GDB_MAX_NAME];
    value_t val;
} prop_t;

typedef struct {
    long long id;
    char label[GDB_MAX_NAME];
    prop_t *props;
    int nprops, cprops;
} node_t;

typedef struct {
    long long id;
    long long src, dst;
    char type[GDB_MAX_NAME];
    prop_t *props;
    int nprops, cprops;
} edge_t;

typedef struct db db_t;

/* lifecycle */
int gdb_open(db_t **out, const char *dir);
void gdb_close(db_t *db);
int gdb_compact(db_t *db);
int gdb_check(const char *dir, char *msg, size_t msgcap);
long gdb_node_count(const db_t *db);
long gdb_edge_count(const db_t *db);
const char *gdb_last_error(const db_t *db);

/* Run one or more ';' separated statements. On success writes result text
 * (caller frees) to *out when out != NULL; on error returns -1 and stores a
 * message in db's last error. */
int gdb_run(db_t *db, const char *input, char **out);
/* Run a query against a directory in one call (opens, runs, closes). */
int gdb_run_dir(const char *dir, const char *input, char **out, char *err, size_t errcap);

/* value helpers (public for tests) */
value_t gdb_val_null(void);
value_t gdb_val_int(long long i);
value_t gdb_val_bool(int b);
value_t gdb_val_str(const char *s);
int gdb_val_cmp(const value_t *a, const value_t *b);
void gdb_val_format(const value_t *v, char *out, size_t cap);
int gdb_parse_value(const char *s, value_t *out);

/* index lookup used by tests and the executor */
typedef struct idx_map idx_map_t;
long *gdb_label_ids(const db_t *db, const char *label, long *count);
long *gdb_prop_ids(const db_t *db, const char *key, const value_t *val, long *count);
long *gdb_ids_for_key(const db_t *db, const char *key, long *count);

/* index map helpers (exposed for unit tests) */
idx_map_t *gdb_idx_new(void);
void gdb_idx_free(idx_map_t *m);
int gdb_idx_add(idx_map_t *m, const char *key, long long id);
int gdb_idx_remove(idx_map_t *m, const char *key, long long id);
const long long *gdb_idx_get(const idx_map_t *m, const char *key, int *count);
long gdb_idx_entries(const idx_map_t *m);

#endif
