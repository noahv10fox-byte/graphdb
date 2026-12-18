#!/usr/bin/env bash
# End-to-end CLI test for graphdb: persistence, transactions, indexes,
# Cypher subset, aggregates, corruption handling and error paths.
set -u
BIN="${1:-./graphdb}"
if [ ! -x "$BIN" ]; then
    echo "usage: $0 ./graphdb" >&2
    exit 2
fi
TMP="$(mktemp -d /tmp/graphdb-it-XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
BIN="$(cd "$(dirname "$BIN")" && pwd)/$(basename "$BIN")"
DB="$TMP/db"
CHECKS=0
FAILS=0
OUT=""
RC=0
# run <args...>: runs the CLI, stores stdout+stderr in OUT and exit code in RC
run() {
    OUT="$("$BIN" "$@" 2>&1)"
    RC=$?
}
check() {
    CHECKS=$((CHECKS + 1))
    if ! eval "$2"; then
        FAILS=$((FAILS + 1))
        echo "FAIL: $1"
        echo "  out: $OUT"
    fi
}
q() { run "$DB" query "$@"; }

# --- version and usage ---
run version
check "version prints 0.2.0" 'echo "$OUT" | grep -q "graphdb 0.2.0"'
run
check "no arguments exits 2" '[ "$RC" -eq 2 ]'
run "$DB" frobnicate
check "unknown command exits 2" '[ "$RC" -eq 2 ]'
q
check "query without statement exits 2" '[ "$RC" -eq 2 ]'

# --- create and persistence ---
q "CREATE (a:Person {name: 'Alice', age: 30})"
check "create Alice" 'echo "$OUT" | grep -q "OK: create nodes=1 edges=0"'
q "CREATE (b:Person {name: 'Bob', age: 25, active: true}), (c:Person {name: 'Cara', age: 35})"
check "create two nodes in one statement" 'echo "$OUT" | grep -q "OK: create nodes=2 edges=0"'
q "CREATE (t:Tag {name: 'dev'})"
check "create tag" '[ "$RC" -eq 0 ]'
run "$DB" dump
check "dump lists nodes" 'echo "$OUT" | grep -q "node 1 Person name=Alice age=30"'
run "$DB" stats
check "stats counts nodes and edges" 'echo "$OUT" | grep -q "nodes=4 edges=0"'
check "stats reports label index keys" 'echo "$OUT" | grep -q "label_index_keys=2"'

# --- edges ---
q "MATCH (a:Person {name: 'Alice'}), (b:Person {name: 'Bob'}) CREATE (a)-[:KNOWS {since: 2018}]->(b)"
check "create KNOWS edge" 'echo "$OUT" | grep -q "create nodes=0 edges=1"'
q "MATCH (a:Person {name: 'Bob'}), (b:Person {name: 'Cara'}) CREATE (a)-[:KNOWS {since: 2020}]->(b)"
check "create second KNOWS edge" '[ "$RC" -eq 0 ]'
q "MATCH (a:Person {name: 'Cara'}), (b:Person {name: 'Alice'}) CREATE (a)-[:KNOWS {since: 2021}]->(b)"
check "create third KNOWS edge" '[ "$RC" -eq 0 ]'
q "MATCH (a:Person {name: 'Bob'}), (t:Tag {name: 'dev'}) CREATE (a)-[:HAS_TAG]->(t)"
check "create HAS_TAG edge" '[ "$RC" -eq 0 ]'
q "MATCH (a:Person)-[r:KNOWS]->(b:Person) RETURN a.name, r.since, b.name ORDER BY a.name"
check "traversal with edge property" 'echo "$OUT" | grep -q "Alice|2018|Bob"'
check "traversal returns all three edges" 'echo "$OUT" | grep -q "(3 rows)"'
q "MATCH (a:Person)<-[:KNOWS]-(b:Person) WHERE a.name = 'Alice' RETURN b.name"
check "incoming relationship" 'echo "$OUT" | grep -q "^Cara$"'
q "MATCH (a:Person)-[:KNOWS]->(b)-[:KNOWS]->(c) WHERE a.name = 'Alice' RETURN c.name"
check "two-hop chain" 'echo "$OUT" | grep -q "^Cara$"'

# --- WHERE, ORDER BY, LIMIT, SKIP ---
q "MATCH (n:Person) WHERE n.age >= 30 AND n.name <> 'Cara' RETURN n.name"
check "WHERE AND with >=" 'echo "$OUT" | grep -q "^Alice$"'
q "MATCH (n:Person) WHERE n.age = 25 OR n.age = 35 RETURN n.name ORDER BY n.name"
check "WHERE OR ordered" 'echo "$OUT" | grep -q "Bob"'
q "MATCH (n:Person) WHERE n.name CONTAINS 'ar' RETURN n.name"
check "CONTAINS" 'echo "$OUT" | grep -q "^Cara$"'
q "MATCH (n:Person) WHERE n.name STARTS WITH 'A' RETURN n.name"
check "STARTS WITH" 'echo "$OUT" | grep -q "^Alice$"'
q "MATCH (n:Person) WHERE n.active IS NULL RETURN count(*)"
check "IS NULL matches missing properties" 'echo "$OUT" | grep -q "^2$"'
q "MATCH (n:Person) WHERE NOT n.active = true RETURN count(*)"
check "NOT with null is not true (three-valued logic)" 'echo "$OUT" | grep -q "(0 rows)"'
q "MATCH (n:Person) RETURN n.name ORDER BY n.age DESC SKIP 0 LIMIT 2"
check "ORDER BY DESC LIMIT" '[ "$(echo "$OUT" | sed -n 2p)" = "Cara" ]'
q "MATCH (n:Person) RETURN n.name ORDER BY n.name SKIP 1 LIMIT 1"
check "SKIP and LIMIT" '[ "$(echo "$OUT" | sed -n 2p)" = "Bob" ] && echo "$OUT" | grep -q "(1 row)"'

