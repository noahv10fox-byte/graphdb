# graphdb

A disk-backed property graph database in C11 with a Cypher-like query language,
CRC-protected write-ahead log and snapshots, atomic transactions, and label and
property indexes.

## Features

- **Property graph model**: nodes have an optional label and properties;
  relationships are typed and directed and carry their own properties. Values
  are strings (up to 191 bytes), 64-bit integers, booleans and null.
- **Persistence** (`src/storage.c`): the database directory holds `data.gdb`
  (snapshot) and `wal.log` (write-ahead log). Every mutation is an operation
  line; each WAL record is `W <crc32> <operation>` and the snapshot ends with a
  `CRC <crc32>` line over the whole body. On open the snapshot is verified (a
  bad checksum or truncation is a hard error) and the WAL is replayed. A torn
  or corrupt WAL tail is ignored and truncated so the store stays consistent;
  `graphdb check` reports it. Snapshots are written atomically
  (temp file + rename), and the WAL is truncated only after the snapshot is in
  place. Commits auto-compact after 256 KiB of WAL or 2000 operations; the
  `compact` command forces it.
- **Transactions**: every statement runs atomically: an implicit snapshot of
  the graph is taken before it, and a failed statement rolls back completely.
  `BEGIN` / `COMMIT` / `ROLLBACK` group statements (in `shell` or an `exec`
  script); an error inside an explicit transaction rolls the whole transaction
  back. `ROLLBACK` restores nodes, edges, indexes and id counters.
- **Indexes** (`src/util.c`, `src/exec.c`): the store maintains a label index,
  a property index keyed by `(key, value)` and a property-key index, all
  updated on create, set, delete and rollback. The matcher uses them
  automatically when a pattern constrains a label, an equality property, or
  both (the most selective constraint wins); otherwise it scans all nodes.
- **Cypher-like language** (`src/lexer.c`, `src/parser.c`, `src/exec.c`):
  - `CREATE` node patterns and relationship patterns, including several
    patterns in one statement and creating relationships between matched nodes.
  - `MATCH` with comma-separated patterns, directed (`->`, `<-`) and undirected
    relationships, multi-hop chains, labels and `{key: value}` properties.
  - `WHERE` with `=`, `<>`/`!=`, `<`, `<=`, `>`, `>=`, `AND`, `OR`, `NOT`,
    parentheses, `IS NULL`, `IS NOT NULL`, `CONTAINS`, `STARTS WITH`,
    `ENDS WITH`, and three-valued null logic.
  - `SET n.prop = expr` (setting `null` removes the property), `DELETE`,
    `DETACH DELETE` (plain `DELETE` refuses a node that still has
    relationships), `MERGE` on a single node pattern with `ON CREATE SET` and
    `ON MATCH SET`.
  - `RETURN` with expressions `var`, `var.prop`, literals, aliases (`AS`),
    `DISTINCT`, aggregates `count(*)`, `count(expr)`, `sum`, `avg`, `min`,
    `max` with grouping by the non-aggregate columns, `ORDER BY` (aliases or
    expressions, `ASC`/`DESC`), `SKIP` and `LIMIT`.
  - Statements are separated by `;`. `--` and `//` start line comments.
  - Errors: syntax errors with the offending token, unknown variables
    (detected before rows are produced, even for empty results), unknown
    functions, aggregates outside `RETURN`, mutation of unknown variables, and
    relationship-direction errors.
- **CLI** (`src/main.c`): `query` (one statement), `exec` (script file),
  `shell` (stdin, statements end with `;`), `dump`, `stats`, `compact`, `check`,
  `version`, `help`.

## Layout

