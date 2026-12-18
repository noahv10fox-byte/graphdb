#define _GNU_SOURCE
#include "../src/gdb_internal.h"

#include <unistd.h>

static int checks = 0, fails = 0;

#define CHECK(cond, name) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", name, __LINE__); } \
} while (0)

static void expect_out(db_t *db, const char *q, const char *needle, const char *name) {
    checks++;
    char *out = NULL;
    if (gdb_run(db, q, &out) != 0) {
        fails++;
        printf("FAIL: %s: query error: %s\n", name, gdb_last_error(db));
        free(out);
        return;
    }
    if (!out || !strstr(out, needle)) {
        fails++;
        printf("FAIL: %s: expected '%s' in output, got:\n%s\n", name, needle, out ? out : "(null)");
    }
    free(out);
}

static void expect_err(db_t *db, const char *q, const char *needle, const char *name) {
    checks++;
    char *out = NULL;
    if (gdb_run(db, q, &out) == 0) {
        fails++;
        printf("FAIL: %s: expected error '%s' but query succeeded:\n%s\n", name, needle, out ? out : "");
        free(out);
        return;
    }
    if (!strstr(gdb_last_error(db), needle)) {
        fails++;
        printf("FAIL: %s: expected error containing '%s', got '%s'\n", name, needle, gdb_last_error(db));
    }
    free(out);
}

static void test_values(void) {
    value_t a = gdb_val_int(5), b = gdb_val_int(7), c = gdb_val_str("abc"), d = gdb_val_str("abd");
    CHECK(gdb_val_cmp(&a, &b) < 0, "int compare");
    CHECK(gdb_val_cmp(&b, &a) > 0, "int compare reverse");
    CHECK(gdb_val_cmp(&a, &a) == 0, "int equal");
    CHECK(gdb_val_cmp(&c, &d) < 0, "string compare");
    value_t nul = gdb_val_null();
    CHECK(gdb_val_cmp(&nul, &a) < 0, "null is smallest");
    CHECK(val_equal(&a, &a) && !val_equal(&a, &b), "val_equal ints");
    CHECK(val_equal(&c, &c) && !val_equal(&c, &d), "val_equal strings");
    value_t t = gdb_val_bool(1), f = gdb_val_bool(0);
    CHECK(!val_equal(&t, &f), "bools differ");
    CHECK(!val_equal(&a, &c), "int != string");
    char buf[64];
    gdb_val_format(&a, buf, sizeof buf);
    CHECK(strcmp(buf, "5") == 0, "format int");
    gdb_val_format(&t, buf, sizeof buf);
    CHECK(strcmp(buf, "true") == 0, "format bool");
    gdb_val_format(&nul, buf, sizeof buf);
    CHECK(strcmp(buf, "null") == 0, "format null");

    value_t p;
    CHECK(gdb_parse_value("42", &p) == 0 && p.t == V_INT && p.i == 42, "parse int");
    CHECK(gdb_parse_value("-7", &p) == 0 && p.i == -7, "parse negative int");
    CHECK(gdb_parse_value("'hello'", &p) == 0 && p.t == V_STR && strcmp(p.s, "hello") == 0, "parse string");
    CHECK(gdb_parse_value("\"a b\"", &p) == 0 && strcmp(p.s, "a b") == 0, "parse double quoted string");
    CHECK(gdb_parse_value("true", &p) == 0 && p.t == V_BOOL && p.b == 1, "parse true");
    CHECK(gdb_parse_value("false", &p) == 0 && p.b == 0, "parse false");
    CHECK(gdb_parse_value("null", &p) == 0 && p.t == V_NULL, "parse null");
    CHECK(gdb_parse_value("bareword", &p) == 0 && strcmp(p.s, "bareword") == 0, "parse bare string");
    CHECK(gdb_parse_value("'unterminated", &p) != 0, "reject unterminated");
    CHECK(gdb_parse_value("'a\\nb'", &p) == 0 && strcmp(p.s, "a\nb") == 0, "parse escape");
}