# --- aggregates ---
q "MATCH (n:Person) RETURN count(*), sum(n.age), min(n.age), max(n.age)"
check "aggregates" 'echo "$OUT" | grep -q "3|90|25|35"'
q "MATCH (n:Person) RETURN n.age, count(*) AS c ORDER BY n.age"
check "group by" 'echo "$OUT" | grep -q "30|1"'
q "MATCH (n:Person) WHERE n.age = 25 RETURN DISTINCT n.name"
check "DISTINCT" 'echo "$OUT" | grep -q "(1 row)"'

# --- SET / MERGE ---
q "MATCH (n:Person {name: 'Bob'}) SET n.city = 'Valencia', n.age = 26 RETURN n.name, n.city, n.age"
check "SET and RETURN in same statement" 'echo "$OUT" | grep -q "Bob|Valencia|26"'
q "MATCH (n:Person) WHERE n.city = 'Valencia' RETURN n.name"
check "indexed lookup finds updated property" 'echo "$OUT" | grep -q "^Bob$"'
q "MATCH (n:Person {name: 'Bob'}) SET n.city = null"
check "SET null removes property" 'echo "$OUT" | grep -q "set=1"'
q "MATCH (n:Person) WHERE n.city IS NULL RETURN count(*)"
check "removed property no longer matches" 'echo "$OUT" | grep -q "^3$"'
q "MERGE (n:Person {name: 'Alice'}) ON MATCH SET n.seen = 1 RETURN n.name, n.seen"
check "MERGE match path" 'echo "$OUT" | grep -q "Alice|1"'
q "MERGE (n:Person {name: 'Zoe'}) ON CREATE SET n.age = 40 RETURN n.name, n.age"
check "MERGE create path" 'echo "$OUT" | grep -q "Zoe|40"'
q "MATCH (n:Person) RETURN count(*)"
check "MERGE added one node" 'echo "$OUT" | grep -q "^4$"'

# --- DELETE ---
q "MATCH (n:Person {name: 'Bob'}) DELETE n"
check "DELETE node with edges fails" '[ "$RC" -ne 0 ] && echo "$OUT" | grep -q "DETACH DELETE"'
q "MATCH (n:Person {name: 'Bob'}) RETURN n.name"
check "failed DELETE rolled back" 'echo "$OUT" | grep -q "^Bob$"'
q "MATCH (n:Person {name: 'Zoe'}) DELETE n"
check "DELETE node without edges" 'echo "$OUT" | grep -q "delete nodes=1 edges=0"'
q "MATCH (n:Person {name: 'Bob'})-[r:HAS_TAG]->(t) DELETE r"
check "DELETE relationship" 'echo "$OUT" | grep -q "delete nodes=0 edges=1"'
q "MATCH (n:Person {name: 'Bob'}) DETACH DELETE n"
check "DETACH DELETE node removes incident edges" 'echo "$OUT" | grep -q "delete nodes=1 edges=2"'
q "MATCH (n:Person) RETURN count(*)"
check "two people left" 'echo "$OUT" | grep -q "^2$"'

# --- explicit transactions via shell ---
OUT="$(printf 'BEGIN;\nCREATE (x:Temp {v: 1});\nROLLBACK;\n' | "$BIN" "$DB" shell 2>&1)"
RC=$?
check "shell rollback succeeds" 'echo "$OUT" | grep -q "OK: rollback"'
q "MATCH (n:Temp) RETURN count(*)"
check "rolled back node not visible" 'echo "$OUT" | grep -q "(0 rows)"'
OUT="$(printf 'BEGIN;\nCREATE (x:Temp {v: 1});\nCREATE (y:Temp {v: 2});\nCOMMIT;\nMATCH (n:Temp) RETURN n.v ORDER BY n.v;\n' | "$BIN" "$DB" shell 2>&1)"
RC=$?
check "shell commit persists" 'echo "$OUT" | grep -q "OK: commit"'
check "committed nodes queryable" 'echo "$OUT" | grep -q "^1$" && echo "$OUT" | grep -q "^2$"'
OUT="$(printf 'BEGIN;\nCREATE (z:Temp {v: 3});\nMATCH (n:Temp) SET n.v = ghost.x;\n' | "$BIN" "$DB" shell 2>&1)"
RC=$?
check "error inside shell transaction reports failure" '[ "$RC" -ne 0 ] && echo "$OUT" | grep -q "rolled back"'
q "MATCH (n:Temp) RETURN count(*)"
check "aborted shell transaction rolled back" 'echo "$OUT" | grep -q "^2$"'