```
include/graphdb.h     public API: values, graph types, run/check/compact, index helpers
src/gdb_internal.h    internal structs: buffers, lexer, AST, storage, executor
src/util.c            string buffers, CRC32, token encoding, values, index hash maps
src/lexer.c           tokenizer (identifiers, ints, quoted strings with escapes, symbols)
src/parser.c          recursive-descent parser with arena allocation
src/storage.c         WAL + snapshot load/save, transactions, op application, check
src/match.c           bindings and pattern matching with index use
src/exec.c            expression evaluation, WHERE, CREATE/SET/DELETE/MERGE
src/exec_return.c     RETURN projection, DISTINCT, grouping/aggregates, ORDER/SKIP/LIMIT
src/run.c             variable validation, ';' splitting, transaction driver (gdb_run)
src/main.c            CLI
tests/test_graphdb.c  262 unit checks: values, CRC, encoding, index map, lexer/parser
                      errors, WAL/snapshot corruption, indexes, transactions, queries
tests/test_fuzz.c     2000-iteration deterministic fuzzer: lexer/parser on random bytes
                      and mutated queries, plus random/mutated WAL operation records
tests/integration.sh  72 CLI checks over a real database directory
tests/bench.py        reproducible benchmark
```

## Build and test

Requires only a C11 compiler, bash and Python 3 (for the integration test and
benchmark).

```
make                    # builds ./graphdb
make test               # unit tests + CLI integration tests
make ASAN=1 test fuzz   # AddressSanitizer + UBSan, then the fuzzer
make bench              # benchmark on a temporary database
```

## Usage

```
./graphdb /tmp/db query "CREATE (a:Person {name: 'Alice', age: 30})"
./graphdb /tmp/db query "CREATE (b:Person {name: 'Bob', age: 25})"
./graphdb /tmp/db query "MATCH (a:Person {name: 'Alice'}), (b:Person {name: 'Bob'}) CREATE (a)-[:KNOWS {since: 2020}]->(b)"
./graphdb /tmp/db query "MATCH (a:Person)-[r:KNOWS]->(b) RETURN a.name, r.since, b.name"
./graphdb /tmp/db query "MATCH (n:Person) WHERE n.age >= 25 RETURN n.name, n.age ORDER BY n.age DESC LIMIT 5"
./graphdb /tmp/db query "MATCH (n:Person) RETURN count(*), avg(n.age), min(n.age), max(n.age)"
./graphdb /tmp/db exec script.gdb          # statements separated by ';', supports BEGIN/COMMIT
printf 'BEGIN;\nCREATE (x:Tmp {v: 1});\nROLLBACK;\n' | ./graphdb /tmp/db shell
./graphdb /tmp/db dump
./graphdb /tmp/db stats
./graphdb /tmp/db compact
./graphdb /tmp/db check
```

Output of `RETURN` is a header line with the column names, then rows with
values separated by `|`, then `(N rows)` or `(N row)`. Node values print as
`node#<id>`, relationship values as `edge#<id>`. Write statements print a
single `OK: ...` line with the affected counts.

## Showcase

```
$ make test
./build/test_graphdb
graphdb unit tests: 262 checks, 0 failures
bash tests/integration.sh ./graphdb
graphdb integration checks: 72, failures: 0
graphdb integration passed

$ make ASAN=1 test fuzz
...
graphdb unit tests: 262 checks, 0 failures
graphdb integration checks: 72, failures: 0
graphdb integration passed
graphdb fuzz passed: 2000 iters (lex_ok=1828 parse_ok=144 records_applied=236 records_rejected=3767)
```

The integration test drives the real binary: it creates nodes and edges,
checks traversals (outgoing, incoming, undirected, two hops), `WHERE`
operators, ordering, `SKIP`/`LIMIT`, aggregates, grouping, `DISTINCT`, `SET`
(including `SET null` removing a property and updating the indexes), `MERGE` on
both paths, `DELETE`/`DETACH DELETE` counts and refusals, shell scripts with
`BEGIN`/`ROLLBACK`/`COMMIT` and an aborted transaction, `exec` files, torn WAL
tails, snapshot corruption (flipped byte and truncated file) and parse/planning
errors.

