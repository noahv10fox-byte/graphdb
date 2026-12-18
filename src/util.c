#define _GNU_SOURCE
#include "gdb_internal.h"

#include <errno.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* ---------------- sbuf ---------------- */

void sb_init(sbuf_t *sb) { sb->p = NULL; sb->len = sb->cap = 0; sb->err = 0; }
void sb_free(sbuf_t *sb) { free(sb->p); sb->p = NULL; sb->len = sb->cap = 0; }

static void sb_reserve(sbuf_t *sb, size_t extra) {
    if (sb->err) return;
    if (sb->len + extra + 1 <= sb->cap) return;
    size_t nc = sb->cap ? sb->cap : 64;
    while (nc < sb->len + extra + 1) nc *= 2;
    char *np = realloc(sb->p, nc);
    if (!np) { sb->err = 1; return; }
    sb->p = np;
    sb->cap = nc;
}

void sb_addn(sbuf_t *sb, const char *s, size_t n) {
    sb_reserve(sb, n);
    if (sb->err) return;
    memcpy(sb->p + sb->len, s, n);
    sb->len += n;
    sb->p[sb->len] = 0;
}

void sb_add(sbuf_t *sb, const char *s) { sb_addn(sb, s, strlen(s)); }
void sb_addc(sbuf_t *sb, char c) { sb_addn(sb, &c, 1); }

void sb_addf(sbuf_t *sb, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) { sb->err = 1; return; }
    if ((size_t)n >= sizeof tmp) {
        char *big = malloc((size_t)n + 1);
        if (!big) { sb->err = 1; return; }
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        sb_addn(sb, big, (size_t)n);
        free(big);
        return;
    }
    sb_addn(sb, tmp, (size_t)n);
}

/* ---------------- crc, hex ---------------- */

static uint32_t crc_table[256];
static int crc_ready = 0;

uint32_t gdb_crc32(const void *data, size_t len) {
    if (!crc_ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
        crc_ready = 1;
    }
    const unsigned char *p = data;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) c = crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

void gdb_hex32(uint32_t v, char out[9]) { snprintf(out, 9, "%08x", v); }

int gdb_hex_parse(const char *s, uint32_t *out) {
    if (strlen(s) != 8) return -1;
    uint32_t v = 0;
    for (int i = 0; i < 8; i++) {
        char c = s[i];
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return -1;
        v = (v << 4) | (uint32_t)d;
    }
    *out = v;
    return 0;
}

/* ---------------- token escaping ---------------- */

static int enc_safe(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '.' || c == '-' || c == ':' || c == '@' || c == '+' || c == '*';
}

void gdb_enc(const char *in, char *out, size_t cap) {
    size_t o = 0;
    static const char hex[] = "0123456789ABCDEF";
    if (!cap) return;
    for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
        if (o + 4 >= cap) break;
        if (enc_safe(*p)) out[o++] = (char)*p;
        else {
            out[o++] = '%';
            out[o++] = hex[*p >> 4];
            out[o++] = hex[*p & 15];
        }
    }
    out[o] = 0;
}

static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int gdb_dec(const char *in, char *out, size_t cap) {
    size_t o = 0;
    if (!cap) return -1;
    for (const char *p = in; *p; p++) {
        if (o + 1 >= cap) { out[o] = 0; return -1; }
        if (*p == '%') {
            int h = hexv(p[1]), l = h >= 0 ? hexv(p[2]) : -1;
            if (h < 0 || l < 0) { out[o] = 0; return -1; }
            out[o++] = (char)((h << 4) | l);
            p += 2;
        } else out[o++] = *p;
    }
    out[o] = 0;
    return 0;
}

/* ---------------- files ---------------- */

char *gdb_slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (rd != (size_t)sz) { free(buf); return NULL; }
    buf[sz] = 0;
    if (len) *len = (size_t)sz;
    return buf;
}

int gdb_mkdir_p(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", path);
    size_t n = strlen(tmp);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return -1;
    return 0;
}