static void test_encoding(void) {
    char enc[512], dec[256];
    const char *samples[] = {"Alice", "hello world", "a=b|c;d%e", "line\nbreak\ttab", "", "ñandú/日本", "100%"};
    for (size_t i = 0; i < sizeof samples / sizeof samples[0]; i++) {
        gdb_enc(samples[i], enc, sizeof enc);
        CHECK(gdb_dec(enc, dec, sizeof dec) == 0, "enc/dec ok");
        CHECK(strcmp(dec, samples[i]) == 0, "enc/dec roundtrip");
        CHECK(strchr(enc, ' ') == NULL, "encoding has no spaces");
    }
    CHECK(gdb_dec("%41", dec, sizeof dec) == 0 && strcmp(dec, "A") == 0, "dec hex");
    CHECK(gdb_dec("%4", dec, sizeof dec) != 0, "dec invalid short");
    CHECK(gdb_dec("%ZZ", dec, sizeof dec) != 0, "dec invalid hex");
    CHECK(gdb_dec("abc%", dec, sizeof dec) != 0, "dec trailing percent");

    /* value tokens roundtrip */
    value_t vals[5] = {gdb_val_null(), gdb_val_int(123), gdb_val_int(-9), gdb_val_bool(1), gdb_val_str("a b:c%d")};
    for (int i = 0; i < 5; i++) {
        char tok[512];
        value_t back;
        value_token(&vals[i], tok, sizeof tok);
        CHECK(strchr(tok, ' ') == NULL, "value token has no space");
        CHECK(token_value(tok, &back) == 0, "token parses");
        CHECK(val_equal(&vals[i], &back), "token roundtrip");
    }
    value_t bad;
    CHECK(token_value("x:1", &bad) != 0, "token bad type");
    CHECK(token_value("i:abc", &bad) != 0, "token bad int");

    CHECK(gdb_crc32("123456789", 9) == 0xCBF43926u, "crc32 known vector");
    CHECK(gdb_crc32("", 0) == 0, "crc32 empty");
    const char *a = "abcdef", *b = "abcdeg";
    CHECK(gdb_crc32(a, 6) != gdb_crc32(b, 6), "crc32 detects change");
    char hex[9];
    gdb_hex32(0xCBF43926u, hex);
    CHECK(strcmp(hex, "cbf43926") == 0, "hex32 format");
    uint32_t hv;
    CHECK(gdb_hex_parse(hex, &hv) == 0 && hv == 0xCBF43926u, "hex parse");
    CHECK(gdb_hex_parse("xyz", &hv) != 0, "hex parse rejects short");
    CHECK(gdb_hex_parse("zzzzzzzz", &hv) != 0, "hex parse rejects non-hex");
}

static void test_index_map(void) {
    idx_map_t *m = gdb_idx_new();
    CHECK(m != NULL, "idx new");
    CHECK(gdb_idx_entries(m) == 0, "idx empty");
    CHECK(gdb_idx_add(m, "a", 1) == 0 && gdb_idx_add(m, "a", 2) == 0, "idx add");
    CHECK(gdb_idx_add(m, "a", 1) == 0, "idx add duplicate id is no-op");
    int n = 0;
    const long long *ids = gdb_idx_get(m, "a", &n);
    CHECK(n == 2 && ids[0] == 1 && ids[1] == 2, "idx get");
    CHECK(gdb_idx_entries(m) == 1, "idx entries 1");
    CHECK(gdb_idx_get(m, "missing", &n) == NULL && n == 0, "idx missing");
    CHECK(gdb_idx_remove(m, "a", 1) == 0, "idx remove");
    ids = gdb_idx_get(m, "a", &n);
    CHECK(n == 1 && ids[0] == 2, "idx after remove");
    CHECK(gdb_idx_remove(m, "a", 99) != 0, "idx remove missing id");
    CHECK(gdb_idx_remove(m, "nope", 1) != 0, "idx remove missing key");
    /* force rehash with many keys */
    char key[32];
    for (int i = 0; i < 300; i++) {
        snprintf(key, sizeof key, "key-%d", i);
        gdb_idx_add(m, key, i);
    }
    CHECK(gdb_idx_entries(m) >= 300, "idx rehash keeps entries");
    int ok = 1;
    for (int i = 0; i < 300; i++) {
        snprintf(key, sizeof key, "key-%d", i);
        ids = gdb_idx_get(m, key, &n);
        if (!ids || n != 1 || ids[0] != i) ok = 0;
    }
    CHECK(ok, "idx lookups after rehash");
    gdb_idx_free(m);
}

