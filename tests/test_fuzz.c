#define _GNU_SOURCE
#include "../src/gdb_internal.h"

#include <unistd.h>

/* Deterministic in-process fuzzer for the lexer, parser and the persistence
 * record parser. No external dependency, fixed seed, reproducible output. */

static unsigned long long rng_state = 0x9E3779B97F4A7C15ULL;
static unsigned rnd(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (unsigned)(rng_state >> 16);
}

static const char *seeds[] = {
    "MATCH (n:Person {name: 'Alice'}) RETURN n.name",
    "MATCH (a)-[r:KNOWS*]->(b) WHERE a.age > 30 AND b.name STARTS WITH 'A' RETURN a, b LIMIT 5",
    "CREATE (a:A {x: 1, y: 'two'}), (b:B) ",
    "MATCH (n) WHERE NOT (n.x = 1 OR n.y <> 2) SET n.z = null RETURN DISTINCT n.x AS x ORDER BY x DESC SKIP 1",
    "MERGE (n:Person {name: 'Bob'}) ON CREATE SET n.c = 1 ON MATCH SET n.m = 2 RETURN count(*)",
    "MATCH (a:Person)-[:KNOWS]->(b:Person)-[:KNOWS]->(c) DETACH DELETE a, b",
    "MATCH (n) RETURN n.age, count(*), sum(n.age), avg(n.age), min(n.x), max(n.y)",
    "BEGIN; COMMIT; ROLLBACK;",
    "CREATE (n:Label {k: 'value with \\'quote\\' and %20 escapes'})",
    "MATCH (n) RETURN n.name CONTAINS 'x' OR n.name ENDS WITH 'y'",
};

static const char alphabet[] = "MATCHCRETURN ()[]{},:.;*+-/<>='\"\\%|_abcdefghijklmnopqrstuvwxyz0123456789 \n\t";

static void fuzz_parser_iter(const char *input, int *lex_ok, int *parse_ok) {
    lexer_t lx;
    if (gdb_lex(input, &lx) == 0) {
        (*lex_ok)++;
        arena_t ar;
        memset(&ar, 0, sizeof ar);
        stmt_t st;
        char err[256];
        if (gdb_parse(&lx, &st, &ar, err, sizeof err) == 0) (*parse_ok)++;
        arena_free(&ar);
    }
    gdb_lex_free(&lx);
}

static void fuzz_opline(db_t *db, const char *line, int *applied, int *rejected) {
    if (db_apply_opline(db, line) == 0) (*applied)++;
    else (*rejected)++;
}

int main(int argc, char **argv) {
    int iters = 2000;
    if (argc > 1) iters = atoi(argv[1]);
    if (iters <= 0) iters = 2000;

    int lex_ok = 0, parse_ok = 0, applied = 0, rejected = 0;
    int nseeds = (int)(sizeof seeds / sizeof seeds[0]);

    /* 1. random byte soup through lexer + parser */
    for (int i = 0; i < iters; i++) {
        char buf[512];
        int len = (int)(rnd() % (sizeof buf - 1));
        for (int k = 0; k < len; k++) buf[k] = alphabet[rnd() % (sizeof alphabet - 1)];
        buf[len] = 0;
        fuzz_parser_iter(buf, &lex_ok, &parse_ok);
    }

    /* 2. mutated valid queries */
    for (int i = 0; i < iters; i++) {
        char buf[1024];
        const char *s = seeds[rnd() % (unsigned)nseeds];
        snprintf(buf, sizeof buf, "%s", s);
        int nmut = 1 + (int)(rnd() % 6);
        for (int m = 0; m < nmut; m++) {
            size_t len = strlen(buf);
            int op = (int)(rnd() % 4);
            if (op == 0 && len > 0) {
                buf[rnd() % len] = alphabet[rnd() % (sizeof alphabet - 1)];
            } else if (op == 1 && len + 1 < sizeof buf) {
                size_t pos = rnd() % (len + 1);
                memmove(buf + pos + 1, buf + pos, len - pos + 1);
                buf[pos] = alphabet[rnd() % (sizeof alphabet - 1)];
            } else if (op == 2 && len > 1) {
                size_t pos = rnd() % len;
                memmove(buf + pos, buf + pos + 1, len - pos);
            } else if (len > 0) {
                size_t nlen = rnd() % len;
                buf[nlen] = 0;
            }
        }
        fuzz_parser_iter(buf, &lex_ok, &parse_ok);
    }

    /* 3. random and mutated persistence records */
    char dir[] = "/tmp/gdb-fuzz-XXXXXX";
    if (!mkdtemp(dir)) { printf("cannot create temp dir\n"); return 1; }
    db_t *db = NULL;
    if (gdb_open(&db, dir) != 0) { printf("cannot open scratch db\n"); return 1; }
    /* seed a valid store so property updates and deletes exercise real paths */
    fuzz_opline(db, "N 1 Person 2 name s:Alice age i:30", &applied, &rejected);
    fuzz_opline(db, "N 2 Person 1 name s:Bob", &applied, &rejected);
    fuzz_opline(db, "E 1 1 2 KNOWS 1 since i:2020", &applied, &rejected);
    int base_applied = applied, base_rejected = rejected;
    applied = rejected = 0;
    const char *optok[] = {"N", "E", "DN", "DE", "SP", "RP", "X", "", "N", "SP"};
    for (int i = 0; i < iters * 2; i++) {
        char buf[256];
        if (i % 2 == 0) {
            int len = (int)(rnd() % 80);
            for (int k = 0; k < len; k++) buf[k] = alphabet[rnd() % (sizeof alphabet - 1)];
            buf[len] = 0;
        } else {
            /* structured random record with random fields */
            const char *op = optok[rnd() % (sizeof optok / sizeof optok[0])];
            snprintf(buf, sizeof buf, "%s %u %s %u %s%u %s i:%d", op, rnd() % 8,
                     (rnd() % 2) ? "N" : "E", rnd() % 8, (rnd() % 3 == 0) ? "%" : "k",
                     rnd() % 40, (rnd() % 2) ? "s:v" : "i:1", (int)(rnd() % 100));
        }
        fuzz_opline(db, buf, &applied, &rejected);
    }
    int total_rejected = rejected + base_rejected;
    int total_applied = applied + base_applied;
    gdb_close(db);
    char cmd[256];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) { /* ignore */ }

    /* invariants: malformed input is rejected, never crashes; at least some
     * mutations of valid queries still parse, and random records mostly fail */
    if (lex_ok < iters / 4) { printf("FAIL: too few lexer successes (%d)\n", lex_ok); return 1; }
    if (parse_ok < 50) { printf("FAIL: too few parser successes (%d)\n", parse_ok); return 1; }
    if (parse_ok >= iters * 2) { printf("FAIL: parser accepted everything (%d)\n", parse_ok); return 2; }
    if (rejected < iters / 2) { printf("FAIL: too few rejected records (%d)\n", rejected); return 1; }

    printf("graphdb fuzz passed: %d iters (lex_ok=%d parse_ok=%d records_applied=%d records_rejected=%d)\n",
           iters, lex_ok, parse_ok, total_applied, total_rejected);
    return 0;
}