int gdb_write_atomic(const char *path, const void *data, size_t len) {
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, len, f);
    if (w != len || fflush(f) != 0) { fclose(f); unlink(tmp); return -1; }
    fclose(f);
    if (rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

/* ---------------- values ---------------- */

value_t gdb_val_null(void) { value_t v; memset(&v, 0, sizeof v); v.t = V_NULL; return v; }
value_t gdb_val_int(long long i) { value_t v; memset(&v, 0, sizeof v); v.t = V_INT; v.i = i; return v; }
value_t gdb_val_bool(int b) { value_t v; memset(&v, 0, sizeof v); v.t = V_BOOL; v.b = b ? 1 : 0; return v; }
value_t gdb_val_str(const char *s) {
    value_t v;
    memset(&v, 0, sizeof v);
    v.t = V_STR;
    snprintf(v.s, sizeof v.s, "%s", s ? s : "");
    return v;
}

int val_equal(const value_t *a, const value_t *b) {
    if (a->t != b->t) return 0;
    switch (a->t) {
    case V_NULL: return 1;
    case V_INT: return a->i == b->i;
    case V_BOOL: return a->b == b->b;
    case V_STR: return strcmp(a->s, b->s) == 0;
    }
    return 0;
}

int gdb_val_cmp(const value_t *a, const value_t *b) {
    if (a->t == V_NULL || b->t == V_NULL) {
        if (a->t == b->t) return 0;
        return a->t == V_NULL ? -1 : 1;
    }
    if (a->t == V_INT && b->t == V_INT) return (a->i > b->i) - (a->i < b->i);
    if (a->t == V_BOOL && b->t == V_BOOL) return (a->b > b->b) - (a->b < b->b);
    if (a->t == V_STR && b->t == V_STR) return strcmp(a->s, b->s);
    /* mixed types: order by type tag for a deterministic total order */
    return (int)a->t - (int)b->t;
}

void gdb_val_format(const value_t *v, char *out, size_t cap) {
    switch (v->t) {
    case V_NULL: snprintf(out, cap, "null"); break;
    case V_INT: snprintf(out, cap, "%lld", v->i); break;
    case V_BOOL: snprintf(out, cap, "%s", v->b ? "true" : "false"); break;
    case V_STR: snprintf(out, cap, "%s", v->s); break;
    }
}

/* Text form used by the CLI and tests: strings are printed bare, null as
 * "null", booleans as true/false. Parse form accepts bare words as strings too. */
int gdb_parse_value(const char *s, value_t *out) {
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '\'' || *s == '"') {
        char q = *s++;
        size_t n = strlen(s);
        if (n == 0 || s[n - 1] != q) return -1;
        char buf[GDB_MAX_STR];
        size_t o = 0;
        for (size_t i = 0; i + 1 < n && o + 1 < sizeof buf; i++) {
            if (s[i] == '\\' && i + 2 < n) {
                i++;
                char c = s[i];
                buf[o++] = c == 'n' ? '\n' : c == 't' ? '\t' : c;
            } else buf[o++] = s[i];
        }
        buf[o] = 0;
        *out = gdb_val_str(buf);
        return 0;
    }
    if (strcmp(s, "null") == 0) { *out = gdb_val_null(); return 0; }
    if (strcmp(s, "true") == 0) { *out = gdb_val_bool(1); return 0; }
    if (strcmp(s, "false") == 0) { *out = gdb_val_bool(0); return 0; }
    char *end = NULL;
    errno = 0;
    long long i = strtoll(s, &end, 10);
    if (errno == 0 && end && *end == 0 && end != s) { *out = gdb_val_int(i); return 0; }
    if (strlen(s) >= GDB_MAX_STR) return -1;
    *out = gdb_val_str(s);
    return 0;
}

/* WAL / snapshot value token: s:<enc> | i:<num> | b:0/1 | n: */
int value_token(const value_t *v, char *out, size_t cap) {
    char enc[GDB_MAX_STR * 3 + 4];
    switch (v->t) {
    case V_NULL: snprintf(out, cap, "n:"); break;
    case V_INT: snprintf(out, cap, "i:%lld", v->i); break;
    case V_BOOL: snprintf(out, cap, "b:%d", v->b ? 1 : 0); break;
    case V_STR:
        gdb_enc(v->s, enc, sizeof enc);
        snprintf(out, cap, "s:%s", enc);
        break;
    }
    return 0;
}

int token_value(const char *tok, value_t *out) {
    if (tok[0] == 'n' && tok[1] == ':') { *out = gdb_val_null(); return 0; }
    if (tok[0] == 'i' && tok[1] == ':') {
        char *end = NULL;
        long long i = strtoll(tok + 2, &end, 10);
        if (!end || *end) return -1;
        *out = gdb_val_int(i);
        return 0;
    }
    if (tok[0] == 'b' && tok[1] == ':') { *out = gdb_val_bool(tok[2] == '1'); return 0; }
    if (tok[0] == 's' && tok[1] == ':') {
        char buf[GDB_MAX_STR];
        if (gdb_dec(tok + 2, buf, sizeof buf) != 0) return -1;
        *out = gdb_val_str(buf);
        return 0;
    }
    return -1;
}

int prop_get(const prop_t *props, int n, const char *key, value_t *out) {
    for (int i = 0; i < n; i++) {
        if (strcmp(props[i].key, key) == 0) { *out = props[i].val; return 0; }
    }
    *out = gdb_val_null();
    return -1;
}