static void test_lexer_parser(void) {
    lexer_t lx;
    CHECK(gdb_lex("MATCH (n:Person {name: 'A'}) RETURN n", &lx) == 0, "lex valid");
    CHECK(lx.n > 10 && lx.toks[lx.n - 1].kind == T_EOF, "lex token count and EOF");
    gdb_lex_free(&lx);
    CHECK(gdb_lex("'unterminated", &lx) != 0, "lex unterminated string");
    CHECK(strstr(lx.err, "unterminated") != NULL, "lex unterminated message");
    gdb_lex_free(&lx);
    CHECK(gdb_lex("MATCH @", &lx) != 0, "lex unexpected char");
    gdb_lex_free(&lx);
    CHECK(gdb_lex("// comment\nMATCH (n) RETURN n -- trailing", &lx) == 0, "lex comments");
    gdb_lex_free(&lx);
    CHECK(gdb_lex("MATCH (a)-[:T]->(b) RETURN a <> b", &lx) == 0, "lex arrows and <>");
    gdb_lex_free(&lx);
    CHECK(gdb_lex("WHERE a != 3", &lx) == 0, "lex !=");
    gdb_lex_free(&lx);
    CHECK(gdb_lex("x <= 3 AND y >= -2", &lx) == 0, "lex <= >= negative");
    gdb_lex_free(&lx);

    /* parse errors through a scratch db */
    char dir[] = "/tmp/gdb-parse-XXXXXX";
    if (!mkdtemp(dir)) return;
    db_t *db = NULL;
    CHECK(gdb_open(&db, dir) == 0, "open scratch db");
    expect_err(db, "SELECT * FROM x", "expected CREATE", "parse unknown statement");
    expect_err(db, "MATCH (n RETURN n", "expected", "parse missing paren");
    expect_err(db, "MATCH (n)", "MATCH needs RETURN", "match without return");
    expect_err(db, "MATCH (n) RETURN foo(n)", "unknown function", "unknown function");
    expect_err(db, "MATCH (n) RETURN n WHERE n.a = 1", "unexpected", "WHERE after RETURN rejected");
    expect_err(db, "MATCH (n) LIMIT -1", "expected", "negative limit rejected");
    expect_err(db, "CREATE (n {name: 'x'", "expected", "missing brace");
    expect_err(db, "MATCH (n) SET n.x = ", "expected an expression", "incomplete SET");
    expect_err(db, "MATCH (n) DELETE", "expected variable", "incomplete DELETE");
    expect_err(db, "MATCH (n:Person {name}) RETURN n", "expected ':'", "props need colon");
    expect_err(db, "MATCH (n) RETURN n.name ORDER n.name", "expected BY", "ORDER without BY");
    expect_err(db, "COMMIT", "no transaction", "commit outside txn");
    expect_err(db, "ROLLBACK", "no transaction", "rollback outside txn");
    expect_err(db, "BEGIN; BEGIN", "already active", "nested BEGIN");
    gdb_close(db);
    char cmd[256];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) { /* ignore */ }
}