# --- exec file ---
cat > "$TMP/script.gdb" <<'EOF'
BEGIN;
CREATE (p:Project {name: 'alpha'});
CREATE (q:Project {name: 'beta'});
MATCH (p:Project {name: 'alpha'}), (q:Project {name: 'beta'}) CREATE (p)-[:DEPENDS_ON]->(q);
COMMIT;
MATCH (a:Project)-[:DEPENDS_ON]->(b:Project) RETURN a.name, b.name;
EOF
run "$DB" exec "$TMP/script.gdb"
check "exec file runs transaction and query" 'echo "$OUT" | grep -q "alpha|beta"'
run "$DB" exec "$TMP/nosuchfile.gdb"
check "exec missing file fails" '[ "$RC" -ne 0 ]'

# --- persistence across processes, WAL tail and snapshot ---
q "CREATE (w:Worker {name: 'W1', skills: 'c,go'})"
check "create for persistence test" '[ "$RC" -eq 0 ]'
run "$DB" dump
check "dump includes worker with escaped property" 'echo "$OUT" | grep -q "Worker name=W1 skills=c,go"'
printf 'W deadbeef N 99 Person 0\n' >> "$DB/wal.log"
run "$DB" check
check "check detects corrupt WAL tail" '[ "$RC" -ne 0 ] && echo "$OUT" | grep -q "corrupt or torn"'
q "MATCH (n:Worker) RETURN n.name"
check "open ignores torn WAL record" 'echo "$OUT" | grep -q "^W1$"'
run "$DB" check
check "torn WAL tail truncated by open" '[ "$RC" -eq 0 ]'
q "MATCH (n:Worker) RETURN n.skills"
check "WAL replay preserved escaped property" 'echo "$OUT" | grep -q "^c,go$"'
run "$DB" compact
check "compact succeeds" 'echo "$OUT" | grep -q "OK: compacted"'
run "$DB" check
check "check ok after compact" 'echo "$OUT" | grep -q "^ok:"'
q "MATCH (a:Project)-[:DEPENDS_ON]->(b) RETURN a.name, b.name"
check "data survives compaction" 'echo "$OUT" | grep -q "alpha|beta"'

# --- corrupt snapshot must be rejected ---
cp "$DB/data.gdb" "$TMP/data.bak"
python3 - "$DB/data.gdb" <<'EOF'
import sys
p = sys.argv[1]
b = bytearray(open(p, "rb").read())
b[len(b) // 2] ^= 0x01
open(p, "wb").write(b)
EOF
q "MATCH (n) RETURN n"
check "flipped snapshot byte is rejected on open" '[ "$RC" -ne 0 ]'
run "$DB" check
check "check reports snapshot checksum mismatch" '[ "$RC" -ne 0 ] && echo "$OUT" | grep -q "checksum mismatch"'
printf 'GDB1\nN 1 Person 0\n' > "$DB/data.gdb"
run "$DB" check
check "check reports truncated snapshot" '[ "$RC" -ne 0 ] && echo "$OUT" | grep -q "truncated"'
q "MATCH (n) RETURN n"
check "truncated snapshot is rejected on open" '[ "$RC" -ne 0 ]'
cp "$TMP/data.bak" "$DB/data.gdb"
q "MATCH (n:Worker) RETURN n.name"
check "restored snapshot opens again" 'echo "$OUT" | grep -q "^W1$"'

# --- query errors ---
q "SELECT *"
check "unknown statement is a parse error" '[ "$RC" -ne 0 ] && echo "$OUT" | grep -q "parse error"'
q "MATCH (n RETURN n"
check "syntax error is reported" '[ "$RC" -ne 0 ] && echo "$OUT" | grep -q "parse error"'
q "MATCH (n:Person) RETURN n.name ORDER BY ghost"
check "unknown variable in ORDER BY" '[ "$RC" -ne 0 ] && echo "$OUT" | grep -q "unknown variable"'
q "MATCH (n:Person) RETURN n.name ORDER BY count(*)"
check "ORDER BY aggregate needs alias" '[ "$RC" -ne 0 ] && echo "$OUT" | grep -q "RETURN alias"'
q "MATCH (n:Person) SET ghost.x = 1"
check "unknown variable in SET" '[ "$RC" -ne 0 ] && echo "$OUT" | grep -q "unknown variable"'
q "COMMIT"
check "COMMIT without BEGIN fails" '[ "$RC" -ne 0 ] && echo "$OUT" | grep -q "no transaction"'
q "BEGIN; BEGIN;"
check "nested BEGIN fails and rolls back" '[ "$RC" -ne 0 ] && echo "$OUT" | grep -q "already active"'
q "MATCH (n) RETURN count(*)"
check "database still usable after errors" '[ "$RC" -eq 0 ]'

echo "graphdb integration checks: $CHECKS, failures: $FAILS"
if [ "$FAILS" -ne 0 ]; then
    exit 1
fi
echo "graphdb integration passed"