## Benchmark

Measured with `make bench` (`tests/bench.py`) on a 2 vCPU sandbox, gcc 13.3
`-O2`, local disk: 3000 `Person` nodes and 9000 `KNOWS` edges loaded inside one
explicit transaction, then compacted to a snapshot.

```
bulk_load: 3000 nodes, 9000 edges in 0.231s -> 12988 nodes/s, 38963 edges/s (store 0.46 MiB, auto-compacted)
compact: 0.067s, snapshot+store 0.46 MiB; reopen+count: 0.074s (3000)
check: 0.005s (ok: snapshot records=11999, wal records=0)
indexed_lookup: 200 lookups by name=value in 0.072s -> 0.359 ms each
label_scan_aggregate: 3000 nodes filtered in 13.786 ms per query (result 727 rows, 20 reps)
property_index_lookup: grp='eng' count=600 in 13.663 ms per query (20 reps)
one_hop_traversal: p0450 has p2832 outgoing neighbours in 2.615 ms per query
two_hop_count_query (single process): count=8 in 53.457 ms
rollback_1000_creates: 0.112s (temp nodes after rollback: (0 rows))
```

Notes on the numbers: `indexed_lookup` uses `{name: 'pNNNN'}` in the pattern,
which goes through the property index and is about 40x faster than the label
scan; `property_index_lookup` uses `WHERE n.grp = 'eng'`, which is evaluated
per row and therefore scans the label's nodes (see Limits). `reopen+count`
includes loading the whole 0.46 MiB snapshot and rebuilding all indexes. The
bulk load is one transaction, so its single fsync is amortised; 1000 separate
autocommit inserts are slower because each one fsyncs.

## Limits

- Single-process, single-writer: no file locking; two processes writing the
  same directory can corrupt the WAL. No client/server mode, no authentication,
  no replication.
- No durability against power loss between fsyncs of different files beyond
  WAL fsync on commit; snapshot compaction is atomic by rename but the process
  is not crash-safe if killed mid-compaction (the old snapshot remains valid
  and the WAL is truncated only after the rename).
- Data fits in memory: the whole graph and all indexes are loaded on open and
  kept in RAM. There is no page cache, eviction, or on-disk index.
- Query language subset: no `OPTIONAL MATCH`, `UNION`, `WITH`, `CALL`,
  `UNWIND`, variable-length paths (`*`), `CASE`, arithmetic operators, float or
  date values, `ORDER BY` on an unaliased aggregate, `SET n = {...}` /
  `SET n += {...}`, `CREATE INDEX`/`DROP INDEX`, or subqueries. `MERGE` supports
  one node pattern only. `avg()` returns a truncated integer. `MATCH` without
  `RETURN` or a write clause is an error. A `RETURN` after `DELETE` sees the
  matched rows, not the post-delete graph.
- Matching is not cost-based: relationships are found by scanning all edges
  and checking the endpoint, so a hop costs O(E) per candidate row. Only node
  label and equality-property pattern constraints use indexes; `WHERE`
  equalities are evaluated row by row. There are no composite or range indexes.
- Parser limits: at most 16 variables in one pattern/row, 16 properties per
  node or edge pattern, 32 RETURN items, 8 ORDER BY items, 32 SET assignments,
  16 properties per created entity, 64-byte labels/keys/relationship types and
  191-byte strings (longer strings are rejected at parse time, over-long tokens
  are truncated).
- Operation records are parsed with fixed-size buffers (8 KiB per line, 600
  tokens); the snapshot is rewritten in full on compaction.
- Negative numbers come from the lexer only; `-` between two values is not an
  arithmetic operator. Identifiers are ASCII letters, digits and `_`.
- Fuzzing is a deterministic in-process run (2000 iterations over random bytes,
  mutated valid queries and random operation records), not coverage-guided
  libFuzzer.

## License

MIT, see `LICENSE`.