static void test_storage_and_persistence(void) {
    char dir[] = "/tmp/gdb-store-XXXXXX";
    if (!mkdtemp(dir)) return;
    db_t *db = NULL;
    CHECK(gdb_open(&db, dir) == 0, "open fresh db");
    CHECK(gdb_node_count(db) == 0 && gdb_edge_count(db) == 0, "fresh db empty");
    expect_out(db, "CREATE (a:Person {name: 'Alice', age: 30})", "OK: create nodes=1", "create Alice");
    expect_out(db, "CREATE (b:Person {name: 'Bob', age: 25, active: true})", "OK: create nodes=1", "create Bob");
    expect_out(db, "CREATE (c:Person {name: 'Cara', age: 30})", "OK: create nodes=1", "create Cara");
    expect_out(db, "CREATE (d:Company {name: 'Acme'})", "OK: create nodes=1", "create company");
    CHECK(gdb_node_count(db) == 4, "four nodes");
    CHECK(db->next_node_id == 5, "next node id");

    /* index lookups */
    long cnt = 0;
    long *ids = gdb_label_ids(db, "Person", &cnt);
    CHECK(cnt == 3 && ids != NULL, "label index Person count");
    free(ids);
    ids = gdb_label_ids(db, "Company", &cnt);
    CHECK(cnt == 1, "label index Company count");
    free(ids);
    ids = gdb_label_ids(db, "Missing", &cnt);
    CHECK(cnt == 0 && ids == NULL, "label index missing");
    free(ids);
    value_t v30 = gdb_val_int(30);
    ids = gdb_prop_ids(db, "age", &v30, &cnt);
    CHECK(cnt == 2, "prop index age=30 count");
    free(ids);
    value_t vstr = gdb_val_str("Alice");
    ids = gdb_prop_ids(db, "name", &vstr, &cnt);
    CHECK(cnt == 1, "prop index name=Alice");
    free(ids);
    ids = gdb_ids_for_key(db, "age", &cnt);
    CHECK(cnt == 3, "key index age has three nodes");
    free(ids);
    ids = gdb_ids_for_key(db, "missing_prop", &cnt);
    CHECK(cnt == 0, "key index missing prop");
    free(ids);

    /* edges */
    expect_out(db, "MATCH (a:Person {name: 'Alice'}), (b:Person {name: 'Bob'}) CREATE (a)-[r:KNOWS {since: 2019}]->(b)",
               "edges=1", "create KNOWS edge");
    expect_out(db, "MATCH (a:Person {name: 'Bob'}), (d:Company {name: 'Acme'}) CREATE (a)-[:WORKS_AT {role: 'dev'}]->(d)",
               "edges=1", "create WORKS_AT edge");
    expect_out(db, "MATCH (c:Person {name: 'Cara'}), (a:Person {name: 'Alice'}) CREATE (c)-[:KNOWS {since: 2021}]->(a)",
               "edges=1", "create second KNOWS edge");
    CHECK(gdb_edge_count(db) == 3, "three edges");
    expect_err(db, "CREATE (a)-[:T]-(b)", "must have a direction", "CREATE edge needs direction");

    /* close and reopen: WAL replay */
    gdb_close(db);
    db = NULL;
    CHECK(gdb_open(&db, dir) == 0, "reopen db");
    CHECK(gdb_node_count(db) == 4 && gdb_edge_count(db) == 3, "state restored from WAL");
    CHECK(db->next_node_id == 5 && db->next_edge_id == 4, "id counters restored");
    value_t vb = gdb_val_bool(1);
    ids = gdb_prop_ids(db, "active", &vb, &cnt);
    CHECK(cnt == 1, "bool prop index restored");
    free(ids);
    expect_out(db, "MATCH (a:Person)-[:KNOWS]->(b:Person) RETURN a.name, b.name ORDER BY a.name",
               "Alice|Bob", "edge traversal after reopen");
    expect_out(db, "MATCH (n:Company {name: 'Acme'}) RETURN n.name", "Acme", "index lookup after reopen");

    /* MATCH SET updates indexes */
    expect_out(db, "MATCH (b:Person {name: 'Bob'}) SET b.age = 26, b.city = 'Valencia'", "set=2", "SET two props");
    ids = gdb_prop_ids(db, "age", &v30, &cnt);
    CHECK(cnt == 2, "old age index unchanged for Alice and Cara");
    free(ids);
    value_t v26 = gdb_val_int(26);
    ids = gdb_prop_ids(db, "age", &v26, &cnt);
    CHECK(cnt == 1, "new age index entry for Bob");
    free(ids);
    value_t vval = gdb_val_str("Valencia");
    ids = gdb_prop_ids(db, "city", &vval, &cnt);
    CHECK(cnt == 1, "new property index for city");
    free(ids);
    expect_out(db, "MATCH (n:Person) WHERE n.city = 'Valencia' RETURN n.name", "Bob", "query new prop");
    expect_out(db, "MATCH (n:Person) WHERE n.city IS NULL RETURN count(*)", "2\n", "IS NULL counts people without city");
    expect_out(db, "MATCH (b:Person {name: 'Bob'}) SET b.age = null", "set=1", "SET null removes property");
    expect_out(db, "MATCH (n:Person) WHERE n.age IS NULL RETURN count(*)", "1\n", "null property removed by SET null");
    /* put the age back for later assertions */
    expect_out(db, "MATCH (b:Person {name: 'Bob'}) SET b.age = 26", "set=1", "restore Bob age");

    /* compact to snapshot, truncate WAL, reopen */
    CHECK(gdb_compact(db) == 0, "compact ok");
    CHECK(db->wal_bytes == 0, "wal bytes reset after compact");
    gdb_close(db);
    db = NULL;
    CHECK(gdb_open(&db, dir) == 0, "reopen after compact");
    CHECK(gdb_node_count(db) == 4 && gdb_edge_count(db) == 3, "state restored from snapshot");
    expect_out(db, "MATCH (a:Person)-[r:WORKS_AT]->(c:Company) RETURN a.name, r.role, c.name",
               "Bob|dev|Acme", "edge props survive snapshot");
    expect_out(db, "MATCH (n:Person) RETURN count(*)", "3", "count after snapshot");

    /* check reports healthy store */
    char msg[512];
    CHECK(gdb_check(dir, msg, sizeof msg) == 0, "check healthy");
    CHECK(strstr(msg, "ok:") != NULL, "check message ok");

    /* corrupt WAL tail is ignored and truncated on open */
    gdb_close(db);
    db = NULL;
    {
        char path[1200];
        snprintf(path, sizeof path, "%s/wal.log", dir);
        FILE *f = fopen(path, "ab");
        fputs("W deadbeef N 99 Person 0\n", f);
        fclose(f);
    }
    CHECK(gdb_check(dir, msg, sizeof msg) != 0, "check detects corrupt WAL record");
    CHECK(strstr(msg, "corrupt or torn") != NULL, "check message mentions torn record");
    CHECK(gdb_open(&db, dir) == 0, "open tolerates torn WAL tail");
    CHECK(gdb_node_count(db) == 4, "torn record not applied");
    gdb_close(db);
    db = NULL;
    CHECK(gdb_check(dir, msg, sizeof msg) == 0, "torn WAL tail truncated on open");

    /* snapshot corruption is fatal */
    CHECK(gdb_open(&db, dir) == 0, "open before corrupting snapshot");
    expect_out(db, "CREATE (z:Tmp {v: 1})", "OK", "write before corrupting snapshot");
    CHECK(gdb_compact(db) == 0, "compact before corrupting snapshot");
    gdb_close(db);
    db = NULL;
    {
        char path[1200];
        snprintf(path, sizeof path, "%s/data.gdb", dir);
        size_t len = 0;
        char *b = gdb_slurp(path, &len);
        CHECK(b != NULL, "read snapshot for corruption");
        if (b) {
            b[len / 2] ^= 0x01;
            CHECK(gdb_write_atomic(path, b, len) == 0, "write flipped snapshot");
            free(b);
        }
    }
    CHECK(gdb_open(&db, dir) != 0, "open rejects corrupt snapshot");
    CHECK(gdb_check(dir, msg, sizeof msg) != 0 && strstr(msg, "checksum mismatch") != NULL, "check detects corrupt snapshot");
    /* truncated snapshot */
    {
        char path[1200];
        snprintf(path, sizeof path, "%s/data.gdb", dir);
        FILE *f = fopen(path, "wb");
        fputs("GDB1\nN 1 Person 0\n", f);
        fclose(f);
    }
    CHECK(gdb_check(dir, msg, sizeof msg) != 0 && strstr(msg, "truncated") != NULL, "check detects truncated snapshot");
    CHECK(gdb_open(&db, dir) != 0, "open rejects truncated snapshot");

    char cmd[256];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) { /* ignore */ }
}