/* Sets or removes a property. *removed is set when val is null and key existed. */
void prop_set(prop_t **props, int *n, int *cap, const char *key, const value_t *val, int *removed) {
    if (removed) *removed = 0;
    for (int i = 0; i < *n; i++) {
        if (strcmp((*props)[i].key, key) == 0) {
            if (val->t == V_NULL) {
                memmove(&(*props)[i], &(*props)[i + 1], (size_t)(*n - i - 1) * sizeof(prop_t));
                (*n)--;
                if (removed) *removed = 1;
            } else (*props)[i].val = *val;
            return;
        }
    }
    if (val->t == V_NULL) return;
    if (*n == *cap) {
        int nc = *cap ? *cap * 2 : 4;
        prop_t *np = realloc(*props, (size_t)nc * sizeof(prop_t));
        if (!np) return;
        *props = np;
        *cap = nc;
    }
    prop_t *p = &(*props)[(*n)++];
    memset(p, 0, sizeof *p);
    snprintf(p->key, sizeof p->key, "%s", key);
    p->val = *val;
}

int prop_remove(prop_t *props, int n, const char *key) {
    for (int i = 0; i < n; i++) {
        if (strcmp(props[i].key, key) == 0) return i;
    }
    return -1;
}

/* ---------------- index map (chained hash: string -> id list) ---------------- */

typedef struct idx_ent {
    char *key;
    long long *ids;
    int n, cap;
    struct idx_ent *next;
} idx_ent_t;

struct idx_map {
    idx_ent_t **buckets;
    int nbuckets;
    long entries;
};

static unsigned long str_hash(const char *s) {
    unsigned long h = 1469598103934665603UL;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= *p;
        h *= 1099511628211UL;
    }
    return h;
}

idx_map_t *gdb_idx_new(void) {
    idx_map_t *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->nbuckets = 64;
    m->buckets = calloc((size_t)m->nbuckets, sizeof(idx_ent_t *));
    if (!m->buckets) { free(m); return NULL; }
    return m;
}

void gdb_idx_free(idx_map_t *m) {
    if (!m) return;
    for (int i = 0; i < m->nbuckets; i++) {
        idx_ent_t *e = m->buckets[i];
        while (e) {
            idx_ent_t *nx = e->next;
            free(e->key);
            free(e->ids);
            free(e);
            e = nx;
        }
    }
    free(m->buckets);
    free(m);
}

static idx_ent_t *idx_find(const idx_map_t *m, const char *key) {
    unsigned long h = str_hash(key) % (unsigned long)m->nbuckets;
    for (idx_ent_t *e = m->buckets[h]; e; e = e->next)
        if (strcmp(e->key, key) == 0) return e;
    return NULL;
}

static void idx_rehash(idx_map_t *m) {
    int nnb = m->nbuckets * 2;
    idx_ent_t **nb = calloc((size_t)nnb, sizeof(idx_ent_t *));
    if (!nb) return;
    for (int i = 0; i < m->nbuckets; i++) {
        idx_ent_t *e = m->buckets[i];
        while (e) {
            idx_ent_t *nx = e->next;
            unsigned long h = str_hash(e->key) % (unsigned long)nnb;
            e->next = nb[h];
            nb[h] = e;
            e = nx;
        }
    }
    free(m->buckets);
    m->buckets = nb;
    m->nbuckets = nnb;
}

int gdb_idx_add(idx_map_t *m, const char *key, long long id) {
    if (!m) return -1;
    idx_ent_t *e = idx_find(m, key);
    if (!e) {
        if (m->entries >= m->nbuckets * 2) idx_rehash(m);
        unsigned long h = str_hash(key) % (unsigned long)m->nbuckets;
        e = calloc(1, sizeof *e);
        if (!e) return -1;
        e->key = strdup(key);
        if (!e->key) { free(e); return -1; }
        e->next = m->buckets[h];
        m->buckets[h] = e;
        m->entries++;
    }
    for (int i = 0; i < e->n; i++)
        if (e->ids[i] == id) return 0;
    if (e->n == e->cap) {
        int nc = e->cap ? e->cap * 2 : 4;
        long long *ni = realloc(e->ids, (size_t)nc * sizeof(long long));
        if (!ni) return -1;
        e->ids = ni;
        e->cap = nc;
    }
    e->ids[e->n++] = id;
    return 0;
}

int gdb_idx_remove(idx_map_t *m, const char *key, long long id) {
    if (!m) return -1;
    idx_ent_t *e = idx_find(m, key);
    if (!e) return -1;
    for (int i = 0; i < e->n; i++) {
        if (e->ids[i] == id) {
            memmove(&e->ids[i], &e->ids[i + 1], (size_t)(e->n - i - 1) * sizeof(long long));
            e->n--;
            return 0;
        }
    }
    return -1;
}

const long long *gdb_idx_get(const idx_map_t *m, const char *key, int *count) {
    idx_ent_t *e = m ? idx_find(m, key) : NULL;
    if (!e) { if (count) *count = 0; return NULL; }
    if (count) *count = e->n;
    return e->ids;
}

long gdb_idx_entries(const idx_map_t *m) { return m ? m->entries : 0; }