static void test_transactions(void) {
    char dir[] = "/tmp/gdb-txn-XXXXXX";
    if (!mkdtemp(dir)) return;
    db_t *db = NULL;
    CHECK(gdb_open(&db, dir) == 0, "open txn db");
    expect_out(db, "CREATE (a:Person {name: 'Alice'})", "OK", "seed node");
    /* rollback restores state, index and id counter */
    expect_out(db, "BEGIN", "OK: begin", "begin");
    expect_out(db, "CREATE (b:Person {name: 'Bob'})", "OK", "create in txn");
    CHECK(gdb_node_count(db) == 2, "node visible inside txn");
    long cnt = 0;
    long *ids = gdb_label_ids(db, "Person", &cnt);
    CHECK(cnt == 2, "index updated inside txn");
    free(ids);
    expect_out(db, "ROLLBACK", "OK: rollback", "rollback");
    CHECK(gdb_node_count(db) == 1 && db->next_node_id == 2, "rollback restores nodes and id counter");
    ids = gdb_label_ids(db, "Person", &cnt);
    CHECK(cnt == 1, "rollback restores index");
    free(ids);
    /* commit persists */
    expect_out(db, "BEGIN", "OK: begin", "begin 2");
    expect_out(db, "CREATE (c:Person {name: 'Cara', age: 20})", "OK", "create Cara");
    expect_out(db, "MATCH (n:Person {name: 'Cara'}) SET n.age = 21, n.city = 'X'", "set=2", "set inside txn");
    expect_out(db, "COMMIT", "OK: commit", "commit");
    CHECK(db->in_txn == 0, "not in txn after commit");
    gdb_close(db);
    db = NULL;
    CHECK(gdb_open(&db, dir) == 0, "reopen after commit");
    CHECK(gdb_node_count(db) == 2, "committed node persisted");
    expect_out(db, "MATCH (n:Person {name: 'Cara'}) RETURN n.age, n.city", "21|X", "committed props persisted");
    /* multi-statement txn in one call */
    expect_out(db, "BEGIN; CREATE (d:Person {name: 'Dan'}); CREATE (e:Person {name: 'Eve'}); COMMIT;",
               "OK: commit", "multi-statement transaction");
    expect_out(db, "MATCH (n:Person) RETURN count(*)", "4", "four people after multi txn");
    /* error inside explicit txn rolls the whole transaction back */
    expect_err(db, "BEGIN; CREATE (f:Person {name: 'Fay'}); MATCH (x:Person) SET x.age = ghost.v;", "rolled back",
               "error aborts explicit txn");
    expect_out(db, "MATCH (n:Person {name: 'Fay'}) RETURN count(*)", "0", "aborted txn left no node");
    /* rollback of SET restores previous property and indexes */
    expect_out(db, "BEGIN; MATCH (n:Person {name: 'Cara'}) SET n.city = 'Y'; ROLLBACK;", "OK: rollback", "rollback SET");
    expect_out(db, "MATCH (n:Person {name: 'Cara'}) RETURN n.city", "X\n", "old value restored after rollback");
    value_t vy = gdb_val_str("Y");
    long n = 0;
    long *pid = gdb_prop_ids(db, "city", &vy, &n);
    CHECK(n == 0 && pid == NULL, "index entry for rolled back value gone");
    free(pid);
    gdb_close(db);
    char cmd[256];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) { /* ignore */ }
}

static void test_queries(void) {
    char dir[] = "/tmp/gdb-q-XXXXXX";
    if (!mkdtemp(dir)) return;
    db_t *db = NULL;
    CHECK(gdb_open(&db, dir) == 0, "open query db");
    expect_out(db, "CREATE (a:Person {name: 'Alice', age: 30}), (b:Person {name: 'Bob', age: 25}), (c:Person {name: 'Cara', age: 35})",
               "nodes=3", "create three nodes in one pattern list");
    expect_out(db, "CREATE (d:Person {name: 'Dan', age: 25})", "nodes=1", "create Dan");
    expect_out(db, "CREATE (x:Tag {name: 'dev'}), (y:Tag {name: 'ops'})", "nodes=2", "create tags");

    expect_out(db, "MATCH (a:Person)-[:KNOWS]->(b:Person) RETURN count(*)", "0", "no edges yet");

    expect_out(db, "MATCH (a:Person {name: 'Alice'}), (b:Person {name: 'Bob'}) CREATE (a)-[:KNOWS {since: 2018}]->(b)",
               "edges=1", "Alice knows Bob");
    expect_out(db, "MATCH (a:Person {name: 'Bob'}), (b:Person {name: 'Cara'}) CREATE (a)-[:KNOWS {since: 2020}]->(b)",
               "edges=1", "Bob knows Cara");
    expect_out(db, "MATCH (a:Person {name: 'Cara'}), (b:Person {name: 'Alice'}) CREATE (a)-[:KNOWS {since: 2021}]->(b)",
               "edges=1", "Cara knows Alice");
    expect_out(db, "MATCH (a:Person {name: 'Dan'}), (t:Tag {name: 'dev'}) CREATE (a)-[:HAS_TAG]->(t)",
               "edges=1", "Dan has tag dev");

    /* basic traversal and WHERE */
    expect_out(db, "MATCH (a:Person)-[:KNOWS]->(b:Person) RETURN a.name, b.name ORDER BY a.name",
               "Alice|Bob", "traversal ordered");
    expect_out(db, "MATCH (a:Person)-[:KNOWS]->(b:Person) RETURN count(*)", "3\n", "three KNOWS edges");
    expect_out(db, "MATCH (a:Person)-[:KNOWS]->(b:Person) WHERE b.age < 30 RETURN a.name, b.name ORDER BY a.name",
               "Alice|Bob", "WHERE on target");
    expect_out(db, "MATCH (a:Person)-[:KNOWS]->(b:Person) WHERE a.age > 28 AND b.age > 28 RETURN a.name, b.name ORDER BY a.name",
               "Cara|Alice", "AND in WHERE");
    expect_out(db, "MATCH (n:Person) WHERE n.name = 'Alice' OR n.name = 'Bob' RETURN n.name ORDER BY n.name",
               "Alice\nBob", "OR in WHERE");
    expect_out(db, "MATCH (n:Person) WHERE n.age = 25 RETURN n.name ORDER BY n.name", "Bob\nDan", "indexed equality");
    expect_out(db, "MATCH (n:Person) WHERE n.age > 25 RETURN count(*)", "2\n", "greater than count");
    expect_out(db, "MATCH (n:Person) WHERE n.age <= 25 RETURN count(*)", "2\n", "less equal count");
    expect_out(db, "MATCH (n:Person) WHERE n.name <> 'Alice' RETURN count(*)", "3\n", "not equal count");
    expect_out(db, "MATCH (n:Person) WHERE n.name != 'Alice' RETURN count(*)", "3\n", "bang not equal count");
    expect_out(db, "MATCH (n:Person) WHERE n.name CONTAINS 'ar' RETURN n.name", "Cara", "CONTAINS");
    expect_out(db, "MATCH (n:Person) WHERE n.name STARTS WITH 'D' RETURN n.name", "Dan", "STARTS WITH");
    expect_out(db, "MATCH (n:Person) WHERE n.name ENDS WITH 'b' RETURN n.name", "Bob", "ENDS WITH");
    expect_out(db, "MATCH (n:Person) WHERE NOT (n.age = 25 OR n.age = 30) RETURN n.name", "Cara", "NOT + parens");
    expect_out(db, "MATCH (n:Person) WHERE n.missing IS NULL RETURN count(*)", "4\n", "IS NULL on missing prop");
    expect_out(db, "MATCH (n:Person) WHERE n.name IS NOT NULL RETURN count(*)", "4\n", "IS NOT NULL");
    expect_out(db, "MATCH (n:Person) WHERE n.age = 'thirty' RETURN count(*)", "(0 rows)", "type mismatch compares unequal");

    /* patterns: incoming, undirected, chains */
    expect_out(db, "MATCH (a:Person)<-[:KNOWS]-(b:Person) WHERE a.name = 'Alice' RETURN b.name ORDER BY b.name",
               "Cara", "incoming relationship");
    expect_out(db, "MATCH (a:Person {name: 'Bob'})-[:KNOWS]-(b:Person) RETURN b.name ORDER BY b.name",
               "Alice\nCara", "undirected relationship");
    expect_out(db, "MATCH (a:Person)-[:KNOWS]->(b:Person)-[:KNOWS]->(c:Person) RETURN a.name, b.name, c.name ORDER BY a.name",
               "Cara|Alice|Bob", "two-hop chain");
    expect_out(db, "MATCH (a)-[:KNOWS]->(b)-[:KNOWS]->(c) WHERE a.name = 'Alice' RETURN c.name", "Cara", "Alice reaches Cara in 2 hops");

    /* variables, edge bindings, node id formatting */
    expect_out(db, "MATCH (a:Person {name: 'Alice'})-[r:KNOWS]->(b) RETURN a, r, b.name",
               "node#1|edge#1|Bob", "RETURN node and edge values");
    expect_out(db, "MATCH (a:Person {name: 'Dan'}) RETURN a", "node#4", "node value format");

    /* ORDER BY, LIMIT, SKIP, DISTINCT, aliases */
    expect_out(db, "MATCH (n:Person) RETURN n.name AS name ORDER BY name DESC LIMIT 2", "name\nDan\nCara", "alias + desc + limit");
    expect_out(db, "MATCH (n:Person) RETURN n.name ORDER BY n.age ASC, n.name DESC",
               "Dan\nBob\nAlice\nCara", "two order keys");
    expect_out(db, "MATCH (n:Person) RETURN n.name ORDER BY n.name SKIP 2 LIMIT 1", "Cara", "skip and limit");
    expect_out(db, "MATCH (n:Person) RETURN n.age ORDER BY n.age", "25\n25\n30\n35", "duplicate values without distinct");
    expect_out(db, "MATCH (n:Person) RETURN DISTINCT n.age ORDER BY n.age", "25\n30\n35", "DISTINCT values");
    expect_out(db, "MATCH (n:Person) RETURN DISTINCT n.age", "(3 rows)", "DISTINCT row count");

    /* aggregates and grouping */
    expect_out(db, "MATCH (n:Person) RETURN count(*), sum(n.age), min(n.age), max(n.age)", "4|115|25|35", "aggregates");
    expect_out(db, "MATCH (n:Person) RETURN avg(n.age)", "28", "avg truncated to integer");
    expect_out(db, "MATCH (n:Person) RETURN n.age, count(*) AS c ORDER BY n.age", "25|2\n30|1\n35|1", "group by with count");
    expect_out(db, "MATCH (n:Person) RETURN n.age AS a, count(n.name) AS c ORDER BY a DESC", "35|1\n30|1\n25|2", "group by alias desc");
    expect_out(db, "MATCH (n:Person) WHERE n.age = 25 RETURN n.name, count(*)", "Bob|1\nDan|1", "group by name");
    expect_out(db, "MATCH (n:Missing) RETURN count(*)", "(0 rows)", "aggregate on empty input yields no row");
    expect_out(db, "MATCH (n:Person) RETURN count(*) AS total ORDER BY total", "total\n4", "order by aggregate alias");
    expect_err(db, "MATCH (n:Person) RETURN n.name ORDER BY count(*)", "RETURN alias", "order by unaliased aggregate rejected");

    /* no matching label */
    expect_out(db, "MATCH (n:Alien) RETURN n", "n\n(0 rows)", "empty result prints header and zero rows");

    /* SET with null removal, SET flow across rows */
    expect_out(db, "MATCH (n:Person {name: 'Dan'}) SET n.nick = 'D' RETURN n.name, n.nick", "Dan|D", "RETURN after SET");
    expect_out(db, "MATCH (n:Person) WHERE n.nick IS NOT NULL SET n.nick = null", "set=1", "SET null removes prop");
    expect_out(db, "MATCH (n:Person) WHERE n.nick IS NOT NULL RETURN count(*)", "(0 rows)", "prop removed");
    expect_out(db, "MATCH (n:Person) SET n.adult = true RETURN count(*)", "4\n", "SET across all rows");
    expect_out(db, "MATCH (n:Person) WHERE n.adult = true RETURN count(*)", "4", "bulk SET visible");

    /* MERGE */
    expect_out(db, "MERGE (n:Person {name: 'Alice'}) ON MATCH SET n.merged = 1 ON CREATE SET n.merged = 2 RETURN n.merged",
               "1", "MERGE match path");
    expect_out(db, "MERGE (n:Person {name: 'Zoe'}) ON CREATE SET n.merged = 2 RETURN n.merged", "2", "MERGE create path");
    expect_out(db, "MATCH (n:Person) RETURN count(*)", "5", "MERGE created one node");
    expect_out(db, "MERGE (n:Person {name: 'Zoe'}) RETURN n.name", "Zoe", "MERGE returns existing");
    expect_err(db, "MERGE (a)-[:T]->(b)", "single node pattern", "MERGE only supports single node");
    expect_out(db, "MATCH (n:Person {name: 'Zoe'}) SET n.merged = null", "set=1", "cleanup merged prop");

    /* DELETE semantics */
    expect_err(db, "MATCH (n:Person {name: 'Bob'}) DELETE n", "DETACH DELETE", "DELETE refuses node with edges");
    expect_out(db, "MATCH (n:Person {name: 'Bob'}) RETURN count(*)", "1", "failed DELETE rolled back");
    expect_out(db, "MATCH (n:Person {name: 'Bob'}) SET n.tmp = 1", "set=1", "can still write after failed delete");
    expect_out(db, "MATCH (n:Person {name: 'Dan'})-[r:HAS_TAG]->(t) DELETE r", "edges=1", "DELETE relationship");
    expect_out(db, "MATCH (:Person)-[r:HAS_TAG]->(:Tag) RETURN count(*)", "(0 rows)", "relationship gone");
    expect_out(db, "MATCH (n:Person {name: 'Dan'}) DETACH DELETE n", "delete nodes=1", "DETACH DELETE node");
    expect_out(db, "MATCH (n:Person) RETURN count(*)", "4", "four people left");
    expect_out(db, "MATCH (n:Tag {name: 'dev'}) DELETE n", "delete nodes=1", "delete node without edges");

    /* errors */
    expect_err(db, "MATCH (n:Missing) RETURN z.name", "unknown variable", "unknown variable in RETURN");
    expect_err(db, "MATCH (n:Person) WHERE nope.age = 1 RETURN n", "unknown variable", "unknown variable in WHERE");
    expect_err(db, "MATCH (n:Person) SET ghost.x = 1", "unknown variable", "unknown variable in SET");
    expect_err(db, "MATCH (n:Person) DELETE ghost", "unknown variable", "unknown variable in DELETE");
    expect_err(db, "MATCH (n:Person) RETURN n.name ORDER BY ghost", "unknown variable", "unknown variable in ORDER BY");
    expect_err(db, "MATCH (n:Person) WHERE count(*) > 1 RETURN n", "only allowed in RETURN", "aggregate in WHERE rejected");
    expect_out(db, "MATCH (n:Person {name: 1}) RETURN n", "n\n(0 rows)", "literal type mismatch yields no rows");
    gdb_close(db);
    char cmd[256];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd) != 0) { /* ignore */ }
}

int main(void) {
    test_values();
    test_encoding();
    test_index_map();
    test_lexer_parser();
    test_storage_and_persistence();
    test_transactions();
    test_queries();
    printf("graphdb unit tests: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
